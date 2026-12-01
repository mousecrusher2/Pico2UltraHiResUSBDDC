/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "usb_device_control.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include <device/usbd_pvt.h>
#include <lufa/AudioClassCommon.h>
#include <pico.h>
#include <tusb.h>

#include "common.h"
#include "ringbuffer.h"
#include "usb_audio_packet.h"

// todo make descriptor strings should probably belong to the configs
static const char *const descriptor_strings[] = {MFG_NAME, DEVICE_NAME, WEBSITE_ADDR};

// todo fix these
// VENDOR_ID
// PRODUCT_ID
static constexpr uint16_t VENDOR_ID = UINT16_C(0x2E8A);
static constexpr uint16_t PRODUCT_ID = UINT16_C(0xFEDD);

static constexpr uint8_t USB_RHPORT = UINT8_C(0);

static constexpr uint8_t CONTROL_OUT_ENDPOINT = UINT8_C(0x00);
static constexpr uint8_t CONTROL_IN_ENDPOINT = UINT8_C(0x80);
static constexpr uint8_t AUDIO_OUT_ENDPOINT = UINT8_C(0x01);
static constexpr uint8_t AUDIO_IN_ENDPOINT = UINT8_C(0x82);

static constexpr uint8_t AC_INTERFACE = UINT8_C(0);
static constexpr uint8_t AS_INTERFACE = UINT8_C(1);

static constexpr uint16_t AUDIO_MAX_SAMPLE_NUM = UINT16_C(96) + UINT16_C(1); // (96kHz/1kHz +2)
static constexpr uint16_t AUDIO_MAX_PACKET_SIZE =
    UINT16_C(2) * UINT16_C(3) * AUDIO_MAX_SAMPLE_NUM; // 2ch * 3byte/ch * (freq[kHz / 1[kHz] + 1)
static constexpr uint16_t AUDIO_SYNC_PACKET_SIZE = UINT16_C(3);

static constexpr uint8_t FEATURE_MUTE_CONTROL = UINT8_C(1);
static constexpr uint8_t FEATURE_VOLUME_CONTROL = UINT8_C(2);

static constexpr uint8_t ENDPOINT_FREQ_CONTROL = UINT8_C(1);

// UAC 1.0のエンドポイントのディスクリプタは、標準のものより2byte長い
struct __packed audio_endpoint_descriptor {
    tusb_desc_endpoint_t standard;
    uint8_t bRefresh;
    uint8_t bSynchAddress;
};
static_assert(sizeof(struct audio_endpoint_descriptor) == 9, "unexpected padding");

// USB descriptor for HiRes Audio
struct __packed audio_device_config {
    tusb_desc_configuration_t descriptor;
    tusb_desc_interface_t ac_interface;
    struct __packed {
        USB_Audio_StdDescriptor_Interface_AC_t core;
        USB_Audio_StdDescriptor_InputTerminal_t input_terminal;
        USB_Audio_StdDescriptor_FeatureUnit_t feature_unit;
        USB_Audio_StdDescriptor_OutputTerminal_t output_terminal;
    } ac_audio;
    tusb_desc_interface_t as_zero_interface;

    tusb_desc_interface_t as_op_interface;
    struct __packed {
        USB_Audio_StdDescriptor_Interface_AS_t streaming;
        struct __packed {
            USB_Audio_StdDescriptor_Format_t core;
            USB_Audio_SampleFreq_t freqs[4]; // 44.1/48/88.2/96kHz対応のため配列数を2->4に増やす
        } format;
    } as_audio;
    struct __packed {
        struct audio_endpoint_descriptor core;
        USB_Audio_StdDescriptor_StreamEndpoint_Spc_t audio;
    } ep1;
    struct audio_endpoint_descriptor ep2;

    // Alternate2 : 24bit再生用の定義
    tusb_desc_interface_t as_op_interface_2;
    struct __packed {
        USB_Audio_StdDescriptor_Interface_AS_t streaming;
        struct __packed {
            USB_Audio_StdDescriptor_Format_t core;
            USB_Audio_SampleFreq_t freqs[4]; // <- 44.1/48/88.2/96kHz対応のため配列数を4とする
        } format;
    } as_audio_2;
    struct __packed {
        struct audio_endpoint_descriptor core;
        USB_Audio_StdDescriptor_StreamEndpoint_Spc_t audio;
    } ep1_2;
    struct audio_endpoint_descriptor ep2_2;
};

