/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

// CMSIS(arm_math.h)とhardware/sync.hはclangで定義が衝突するため、このファイルではTinyUSBをincludeしない

#include "usb_audio_packet.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include <arm_math.h>
#include <pico.h>

#include "common.h"
#include "fft_fir_coef.h"
#include "fft_fir_core0.h"
#include "ringbuffer.h"

// バッファ長制限 バッファオーバーラン防止処理
static uint32_t buffer_length_limiter(uint32_t freq, uint32_t length) {
    int32_t limit_length = get_size_remain(&buffer_upsr_data_0) / get_ratio_upsampling_core0(freq);

    limit_length = saturation_i32(limit_length, SIZE_EP_BUFFER, INT32_C(0));

    uint32_t output = length;
    if (length > (uint32_t)limit_length) {
        output = (uint32_t)limit_length;
    }

    return output;
}

// USB EPバッファ取得処理
static uint32_t __not_in_flash_func(usb_ep_data_acquire)(
    uint32_t freq,
    uint32_t bit_depth,
    const uint16_t *ep,
    uint32_t in_length,
    float *buf_left_ch,
    float *buf_right_ch
) {
    uint32_t sample_num;
    uint32_t length = UINT32_C(0);
    uint32_t count = UINT32_C(0);

    switch (bit_depth) {
        case UINT32_C(32):
            length = in_length / UINT32_C(4); // (4byte(32bit) /ch)
            length = buffer_length_limiter(freq, length);
            sample_num = length;
            while (sample_num--) {
                uint32_t data0 = ep[0];
                uint32_t data1 = ep[1];
                uint32_t data2 = ep[2];
                uint32_t data3 = ep[3];
                buf_left_ch[count] = (float)(int32_t)(data0 | (data1 << UINT32_C(16)));
                buf_right_ch[count] = (float)(int32_t)(data2 | (data3 << UINT32_C(16)));
                ep += UINT32_C(4);
                count++;
            }
            break;

        case UINT32_C(24):
            length = in_length / UINT32_C(3); // (3byte(24bit) /ch)
            length = buffer_length_limiter(freq, length);
            sample_num = length;
            while (sample_num--) {
                uint32_t data0 = ep[0];
                uint32_t data1 = ep[1];
                uint32_t data2 = ep[2];
                buf_left_ch[count] =
                    (float)(int32_t)((data0 << UINT32_C(8)) | (data1 << UINT32_C(24)));
                buf_right_ch[count] =
                    (float)(int32_t)((data1 & UINT32_C(0xFF00)) | (data2 << UINT32_C(16)));
                ep += UINT32_C(3);
                count++;
            }
            break;

        case UINT32_C(16):
        default:
            length = in_length / UINT32_C(2); // (2byte(16bit) /ch)
            length = buffer_length_limiter(freq, length);
            sample_num = length;
            while (sample_num--) {
                uint32_t data0 = ep[0];
                uint32_t data1 = ep[1];
                buf_left_ch[count] = (float)(int32_t)(data0 << UINT32_C(16));
                buf_right_ch[count] = (float)(int32_t)(data1 << UINT32_C(16));
                ep += UINT32_C(2);
                count++;
            }
            break;
    }
    return length;
}

// UAC Audio Packet受信時のデータ処理
void process_usb_audio_packet(const uint16_t *data, uint32_t byte_length) {
    // ※uint8データ長をint16データ長(1/2)に変換
    uint32_t length = byte_length >> UINT32_C(1);

    static float ep_Lch[SIZE_EP_BUFFER];
    static float ep_Rch[SIZE_EP_BUFFER];
    static uint32_t last_freq = UINT32_C(0);
    static uint16_t last_ratio = UINT16_C(0);
    static uint16_t last_ratio_core1 = UINT16_C(0);
    static bool last_power = false;
    static float fft_gain_ratio = 1.0F;

    // usb epデータコピー
    uint32_t freq = atomic_load_explicit(&audio_state.freq, memory_order_relaxed);
    uint32_t bit_depth = atomic_load_explicit(&audio_state.bit_depth, memory_order_relaxed);
    length = usb_ep_data_acquire(freq, bit_depth, data, length, ep_Lch, ep_Rch);

    // この処理が来ているかどうかを確認するための変数
    atomic_fetch_add_explicit(&now_playing, UINT32_C(1), memory_order_relaxed);

    bool power_mode = get_is_high_power_mode();
    uint16_t ratio = get_ratio_upsampling_core0(freq);
    uint16_t ratio_core1 = get_ratio_upsampling_core1();
    if (freq != last_freq || ratio != last_ratio || ratio_core1 != last_ratio_core1
        || power_mode != last_power) {
        float gain_core0 = 1.0F;
        if (ratio == UINT16_C(8) && !power_mode) {
            const FFT_FIR_PROFILE *profile_stage1 =
                fft_fir_core0_select_profile(freq, UINT16_C(4), power_mode);
            if (profile_stage1) {
                gain_core0 = profile_stage1->gain_ratio;
            } else {
                const FFT_FIR_PROFILE *profile =
                    fft_fir_core0_select_profile(freq, ratio, power_mode);
                gain_core0 = profile ? profile->gain_ratio : 1.0F;
            }
        } else {
            const FFT_FIR_PROFILE *profile = fft_fir_core0_select_profile(freq, ratio, power_mode);
            gain_core0 = profile ? profile->gain_ratio : 1.0F;
        }

        float gain_core1 = 1.0F;
        if (ratio_core1 > UINT16_C(1)) {
            uint32_t freq_in = freq * get_ratio_upsampling_core0(freq);
            const FFT_FIR_PROFILE *profile =
                fft_fir_core0_select_profile(freq_in, ratio_core1, power_mode);
            gain_core1 = profile ? profile->gain_ratio : 1.0F;
        }
        fft_gain_ratio = gain_core0 * gain_core1;
        last_freq = freq;
        last_ratio = ratio;
        last_ratio_core1 = ratio_core1;
        last_power = power_mode;
    }

    float volume = atomic_load_explicit(&audio_state.vol_float, memory_order_relaxed);
    float scale = volume * DEFAULT_GAIN_RATIO * fft_gain_ratio;
    arm_scale_f32(ep_Lch, scale, ep_Lch, length);
    arm_scale_f32(ep_Rch, scale, ep_Rch, length);

    ringbuf_write_array(ep_Lch, ep_Rch, length, &buffer_ep);
}
