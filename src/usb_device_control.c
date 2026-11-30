/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "usb_device_control.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include <arm_math.h>
#include <lufa/AudioClassCommon.h>
#include <pico.h>
#include <pico/usb_device.h>

#include "common.h"
#include "ess_specific.h"
#include "fft_fir_coef.h"
#include "fft_fir_core0.h"
#include "ringbuffer.h"
#include "upsampling.h"

// todo make descriptor strings should probably belong to the configs
static const char *const descriptor_strings[] = {MFG_NAME, DEVICE_NAME, WEBSITE_ADDR};

// todo fix these
// VENDOR_ID
// PRODUCT_ID
#define VENDOR_ID (UINT16_C(0x2E8A))
#define PRODUCT_ID (UINT16_C(0xFEDD))

#define AUDIO_OUT_ENDPOINT (UINT8_C(0x01))
#define AUDIO_IN_ENDPOINT UINT8_C(0x82)

#define AUDIO_MAX_SAMPLE_NUM (UINT16_C(96) + UINT16_C(1)) // (96kHz/1kHz +2)
#define AUDIO_MAX_PACKET_SIZE \
    (UINT16_C(2) * UINT16_C(3) * AUDIO_MAX_SAMPLE_NUM) // 2ch * 3byte/ch * (freq[kHz / 1[kHz] + 1)

#define FEATURE_MUTE_CONTROL (UINT8_C(1))
#define FEATURE_VOLUME_CONTROL (UINT8_C(2))

#define ENDPOINT_FREQ_CONTROL (UINT8_C(1))

static void as_audio_packet(struct usb_endpoint *ep);

// USB descriptor for HiRes Audio
struct audio_device_config {
    struct usb_configuration_descriptor descriptor;
    struct usb_interface_descriptor ac_interface;
    struct __packed {
        USB_Audio_StdDescriptor_Interface_AC_t core;
        USB_Audio_StdDescriptor_InputTerminal_t input_terminal;
        USB_Audio_StdDescriptor_FeatureUnit_t feature_unit;
        USB_Audio_StdDescriptor_OutputTerminal_t output_terminal;
    } ac_audio;
    struct usb_interface_descriptor as_zero_interface;

    struct usb_interface_descriptor as_op_interface;
    struct __packed {
        USB_Audio_StdDescriptor_Interface_AS_t streaming;
        struct __packed {
            USB_Audio_StdDescriptor_Format_t core;
            USB_Audio_SampleFreq_t freqs[4]; // 44.1/48/88.2/96kHz対応のため配列数を2->4に増やす
        } format;
    } as_audio;
    struct __packed {
        struct usb_endpoint_descriptor_long core;
        USB_Audio_StdDescriptor_StreamEndpoint_Spc_t audio;
    } ep1;
    struct usb_endpoint_descriptor_long ep2;

    // Alternate2 : 24bit再生用の定義
    struct usb_interface_descriptor as_op_interface_2;
    struct __packed {
        USB_Audio_StdDescriptor_Interface_AS_t streaming;
        struct __packed {
            USB_Audio_StdDescriptor_Format_t core;
            USB_Audio_SampleFreq_t freqs[4]; // <- 44.1/48/88.2/96kHz対応のため配列数を4とする
        } format;
    } as_audio_2;
    struct __packed {
        struct usb_endpoint_descriptor_long core;
        USB_Audio_StdDescriptor_StreamEndpoint_Spc_t audio;
    } ep1_2;
    struct usb_endpoint_descriptor_long ep2_2;
};