// TinyUSBは、wTotalLengthを16bit単位で読み出す
alignas(4) static const struct audio_device_config audio_device_config =
    {
        .descriptor = {
            .bLength = sizeof(audio_device_config.descriptor),
            .bDescriptorType = DTYPE_Configuration,
            .wTotalLength = sizeof(audio_device_config),
            .bNumInterfaces = UINT8_C(2),
            .bConfigurationValue = UINT8_C(0x01),
            .iConfiguration = UINT8_C(0x00),
            .bmAttributes = UINT8_C(0x80),
            .bMaxPower = UINT8_C(0x32), // 0x32(100mA) Apple A1619(Lightning - USB 3カメラアダプタ)対応
        },
        .ac_interface = {
            .bLength = sizeof(audio_device_config.ac_interface),
            .bDescriptorType = DTYPE_Interface,
            .bInterfaceNumber = AC_INTERFACE,
            .bAlternateSetting = UINT8_C(0x00),
            .bNumEndpoints = UINT8_C(0x00),
            .bInterfaceClass = AUDIO_CSCP_AudioClass,
            .bInterfaceSubClass = AUDIO_CSCP_ControlSubclass,
            .bInterfaceProtocol = AUDIO_CSCP_ControlProtocol,
            .iInterface = UINT8_C(0x00),
        },
        .ac_audio = {
            .core = {
                .bLength = sizeof(audio_device_config.ac_audio.core),
                .bDescriptorType = AUDIO_DTYPE_CSInterface,
                .bDescriptorSubtype = AUDIO_DSUBTYPE_CSInterface_Header,
                // lufaのマクロがintのため
                // NOLINTNEXTLINE(bugprone-signed-bitwise)
                .bcdADC = VERSION_BCD(UINT8_C(1), UINT8_C(0), UINT8_C(0)),
                .wTotalLength = sizeof(audio_device_config.ac_audio),
                .bInCollection = UINT8_C(1),
                .bInterfaceNumbers = UINT8_C(1),
            },
            .input_terminal = {
                .bLength = sizeof(audio_device_config.ac_audio.input_terminal),
                .bDescriptorType = AUDIO_DTYPE_CSInterface,
                .bDescriptorSubtype = AUDIO_DSUBTYPE_CSInterface_InputTerminal,
                .bTerminalID = UINT8_C(1),
                .wTerminalType = AUDIO_TERMINAL_STREAMING,
                .bAssocTerminal = UINT8_C(0),
                .bNrChannels = UINT8_C(2),
                // lufaのマクロがintのため
                // NOLINTNEXTLINE(bugprone-signed-bitwise)
                .wChannelConfig = AUDIO_CHANNEL_LEFT_FRONT | AUDIO_CHANNEL_RIGHT_FRONT,
                .iChannelNames = UINT8_C(0),
                .iTerminal = UINT8_C(0),
            },
            .feature_unit = {
                .bLength = sizeof(audio_device_config.ac_audio.feature_unit),
                .bDescriptorType = AUDIO_DTYPE_CSInterface,
                .bDescriptorSubtype = AUDIO_DSUBTYPE_CSInterface_Feature,
                .bUnitID = UINT8_C(2),
                .bSourceID = UINT8_C(1),
                .bControlSize = UINT8_C(1),
                // lufaのマクロがintのため
                // NOLINTNEXTLINE(bugprone-signed-bitwise)
                .bmaControls = {AUDIO_FEATURE_MUTE | AUDIO_FEATURE_VOLUME, UINT8_C(0), UINT8_C(0)},
                .iFeature = UINT8_C(0),
            },
            .output_terminal = {
                .bLength = sizeof(audio_device_config.ac_audio.output_terminal),
                .bDescriptorType = AUDIO_DTYPE_CSInterface,
                .bDescriptorSubtype = AUDIO_DSUBTYPE_CSInterface_OutputTerminal,
                .bTerminalID = UINT8_C(3),
                .wTerminalType = AUDIO_TERMINAL_OUT_SPEAKER,
                .bAssocTerminal = UINT8_C(0),
                .bSourceID = UINT8_C(2),
                .iTerminal = UINT8_C(0),
            },
        },
        .as_zero_interface = {
            .bLength = sizeof(audio_device_config.as_zero_interface),
            .bDescriptorType = DTYPE_Interface,
            .bInterfaceNumber = AS_INTERFACE,
            .bAlternateSetting = UINT8_C(0x00),
            .bNumEndpoints = UINT8_C(0x00),
            .bInterfaceClass = AUDIO_CSCP_AudioClass,
            .bInterfaceSubClass = AUDIO_CSCP_AudioStreamingSubclass,
            .bInterfaceProtocol = AUDIO_CSCP_ControlProtocol,
            .iInterface = UINT8_C(0x00),
        },
        .as_op_interface = {
            .bLength = sizeof(audio_device_config.as_op_interface),
            .bDescriptorType = DTYPE_Interface,
            .bInterfaceNumber = AS_INTERFACE,
            .bAlternateSetting = UINT8_C(0x01),
            .bNumEndpoints = UINT8_C(0x02),
            .bInterfaceClass = AUDIO_CSCP_AudioClass,
            .bInterfaceSubClass = AUDIO_CSCP_AudioStreamingSubclass,
            .bInterfaceProtocol = AUDIO_CSCP_ControlProtocol,
            .iInterface = UINT8_C(0x00),
        },
        .as_audio = {
            .streaming = {
                .bLength = sizeof(audio_device_config.as_audio.streaming),
                .bDescriptorType = AUDIO_DTYPE_CSInterface,
                .bDescriptorSubtype = AUDIO_DSUBTYPE_CSInterface_General,
                .bTerminalLink = UINT8_C(1),
                .bDelay = UINT8_C(1),
                .wFormatTag = UINT16_C(1), // PCM
            },
            .format = {
                .core = {
                    .bLength = sizeof(audio_device_config.as_audio.format),
                    .bDescriptorType = AUDIO_DTYPE_CSInterface,
                    .bDescriptorSubtype = AUDIO_DSUBTYPE_CSInterface_FormatType,
                    .bFormatType = UINT8_C(1),
                    .bNrChannels = UINT8_C(2),
                    .bSubFrameSize = UINT8_C(2),
                    .bBitResolution = UINT8_C(16),
                    .bSampleFrequencyType = count_of(audio_device_config.as_audio.format.freqs),
                },
                .freqs = {
                    AUDIO_SAMPLE_FREQ(UINT32_C(44'100)),
                    AUDIO_SAMPLE_FREQ(UINT32_C(48'000)),
                    AUDIO_SAMPLE_FREQ(UINT32_C(88'200)),
                    AUDIO_SAMPLE_FREQ(UINT32_C(96'000)),
                },
            },
        },
        .ep1 = {
            .core = {
                .standard = {
                    .bLength = sizeof(audio_device_config.ep1.core),
                    .bDescriptorType = DTYPE_Endpoint,
                    .bEndpointAddress = AUDIO_OUT_ENDPOINT,
                    .bmAttributes = {.xfer = TUSB_XFER_ISOCHRONOUS, .sync = UINT8_C(1)}, // Asynchronous
                    .wMaxPacketSize = AUDIO_MAX_PACKET_SIZE,
                    .bInterval = UINT8_C(1),
                },
                .bRefresh = UINT8_C(0),
                .bSynchAddress = AUDIO_IN_ENDPOINT,
            },
            .audio = {
                .bLength = sizeof(audio_device_config.ep1.audio),
                .bDescriptorType = AUDIO_DTYPE_CSEndpoint,
                .bDescriptorSubtype = AUDIO_DSUBTYPE_CSEndpoint_General,
                .bmAttributes = UINT8_C(1),
                .bLockDelayUnits = UINT8_C(0),
                .wLockDelay = UINT16_C(0),
            },
        },
        .ep2 = {
            .standard = {
                .bLength = sizeof(audio_device_config.ep2),
                .bDescriptorType = DTYPE_Endpoint,
                .bEndpointAddress = AUDIO_IN_ENDPOINT,
                .bmAttributes = {.xfer = TUSB_XFER_ISOCHRONOUS},
                .wMaxPacketSize = AUDIO_SYNC_PACKET_SIZE,
                .bInterval = UINT8_C(0x01),
            },
            .bRefresh = UINT8_C(0), // 1ms
            .bSynchAddress = UINT8_C(0),
        },

        .as_op_interface_2 = {
            .bLength = sizeof(audio_device_config.as_op_interface_2),
            .bDescriptorType = DTYPE_Interface,
            .bInterfaceNumber = AS_INTERFACE,
            .bAlternateSetting = UINT8_C(0x02),
            .bNumEndpoints = UINT8_C(0x02),
            .bInterfaceClass = AUDIO_CSCP_AudioClass,
            .bInterfaceSubClass = AUDIO_CSCP_AudioStreamingSubclass,
            .bInterfaceProtocol = AUDIO_CSCP_ControlProtocol,
            .iInterface = UINT8_C(0x00),
        },
        .as_audio_2 = {
            .streaming = {
                .bLength = sizeof(audio_device_config.as_audio_2.streaming),
                .bDescriptorType = AUDIO_DTYPE_CSInterface,
                .bDescriptorSubtype = AUDIO_DSUBTYPE_CSInterface_General,
                .bTerminalLink = UINT8_C(1),
                .bDelay = UINT8_C(1),
                .wFormatTag = UINT16_C(1), // PCM
            },
            .format = {
                .core = {
                    .bLength = sizeof(audio_device_config.as_audio_2.format),
                    .bDescriptorType = AUDIO_DTYPE_CSInterface,
                    .bDescriptorSubtype = AUDIO_DSUBTYPE_CSInterface_FormatType,
                    .bFormatType = UINT8_C(1),
                    .bNrChannels = UINT8_C(2),
                    .bSubFrameSize = UINT8_C(3), // 24bit = 3byte
                    .bBitResolution = UINT8_C(24), // 24bit
                    .bSampleFrequencyType = count_of(audio_device_config.as_audio_2.format.freqs),
                },
                .freqs = {AUDIO_SAMPLE_FREQ(UINT32_C(44'100)), AUDIO_SAMPLE_FREQ(UINT32_C(48'000)), AUDIO_SAMPLE_FREQ(UINT32_C(88'200)), AUDIO_SAMPLE_FREQ(UINT32_C(96'000))},
            },
        },
        .ep1_2 = {
            .core = {
                .standard = {
                    .bLength = sizeof(audio_device_config.ep1_2.core),
                    .bDescriptorType = DTYPE_Endpoint,
                    .bEndpointAddress = AUDIO_OUT_ENDPOINT,
                    .bmAttributes = {.xfer = TUSB_XFER_ISOCHRONOUS, .sync = UINT8_C(1)}, // Asynchronous
                    .wMaxPacketSize = AUDIO_MAX_PACKET_SIZE,
                    .bInterval = UINT8_C(1),
                },
                .bRefresh = UINT8_C(0),
                .bSynchAddress = AUDIO_IN_ENDPOINT,
            },
            .audio = {
                .bLength = sizeof(audio_device_config.ep1_2.audio),
                .bDescriptorType = AUDIO_DTYPE_CSEndpoint,
                .bDescriptorSubtype = AUDIO_DSUBTYPE_CSEndpoint_General,
                .bmAttributes = UINT8_C(1),
                .bLockDelayUnits = UINT8_C(0),
                .wLockDelay = UINT16_C(0),
            },
        },
        .ep2_2 = {
            .standard = {
                .bLength = sizeof(audio_device_config.ep2_2),
                .bDescriptorType = DTYPE_Endpoint,
                .bEndpointAddress = AUDIO_IN_ENDPOINT,
                .bmAttributes = {.xfer = TUSB_XFER_ISOCHRONOUS},
                .wMaxPacketSize = AUDIO_SYNC_PACKET_SIZE,
                .bInterval = UINT8_C(0x01),
            },
            .bRefresh = UINT8_C(0), // 1ms
            .bSynchAddress = UINT8_C(0),
        },
};

static constexpr tusb_desc_device_t boot_device_descriptor = {
    .bLength = UINT8_C(18),
    .bDescriptorType = UINT8_C(0x01),
    .bcdUSB = UINT16_C(0x0110),
    .bDeviceClass = UINT8_C(0x00),
    .bDeviceSubClass = UINT8_C(0x00),
    .bDeviceProtocol = UINT8_C(0x00),
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = VENDOR_ID,
    .idProduct = PRODUCT_ID,
    .bcdDevice = UINT16_C(0x0200),
    .iManufacturer = UINT8_C(0x01),
    .iProduct = UINT8_C(0x02),
    .iSerialNumber = UINT8_C(0x03),
    .bNumConfigurations = UINT8_C(0x01),
};

// 音声の転送中かどうか Core0のメインループだけが書き換え、USBの割り込みが読み出す
static atomic_bool is_streaming = false;

// 選択されているAlternate Setting Core0のメインループだけが読み書きする
static uint8_t as_alternate = UINT8_C(0);

// 受信した音声データ 16bit単位で読み出す
static uint16_t ep_out_data[AUDIO_MAX_PACKET_SIZE / UINT16_C(2)];
static_assert(sizeof(ep_out_data) == AUDIO_MAX_PACKET_SIZE, "packet size must be even");

// 送信するフィードバック
static uint8_t ep_sync_data[AUDIO_SYNC_PACKET_SIZE];

// コントロール転送のデータ Core0のメインループだけが読み書きする
static uint8_t control_data[CFG_TUD_ENDPOINT0_SIZE];

const uint8_t *tud_descriptor_device_cb(void) {
    return (const uint8_t *)&boot_device_descriptor;
}

const uint8_t *tud_descriptor_configuration_cb(uint8_t index) {
    if (index != UINT8_C(0)) {
        return nullptr;
    }
    return (const uint8_t *)&audio_device_config;
}

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t) {
    // ディスクリプタの長さは1byteで表すので、ヘッダと126文字までに収める
    static uint16_t descriptor[UINT32_C(127)];
    uint32_t length = UINT32_C(0);

    if (index == UINT8_C(0)) {
        descriptor[1] = LANGUAGE_ID_ENG;
        length = UINT32_C(1);
    } else if (index <= count_of(descriptor_strings)) {
        const char *string = descriptor_strings[index - UINT8_C(1)];
        while (string[length] != '\0' && length < count_of(descriptor) - UINT32_C(1)) {
            descriptor[UINT32_C(1) + length] = (uint8_t)string[length];
            length++;
        }
    } else {
        return nullptr;
    }

    descriptor[0] = (uint16_t)(((uint32_t)DTYPE_String << UINT32_C(8))
                               | ((UINT32_C(1) + length) * UINT32_C(2)));
    return descriptor;
}

// ディスクリプタで公開しているサンプル周波数かどうか
static bool is_supported_freq(uint32_t freq) {
    for (uint32_t i = UINT32_C(0); i < count_of(audio_device_config.as_audio.format.freqs); i++) {
        const USB_Audio_SampleFreq_t *supported = &audio_device_config.as_audio.format.freqs[i];
        if (freq
            == (supported->Byte1 | ((uint32_t)supported->Byte2 << UINT32_C(8))
                | ((uint32_t)supported->Byte3 << UINT32_C(16)))) {
            return true;
        }
    }
    return false;
}

// 音声データの受信を始める
static bool receive_audio_packet(uint8_t rhport, bool is_isr) {
    return usbd_edpt_xfer(
        rhport,
        AUDIO_OUT_ENDPOINT,
        (uint8_t *)ep_out_data,
        sizeof(ep_out_data),
        is_isr
    );
}

// フィードバックの送信を始める
static bool send_sync_packet(uint8_t rhport, bool is_isr) {
    // Feedbackパラメータ計算 アップサンプリングバッファの使用率でFBをかけている
    uint32_t freq = atomic_load_explicit(&audio_state.freq, memory_order_relaxed);
    float ratio = get_ratio_upsampling_core0(freq);
    int32_t level_diff = SIZE_BUFFER_FB_THRESHOLD - get_size_using(&buffer_upsr_data_0);
    float deviation = (float)level_diff / ratio;
    int32_t adjust_value = saturation_i32((int32_t)deviation, FB_ADJ_LIMIT, -FB_ADJ_LIMIT);

    uint32_t feedback_fs = freq + (uint32_t)adjust_value;
    uint32_t feedback = (feedback_fs << UINT32_C(14)) / UINT32_C(1000);

    ep_sync_data[0] = (uint8_t)feedback;
    ep_sync_data[1] = (uint8_t)(feedback >> UINT32_C(8));
    ep_sync_data[2] = (uint8_t)(feedback >> UINT32_C(16));

    return usbd_edpt_xfer(rhport, AUDIO_IN_ENDPOINT, ep_sync_data, sizeof(ep_sync_data), is_isr);
}

// 音声の転送を開始または停止し、bit深度を切り替える
static bool set_as_alternate(uint8_t rhport, uint16_t alternate) {
    uint32_t bit_depth = UINT32_C(0);
    switch (alternate) {
        case UINT16_C(0):
            break;
        case UINT16_C(1):
            bit_depth = UINT32_C(16);
            break;
        case UINT16_C(2):
            bit_depth = UINT32_C(24);
            break;
        default:
            return false;
    }

    // 割り込みが次の転送を始めないようにしてから、実行中の転送を止める
    // エンドポイントの設定は、どのAlternate Settingでも同じ
    atomic_store_explicit(&is_streaming, false, memory_order_relaxed);
    atomic_signal_fence(memory_order_seq_cst);
    if (!usbd_edpt_iso_activate(rhport, &audio_device_config.ep1.core.standard)
        || !usbd_edpt_iso_activate(rhport, &audio_device_config.ep2.standard)) {
        return false;
    }

    as_alternate = (uint8_t)alternate;
    if (alternate == UINT16_C(0)) {
        return true;
    }

    // 割り込みが使うデータの書き込みを、転送を始める前に完了させる
    atomic_store_explicit(&audio_state.bit_depth, bit_depth, memory_order_relaxed);
    atomic_store_explicit(&is_streaming, true, memory_order_release);
    atomic_signal_fence(memory_order_seq_cst);
    return receive_audio_packet(rhport, false) && send_sync_packet(rhport, false);
}

// コントロール転送で、valueの下位lengthバイトを返す
static bool send_control_value(
    uint8_t rhport,
    const tusb_control_request_t *request,
    uint32_t value,
    uint16_t length
) {
    memcpy(control_data, &value, sizeof(value)); // リトルエンディアンなので、下位のバイトから並ぶ
    return tud_control_xfer(rhport, request, control_data, length);
}

static bool do_get_current(uint8_t rhport, const tusb_control_request_t *request) {
    if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE) {
        switch (request->wValue >> UINT16_C(8)) {
            case FEATURE_MUTE_CONTROL: {
                return send_control_value(rhport, request, audio_state.mute, UINT16_C(1));
            }
            case FEATURE_VOLUME_CONTROL: {
                return send_control_value(
                    rhport,
                    request,
                    (uint32_t)audio_state.acq_volume,
                    UINT16_C(2)
                );
            }
            default:
                break;
        }
    } else if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_ENDPOINT
               && (request->wValue >> UINT16_C(8)) == ENDPOINT_FREQ_CONTROL) {
        return send_control_value(
            rhport,
            request,
            atomic_load_explicit(&audio_state.freq, memory_order_relaxed),
            UINT16_C(3)
        );
    }
    return false;
}

static bool do_get_minimum(uint8_t rhport, const tusb_control_request_t *request) {
    if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE) {
        switch (request->wValue >> UINT16_C(8)) {
            case FEATURE_VOLUME_CONTROL: {
                return send_control_value(rhport, request, (uint32_t)MIN_VOLUME, UINT16_C(2));
            }
            default:
                break;
        }
    }
    return false;
}

static bool do_get_maximum(uint8_t rhport, const tusb_control_request_t *request) {
    if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE) {
        switch (request->wValue >> UINT16_C(8)) {
            case FEATURE_VOLUME_CONTROL: {
                return send_control_value(rhport, request, MAX_VOLUME, UINT16_C(2));
            }
            default:
                break;
        }
    }
    return false;
}

static bool do_get_resolution(uint8_t rhport, const tusb_control_request_t *request) {
    if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE) {
        switch (request->wValue >> UINT16_C(8)) {
            case FEATURE_VOLUME_CONTROL: {
                return send_control_value(rhport, request, VOLUME_RESOLUTION, UINT16_C(2));
            }
            default:
                break;
        }
    }
    return false;
}

static void audio_set_volume(int16_t volume) {
    audio_state.acq_volume = volume;
    volume_control();
}

// control_dataに受信した値を設定する
static void apply_set_current(const tusb_control_request_t *request) {
    uint16_t length = request->wLength;

    if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE) {
        switch (request->wValue >> UINT16_C(8)) {
            case FEATURE_MUTE_CONTROL: {
                audio_state.mute = control_data[0];
                if (audio_state.mute) {
                    volume_control(); // ミュート状態にするために音量制御関数を呼び出す
                }
                break;
            }
            case FEATURE_VOLUME_CONTROL: {
                if (length < UINT16_C(2)) {
                    break;
                }
                uint32_t volume = control_data[0] | ((uint32_t)control_data[1] << UINT32_C(8));
                audio_set_volume((int16_t)volume);
                break;
            }
            default:
                break;
        }
    } else if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_ENDPOINT) {
        if ((request->wValue >> UINT16_C(8)) == ENDPOINT_FREQ_CONTROL && length >= UINT16_C(3)) {
            uint32_t new_freq = control_data[0] | ((uint32_t)control_data[1] << UINT32_C(8))
                                | ((uint32_t)control_data[2] << UINT32_C(16));
            // 0などの周波数を受け入れると、PIOの分周率の計算が未定義動作になる
            if (is_supported_freq(new_freq)) {
                // バッファとクロックは、core0_housekeepingが切り替える
                atomic_store_explicit(&audio_state.freq, new_freq, memory_order_relaxed);
            }
        }
    }
}

static bool do_set_current(uint8_t rhport, uint8_t stage, const tusb_control_request_t *request) {
    switch (stage) {
        case CONTROL_STAGE_SETUP: {
            uint16_t length = request->wLength;
            if (length == UINT16_C(0) || length > sizeof(control_data)) {
                return false;
            }
            return tud_control_xfer(rhport, request, control_data, length);
        }
        case CONTROL_STAGE_DATA:
            apply_set_current(request);
            return true;
        default:
            return true;
    }
}

// UAC Requestの処理
static bool
class_request_handler(uint8_t rhport, uint8_t stage, const tusb_control_request_t *request) {
    uint8_t index = (uint8_t)request->wIndex;
    bool is_to_interface =
        request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE && index == AC_INTERFACE;
    bool is_to_endpoint = request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_ENDPOINT
                          && index == AUDIO_OUT_ENDPOINT;
    if (!is_to_interface && !is_to_endpoint) {
        return false;
    }

    if (request->bmRequestType_bit.direction == TUSB_DIR_OUT) {
        return request->bRequest == AUDIO_REQ_SetCurrent && do_set_current(rhport, stage, request);
    }

    if (stage != CONTROL_STAGE_SETUP) {
        return true;
    }
    switch (request->bRequest) {
        case AUDIO_REQ_GetCurrent:
            return do_get_current(rhport, request);

        case AUDIO_REQ_GetMinimum:
            return do_get_minimum(rhport, request);

        case AUDIO_REQ_GetMaximum:
            return do_get_maximum(rhport, request);

        case AUDIO_REQ_GetResolution:
            return do_get_resolution(rhport, request);

        default:
            return false;
    }
}