static const struct audio_device_config audio_device_config =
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
            .bInterfaceNumber = UINT8_C(0x00),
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
            .bInterfaceNumber = UINT8_C(0x01),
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
            .bInterfaceNumber = UINT8_C(0x01),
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
                    AUDIO_SAMPLE_FREQ(UINT32_C(44100)),
                    AUDIO_SAMPLE_FREQ(UINT32_C(48000)),
                    AUDIO_SAMPLE_FREQ(UINT32_C(88200)),
                    AUDIO_SAMPLE_FREQ(UINT32_C(96000)),
                },
            },
        },
        .ep1 = {
            .core = {
                .bLength = sizeof(audio_device_config.ep1.core),
                .bDescriptorType = DTYPE_Endpoint,
                .bEndpointAddress = AUDIO_OUT_ENDPOINT,
                .bmAttributes = UINT8_C(5),
                .wMaxPacketSize = AUDIO_MAX_PACKET_SIZE,
                .bInterval = UINT8_C(1),
                .bRefresh = UINT8_C(0),
                .bSyncAddr = AUDIO_IN_ENDPOINT,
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
            .bLength = sizeof(audio_device_config.ep2),
            .bDescriptorType = UINT8_C(0x05),
            .bEndpointAddress = AUDIO_IN_ENDPOINT,
            .bmAttributes = UINT8_C(0x01),
            .wMaxPacketSize = UINT16_C(3),
            .bInterval = UINT8_C(0x01),
            .bRefresh = UINT8_C(0), // 1ms
            .bSyncAddr = UINT8_C(0),
        },

        .as_op_interface_2 = {
            .bLength = sizeof(audio_device_config.as_op_interface_2),
            .bDescriptorType = DTYPE_Interface,
            .bInterfaceNumber = UINT8_C(0x01),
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
                .freqs = {AUDIO_SAMPLE_FREQ(UINT32_C(44100)), AUDIO_SAMPLE_FREQ(UINT32_C(48000)), AUDIO_SAMPLE_FREQ(UINT32_C(88200)), AUDIO_SAMPLE_FREQ(UINT32_C(96000))},
            },
        },
        .ep1_2 = {
            .core = {
                .bLength = sizeof(audio_device_config.ep1_2.core),
                .bDescriptorType = DTYPE_Endpoint,
                .bEndpointAddress = AUDIO_OUT_ENDPOINT,
                .bmAttributes = UINT8_C(5),
                .wMaxPacketSize = AUDIO_MAX_PACKET_SIZE,
                .bInterval = UINT8_C(1),
                .bRefresh = UINT8_C(0),
                .bSyncAddr = AUDIO_IN_ENDPOINT,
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
            .bLength = sizeof(audio_device_config.ep2_2),
            .bDescriptorType = UINT8_C(0x05),
            .bEndpointAddress = AUDIO_IN_ENDPOINT,
            .bmAttributes = UINT8_C(0x01),
            .wMaxPacketSize = UINT16_C(3),
            .bInterval = UINT8_C(0x01),
            .bRefresh = UINT8_C(0), // 1ms
            .bSyncAddr = UINT8_C(0),
        },
};

// usb_deviceは、この長さの配列にディスクリプタをコピーする
static_assert(
    sizeof(audio_device_config) <= PICO_USBDEV_MAX_DESCRIPTOR_SIZE,
    "audio_device_config is too large"
);

static struct usb_interface ac_interface;
static struct usb_interface as_op_interface;
static struct usb_endpoint ep_op_out, ep_op_sync;

static const struct usb_device_descriptor boot_device_descriptor = {
    .bLength = UINT8_C(18),
    .bDescriptorType = UINT8_C(0x01),
    .bcdUSB = UINT16_C(0x0110),
    .bDeviceClass = UINT8_C(0x00),
    .bDeviceSubClass = UINT8_C(0x00),
    .bDeviceProtocol = UINT8_C(0x00),
    .bMaxPacketSize0 = UINT8_C(0x40),
    .idVendor = VENDOR_ID,
    .idProduct = PRODUCT_ID,
    .bcdDevice = UINT16_C(0x0200),
    .iManufacturer = UINT8_C(0x01),
    .iProduct = UINT8_C(0x02),
    .iSerialNumber = UINT8_C(0x03),
    .bNumConfigurations = UINT8_C(0x01),
};