// インターフェースへの標準リクエストの処理
static bool interface_request_handler(uint8_t rhport, const tusb_control_request_t *request) {
    bool is_as_interface = (uint8_t)request->wIndex == AS_INTERFACE;

    switch (request->bRequest) {
        case TUSB_REQ_GET_STATUS:
            return send_control_value(rhport, request, UINT32_C(0), UINT16_C(2));

        case TUSB_REQ_GET_INTERFACE: {
            uint8_t alternate = is_as_interface ? as_alternate : UINT8_C(0);
            return send_control_value(rhport, request, alternate, UINT16_C(1));
        }

        case TUSB_REQ_SET_INTERFACE: {
            bool is_accepted = is_as_interface ? set_as_alternate(rhport, request->wValue)
                                               : request->wValue == UINT16_C(0);
            if (is_accepted) {
                return tud_control_status(rhport, request);
            }
            // falseを返すと、TinyUSBが成功として応答する
            usbd_edpt_stall(rhport, CONTROL_OUT_ENDPOINT);
            usbd_edpt_stall(rhport, CONTROL_IN_ENDPOINT);
            return true;
        }

        default:
            return false;
    }
}

// エンドポイントへの標準リクエストの処理 TinyUSBが処理した後に呼ばれる
static bool endpoint_request_handler(uint8_t rhport, const tusb_control_request_t *request) {
    // TinyUSBは、Haltを解除すると転送を破棄するので、始め直す
    if (request->bRequest == TUSB_REQ_CLEAR_FEATURE
        && request->wValue == TUSB_REQ_FEATURE_EDPT_HALT) {
        return set_as_alternate(rhport, as_alternate);
    }
    return true;
}

static bool
audio_driver_control_xfer_cb(uint8_t rhport, uint8_t stage, const tusb_control_request_t *request) {
    switch (request->bmRequestType_bit.type) {
        case TUSB_REQ_TYPE_CLASS:
            return class_request_handler(rhport, stage, request);

        case TUSB_REQ_TYPE_STANDARD:
            if (stage != CONTROL_STAGE_SETUP) {
                return true;
            }
            if (request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE) {
                return interface_request_handler(rhport, request);
            }
            return endpoint_request_handler(rhport, request);

        default:
            return false;
    }
}

// 初期化はusb_sound_card_initで行う
static void audio_driver_init(void) {
}

static bool audio_driver_deinit(void) {
    return true;
}

// バスリセットなどでエンドポイントが閉じられた後に呼ばれる
static void audio_driver_reset(uint8_t) {
    atomic_store_explicit(&is_streaming, false, memory_order_relaxed);
    as_alternate = UINT8_C(0);
}

// 2つのインターフェースと、そのエンドポイントをまとめて開く
static uint16_t
audio_driver_open(uint8_t rhport, const tusb_desc_interface_t *desc_itf, uint16_t max_len) {
    static constexpr uint16_t length =
        sizeof(audio_device_config) - sizeof(audio_device_config.descriptor);
    if (desc_itf != &audio_device_config.ac_interface || max_len < length) {
        return UINT16_C(0);
    }

    // 転送はset_as_alternateで始める
    if (!usbd_edpt_iso_alloc(rhport, AUDIO_OUT_ENDPOINT, AUDIO_MAX_PACKET_SIZE)
        || !usbd_edpt_iso_alloc(rhport, AUDIO_IN_ENDPOINT, AUDIO_SYNC_PACKET_SIZE)) {
        return UINT16_C(0);
    }
    return length;
}