static const char *get_descriptor_string(uint index) {
    if (index >= UINT32_C(1) && index <= count_of(descriptor_strings)) {
        return descriptor_strings[index - UINT32_C(1)];
    }
    return "";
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

// バッファ長制限 バッファオーバーラン防止処理
static uint32_t buffer_length_limiter(uint32_t freq, uint32_t length) {
    int32_t limit_length =
        get_size_remain(&buffer_upsr_data_Lch_0) / get_ratio_upsampling_core0(freq);

    limit_length = saturation_i32(limit_length, SIZE_EP_BUFFER, INT32_C(0));

    uint32_t output = length;
    if (length > (uint32_t)limit_length) {
        output = (uint32_t)limit_length;
    }

    return output;
}

// USB EPバッファ取得処理
static uint32_t __not_in_flash_func(usb_ep_data_acquire)(
    uint32_t bit_depth,
    const void *ep,
    uint32_t in_length,
    float *buf_left_ch,
    float *buf_right_ch
) {
    uint32_t sample_num;
    // USBのバッファは64byte単位で割り当てられるので、16bit単位で読み出せる
    const int16_t *i16_ep = ep;
    const uint16_t *u16_ep = ep; // 24bitデータ処理のため int16_t -> uint16_t 型に変更
    volatile int32_t data = INT32_C(0);
    uint32_t length = UINT32_C(0);
    uint32_t count = UINT32_C(0);

    switch (bit_depth) {
        case UINT32_C(32):
            length = in_length / UINT32_C(4); // (4byte(32bit) /ch)
            length = buffer_length_limiter(audio_state.freq, length);
            sample_num = length;
            while (sample_num--) {
                data = (int32_t)((uint32_t)u16_ep[0] | ((uint32_t)u16_ep[1] << UINT32_C(16)));
                buf_left_ch[count] = (float)data;
                data = (int32_t)((uint32_t)u16_ep[2] | ((uint32_t)u16_ep[3] << UINT32_C(16)));
                buf_right_ch[count] = (float)data;
                u16_ep += UINT32_C(4);
                count++;
            }
            break;

        case UINT32_C(24):
            length = in_length / UINT32_C(3); // (3byte(24bit) /ch)
            length = buffer_length_limiter(audio_state.freq, length);
            sample_num = length;
            while (sample_num--) {
                data = (int32_t)(((uint32_t)u16_ep[0] << UINT32_C(8))
                                 | ((uint32_t)u16_ep[1] << UINT32_C(24)));
                buf_left_ch[count] = (float)data;
                data = (int32_t)(((uint32_t)u16_ep[1] & UINT32_C(0xFF00))
                                 | ((uint32_t)u16_ep[2] << UINT32_C(16)));
                buf_right_ch[count] = (float)data;
                u16_ep += UINT32_C(3);
                count++;
            }
            break;

        case UINT32_C(16):
        default:
            length = in_length / UINT32_C(2); // (2byte(16bit) /ch)
            length = buffer_length_limiter(audio_state.freq, length);
            sample_num = length;
            while (sample_num--) {
                data = (int32_t)((uint32_t)*i16_ep++ << UINT32_C(16));
                buf_left_ch[count] = (float)data;
                data = (int32_t)((uint32_t)*i16_ep++ << UINT32_C(16));
                buf_right_ch[count] = (float)data;
                count++;
            }
            break;
    }
    return length;
}

static void as_sync_packet(struct usb_endpoint *ep) {
    assert(ep->current_transfer);
    struct usb_buffer *buffer = usb_current_in_packet_buffer(ep);
    assert(buffer->data_max >= UINT16_C(3));
    buffer->data_len = UINT16_C(3);

    // Feedbackパラメータ計算 アップサンプリングバッファの使用率でFBをかけている
    float ratio = get_ratio_upsampling_core0(audio_state.freq);
    int32_t level_diff = SIZE_BUFFER_FB_THRESHOLD - get_size_using(&buffer_upsr_data_Lch_0);
    float deviation = (float)level_diff / ratio;
    int32_t adjust_value = saturation_i32((int32_t)deviation, FB_ADJ_LIMIT, -FB_ADJ_LIMIT);

    uint32_t feedback_fs = audio_state.freq + (uint32_t)adjust_value;
    uint32_t feedback = (feedback_fs << UINT32_C(14)) / UINT32_C(1000);

    buffer->data[0] = (uint8_t)feedback;
    buffer->data[1] = (uint8_t)(feedback >> UINT32_C(8));
    buffer->data[2] = (uint8_t)(feedback >> UINT32_C(16));

    usb_grow_transfer(ep->current_transfer, UINT32_C(1));
    usb_packet_done(ep);
}

static const struct usb_transfer_type as_transfer_type = {
    .on_packet = as_audio_packet,
    .initial_packet_count = UINT8_C(1),
};

static const struct usb_transfer_type as_sync_transfer_type = {
    .on_packet = as_sync_packet,
    .initial_packet_count = UINT8_C(1),
};

static struct usb_transfer as_transfer;
static struct usb_transfer as_sync_transfer;

static bool do_get_current(struct usb_setup_packet *setup) {
    if ((setup->bmRequestType & USB_REQ_TYPE_RECIPIENT_MASK) == USB_REQ_TYPE_RECIPIENT_INTERFACE) {
        switch (setup->wValue >> UINT16_C(8)) {
            case FEATURE_MUTE_CONTROL: {
                usb_start_tiny_control_in_transfer(audio_state.mute, UINT32_C(1));
                return true;
            }
            case FEATURE_VOLUME_CONTROL: {
                usb_start_tiny_control_in_transfer((uint32_t)audio_state.acq_volume, UINT32_C(2));
                return true;
            }
            default:
                break;
        }
    } else if ((setup->bmRequestType & USB_REQ_TYPE_RECIPIENT_MASK)
               == USB_REQ_TYPE_RECIPIENT_ENDPOINT) {
        if ((setup->wValue >> UINT16_C(8)) == ENDPOINT_FREQ_CONTROL) {
            usb_start_tiny_control_in_transfer(audio_state.freq, UINT32_C(3));
            return true;
        }
    }
    return false;
}

static bool do_get_minimum(struct usb_setup_packet *setup) {
    //    usb_debug("AUDIO_REQ_GET_MIN\n");

    if ((setup->bmRequestType & USB_REQ_TYPE_RECIPIENT_MASK) == USB_REQ_TYPE_RECIPIENT_INTERFACE) {
        switch (setup->wValue >> UINT16_C(8)) {
            case FEATURE_VOLUME_CONTROL: {
                usb_start_tiny_control_in_transfer((uint32_t)MIN_VOLUME, UINT32_C(2));
                return true;
            }
            default:
                break;
        }
    }
    return false;
}

static bool do_get_maximum(struct usb_setup_packet *setup) {
    //    usb_debug("AUDIO_REQ_GET_MAX\n");

    if ((setup->bmRequestType & USB_REQ_TYPE_RECIPIENT_MASK) == USB_REQ_TYPE_RECIPIENT_INTERFACE) {
        switch (setup->wValue >> UINT16_C(8)) {
            case FEATURE_VOLUME_CONTROL: {
                usb_start_tiny_control_in_transfer(MAX_VOLUME, UINT32_C(2));
                return true;
            }
            default:
                break;
        }
    }
    return false;
}

static bool do_get_resolution(struct usb_setup_packet *setup) {
    //    usb_debug("AUDIO_REQ_GET_RES\n");

    if ((setup->bmRequestType & USB_REQ_TYPE_RECIPIENT_MASK) == USB_REQ_TYPE_RECIPIENT_INTERFACE) {
        switch (setup->wValue >> UINT16_C(8)) {
            case FEATURE_VOLUME_CONTROL: {
                usb_start_tiny_control_in_transfer(VOLUME_RESOLUTION, UINT32_C(2));
                return true;
            }
            default:
                break;
        }
    }
    return false;
}

static struct audio_control_cmd {
    uint8_t cmd;
    uint8_t type;
    uint8_t cs;
    uint8_t cn;
    uint8_t unit;
    uint8_t len;
} audio_control_cmd_t;

static void audio_set_volume(int16_t volume) {
    audio_state.acq_volume = volume;
    volume_control();
}

static void audio_cmd_packet(struct usb_endpoint *ep) {
    assert(audio_control_cmd_t.cmd == AUDIO_REQ_SetCurrent);
    struct usb_buffer *buffer = usb_current_out_packet_buffer(ep);
    audio_control_cmd_t.cmd = UINT8_C(0);
    if (buffer->data_len >= audio_control_cmd_t.len) {
        if (audio_control_cmd_t.type == USB_REQ_TYPE_RECIPIENT_INTERFACE) {
            switch (audio_control_cmd_t.cs) {
                case FEATURE_MUTE_CONTROL: {
                    audio_state.mute = buffer->data[0];
                    if (audio_state.mute == true) {
                        volume_control(); // ミュート状態にするために音量制御関数を呼び出す
                    }
                    break;
                }
                case FEATURE_VOLUME_CONTROL: {
                    if (buffer->data_len < UINT16_C(2)) {
                        break;
                    }
                    uint32_t volume = buffer->data[0] | ((uint32_t)buffer->data[1] << UINT32_C(8));
                    audio_set_volume((int16_t)volume);
                    break;
                }
                default:
                    break;
            }
        } else if (audio_control_cmd_t.type == USB_REQ_TYPE_RECIPIENT_ENDPOINT) {
            if (audio_control_cmd_t.cs == ENDPOINT_FREQ_CONTROL
                && buffer->data_len >= UINT16_C(3)) {
                uint32_t new_freq = buffer->data[0] | ((uint32_t)buffer->data[1] << UINT32_C(8))
                                    | ((uint32_t)buffer->data[2] << UINT32_C(16));
                // 0などの周波数を受け入れると、PIOの分周率の計算が未定義動作になる
                if (is_supported_freq(new_freq) && audio_state.freq != new_freq) {
                    audio_state.freq = new_freq;
                    if (USE_ESS_DAC && KIND_ESS_DAC == ES9038Q2M) {
                        ess_dac_mute();
                    }
                    clear_ringbuffer(&buffer_ep_Lch);
                    clear_ringbuffer(&buffer_ep_Rch);
                    clear_ringbuffer(&buffer_upsr_data_Lch_0);
                    clear_ringbuffer(&buffer_upsr_data_Rch_0);
                    clear_bq_filter_delay();
                    renew_clock(is_high_power_mode);
                }
            }
        }
    }
    usb_start_empty_control_in_transfer_null_completion();
    // todo is there error handling?
}

static const struct usb_transfer_type audio_cmd_transfer_type = {
    .on_packet = audio_cmd_packet,
    .initial_packet_count = UINT8_C(1),
};

static bool as_set_alternate(__unused struct usb_interface *interface, uint alt) {
    assert(interface == &as_op_interface);
    switch (alt) {
        case UINT32_C(3):
            audio_state.bit_depth = UINT32_C(32);
            break;
        case UINT32_C(2):
            audio_state.bit_depth = UINT32_C(24);
            break;
        case UINT32_C(1):
            audio_state.bit_depth = UINT32_C(16);
            break;
        case UINT32_C(0):
        default:
            break;
    }
    //    usb_warn("SET ALTERNATE %d, bit_depth = %d\n", alt, audio_state.bit_depth);
    return alt < UINT32_C(4);
}

static bool do_set_current(struct usb_setup_packet *setup) {
#if 0
#ifndef NDEBUG
    usb_warn("AUDIO_REQ_SET_CUR\n");
#endif
#endif

    if (setup->wLength && setup->wLength < UINT16_C(64)) {
        audio_control_cmd_t.cmd = AUDIO_REQ_SetCurrent;
        audio_control_cmd_t.type = setup->bmRequestType & USB_REQ_TYPE_RECIPIENT_MASK;
        audio_control_cmd_t.len = (uint8_t)setup->wLength;
        audio_control_cmd_t.unit = (uint8_t)(setup->wIndex >> UINT16_C(8));
        audio_control_cmd_t.cs = (uint8_t)(setup->wValue >> UINT16_C(8));
        audio_control_cmd_t.cn = (uint8_t)setup->wValue;
        usb_start_control_out_transfer(&audio_cmd_transfer_type);
        return true;
    }
    return false;
}

static bool
ac_setup_request_handler(__unused struct usb_interface *interface, struct usb_setup_packet *setup) {
    setup = __builtin_assume_aligned(setup, UINT32_C(4));
    if (USB_REQ_TYPE_TYPE_CLASS == (setup->bmRequestType & USB_REQ_TYPE_TYPE_MASK)) {
        switch (setup->bRequest) {
            case AUDIO_REQ_SetCurrent:
                return do_set_current(setup);

            case AUDIO_REQ_GetCurrent:
                return do_get_current(setup);

            case AUDIO_REQ_GetMinimum:
                return do_get_minimum(setup);

            case AUDIO_REQ_GetMaximum:
                return do_get_maximum(setup);

            case AUDIO_REQ_GetResolution:
                return do_get_resolution(setup);

            default:
                break;
        }
    }
    return false;
}

static bool
as_setup_request_handler(__unused struct usb_endpoint *ep, struct usb_setup_packet *setup) {
    setup = __builtin_assume_aligned(setup, UINT32_C(4));
    if (USB_REQ_TYPE_TYPE_CLASS == (setup->bmRequestType & USB_REQ_TYPE_TYPE_MASK)) {
        switch (setup->bRequest) {
            case AUDIO_REQ_SetCurrent:
                return do_set_current(setup);

            case AUDIO_REQ_GetCurrent:
                return do_get_current(setup);

            case AUDIO_REQ_GetMinimum:
                return do_get_minimum(setup);

            case AUDIO_REQ_GetMaximum:
                return do_get_maximum(setup);

            case AUDIO_REQ_GetResolution:
                return do_get_resolution(setup);

            default:
                break;
        }
    }
    return false;
}

void usb_sound_card_init(void) {
    // msd_interface.setup_request_handler = msd_setup_request_handler;
    usb_interface_init(&ac_interface, &audio_device_config.ac_interface, NULL, UINT32_C(0), true);
    ac_interface.setup_request_handler = ac_setup_request_handler;

    static struct usb_endpoint *const op_endpoints[] = {&ep_op_out, &ep_op_sync};
    usb_interface_init(
        &as_op_interface,
        &audio_device_config.as_op_interface,
        op_endpoints,
        count_of(op_endpoints),
        true
    );
    as_op_interface.set_alternate_handler = as_set_alternate;
    ep_op_out.setup_request_handler = as_setup_request_handler;
    as_transfer.type = &as_transfer_type;
    usb_set_default_transfer(&ep_op_out, &as_transfer);
    as_sync_transfer.type = &as_sync_transfer_type;
    usb_set_default_transfer(&ep_op_sync, &as_sync_transfer);

    static struct usb_interface *const boot_device_interfaces[] = {
        &ac_interface,
        &as_op_interface,
    };
    __unused struct usb_device *device = usb_device_init(
        &boot_device_descriptor,
        &audio_device_config.descriptor,
        boot_device_interfaces,
        count_of(boot_device_interfaces),
        get_descriptor_string
    );
    assert(device);
    audio_set_volume(DEFAULT_VOLUME);
    //_audio_reconfigure();
    //    device->on_configure = _on_configure;
    usb_device_start();
}

// UAC Audio Packet受信時のデータ処理
static void as_audio_packet(struct usb_endpoint *ep) {
    struct usb_buffer *usb_buffer = usb_current_out_packet_buffer(ep);

    // ※uint8データ長をint16データ長(1/2)に変換
    uint32_t length = usb_buffer->data_len >> UINT16_C(1);

    static float ep_Lch[SIZE_EP_BUFFER];
    static float ep_Rch[SIZE_EP_BUFFER];
    static uint32_t last_freq = UINT32_C(0);
    static uint16_t last_ratio = UINT16_C(0);
    static uint16_t last_ratio_core1 = UINT16_C(0);
    static bool last_power = false;
    static float fft_gain_ratio = 1.0F;

    // usb epデータコピー
    length = usb_ep_data_acquire(audio_state.bit_depth, usb_buffer->data, length, ep_Lch, ep_Rch);

    now_playing++; // この処理が来ているかどうかを確認するための変数

    bool power_mode = is_high_power_mode;
    uint16_t ratio = get_ratio_upsampling_core0(audio_state.freq);
    uint16_t ratio_core1 = get_ratio_upsampling_core1();
    if (audio_state.freq != last_freq || ratio != last_ratio || ratio_core1 != last_ratio_core1
        || power_mode != last_power) {
        float gain_core0 = 1.0F;
        if (ratio == UINT16_C(8) && !power_mode) {
            const FFT_FIR_PROFILE *profile_stage1 =
                fft_fir_core0_select_profile(audio_state.freq, UINT16_C(4), power_mode);
            if (profile_stage1) {
                gain_core0 = profile_stage1->gain_ratio;
            } else {
                const FFT_FIR_PROFILE *profile =
                    fft_fir_core0_select_profile(audio_state.freq, ratio, power_mode);
                gain_core0 = profile ? profile->gain_ratio : 1.0F;
            }
        } else {
            const FFT_FIR_PROFILE *profile =
                fft_fir_core0_select_profile(audio_state.freq, ratio, power_mode);
            gain_core0 = profile ? profile->gain_ratio : 1.0F;
        }

        float gain_core1 = 1.0F;
        if (ratio_core1 > UINT16_C(1)) {
            uint32_t freq_in = audio_state.freq * get_ratio_upsampling_core0(audio_state.freq);
            const FFT_FIR_PROFILE *profile =
                fft_fir_core0_select_profile(freq_in, ratio_core1, power_mode);
            gain_core1 = profile ? profile->gain_ratio : 1.0F;
        }
        fft_gain_ratio = gain_core0 * gain_core1;
        last_freq = audio_state.freq;
        last_ratio = ratio;
        last_ratio_core1 = ratio_core1;
        last_power = power_mode;
    }

    float volume = audio_state.vol_float;
    float scale = volume * DEFAULT_GAIN_RATIO * fft_gain_ratio;
    arm_scale_f32(ep_Lch, scale, ep_Lch, length);
    arm_scale_f32(ep_Rch, scale, ep_Rch, length);

    ringbuf_write_array_no_spinlock((int32_t *)ep_Lch, length, &buffer_ep_Lch);
    ringbuf_write_array_no_spinlock((int32_t *)ep_Rch, length, &buffer_ep_Rch);

    // usb epデータコピー完了処理
    usb_grow_transfer(ep->current_transfer, UINT32_C(1));
    usb_packet_done(ep);
}