// 転送の完了をUSBの割り込みで処理する メインループで処理すると、次のパケットに間に合わない
static bool
audio_driver_xfer_isr(uint8_t rhport, uint8_t ep_addr, xfer_result_t, uint32_t xferred_bytes) {
    if (!atomic_load_explicit(&is_streaming, memory_order_acquire)) {
        return true;
    }

    if (ep_addr == AUDIO_OUT_ENDPOINT) {
        // ep_out_dataが書き換わるのは次の割り込みなので、先に次の受信を始める
        receive_audio_packet(rhport, true);
        process_usb_audio_packet(ep_out_data, xferred_bytes);
    } else if (ep_addr == AUDIO_IN_ENDPOINT) {
        send_sync_packet(rhport, true);
    }
    return true;
}

// audio_driver_xfer_isrですべて処理するので、ここでは何もしない
static bool audio_driver_xfer_cb(uint8_t, uint8_t, xfer_result_t, uint32_t) {
    return true;
}

// TinyUSBのクラスドライバの代わりに、このドライバを登録する
const usbd_class_driver_t *usbd_app_driver_get_cb(uint8_t *driver_count) {
    static const usbd_class_driver_t audio_driver = {
        .name = "UAC1",
        .init = audio_driver_init,
        .deinit = audio_driver_deinit,
        .reset = audio_driver_reset,
        .open = audio_driver_open,
        .control_xfer_cb = audio_driver_control_xfer_cb,
        .xfer_cb = audio_driver_xfer_cb,
        .xfer_isr = audio_driver_xfer_isr,
        .sof = nullptr,
    };
    *driver_count = UINT8_C(1);
    return &audio_driver;
}

void usb_sound_card_init(void) {
    audio_set_volume(DEFAULT_VOLUME);

    // USBの割り込みが使うデータの初期化を、割り込みを有効にする前に完了させる
    atomic_signal_fence(memory_order_seq_cst);

    static constexpr tusb_rhport_init_t rhport_init = {
        .role = TUSB_ROLE_DEVICE,
        .speed = TUSB_SPEED_FULL,
    };
    [[maybe_unused]] bool is_initialized = tusb_init(USB_RHPORT, &rhport_init);
    assert(is_initialized);
}

void usb_sound_card_task(void) {
    tud_task();
}
