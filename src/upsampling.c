/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "upsampling.h"

#include <stdint.h>

#include "common.h"
#include "fft_fir_coef.h"
#include "fft_fir_core0.h"
#include "ringbuffer.h"

// 2倍ハーフバンドFIR(時間領域)
static float hb_state_L_44[FFT_FIR_HALF_BAND_EVEN_TAPS_44];
static float hb_state_R_44[FFT_FIR_HALF_BAND_EVEN_TAPS_44];
static float hb_state_L_48[FFT_FIR_HALF_BAND_EVEN_TAPS_48];
static float hb_state_R_48[FFT_FIR_HALF_BAND_EVEN_TAPS_48];

static void halfband_interp2(
    const float *input,
    float *output,
    uint32_t length,
    const float *even_taps,
    uint32_t even_taps_len,
    float center,
    uint32_t center_index,
    float *state
) {
    for (uint32_t n = UINT32_C(0); n < length; n++) {
        for (uint32_t i = even_taps_len - UINT32_C(1); i > UINT32_C(0); i--) {
            state[i] = state[i - UINT32_C(1)];
        }
        state[0] = input[n];

        float acc = 0.0F;
        for (uint32_t i = UINT32_C(0); i < even_taps_len; i++) {
            acc += even_taps[i] * state[i];
        }

        output[(n * UINT32_C(2))] = acc;
        output[(n * UINT32_C(2)) + UINT32_C(1)] = center * state[center_index];
    }
}

// すべてのアップサンプリングフィルタの状態をクリアする
void clear_upsampling_state(void) {
    for (uint16_t i = UINT16_C(0); i < FFT_FIR_HALF_BAND_EVEN_TAPS_44; i++) {
        hb_state_L_44[i] = 0.0F;
        hb_state_R_44[i] = 0.0F;
    }
    for (uint16_t i = UINT16_C(0); i < FFT_FIR_HALF_BAND_EVEN_TAPS_48; i++) {
        hb_state_L_48[i] = 0.0F;
        hb_state_R_48[i] = 0.0F;
    }
    fft_fir_core0_reset();
}

static float buffer_copy_from_ep_left_ch[FFT_FIR_MAX_INPUT];
static float buffer_copy_from_ep_right_ch[FFT_FIR_MAX_INPUT];
static float fft_stage1_L[FFT_FIR_MAX_OUTPUT];
static float fft_stage1_R[FFT_FIR_MAX_OUTPUT];
static float fft_output_L[FFT_FIR_MAX_OUTPUT];
static float fft_output_R[FFT_FIR_MAX_OUTPUT];

void upsampling_process_core0(void) {
    int32_t size_buf = get_size_using(&buffer_ep);
    uint16_t ratio = get_ratio_upsampling_core0(active_freq);
    bool is_44k1_family = (active_freq == UINT32_C(44'100) || active_freq == UINT32_C(88'200));

    if (size_buf <= INT32_C(0)) {
        return;
    }

    if (ratio <= UINT16_C(1)) {
        uint32_t length = (uint32_t)saturation_i32(size_buf, FFT_FIR_MAX_INPUT, INT32_C(0));
        if (get_size_remain(&buffer_upsr_data_0) < (int32_t)length) {
            return;
        }

        if (!ringbuf_read_array(
                buffer_copy_from_ep_left_ch,
                buffer_copy_from_ep_right_ch,
                length,
                &buffer_ep
            )) {
            return;
        }

        ringbuf_write_array(
            buffer_copy_from_ep_left_ch,
            buffer_copy_from_ep_right_ch,
            length,
            &buffer_upsr_data_0
        );
        return;
    }

    // Low Powerモードの8倍は、4倍のフィルタとハーフバンドの2倍の2段で行う
    if (ratio == UINT16_C(8) && !get_is_high_power_mode()) {
        uint16_t stage1_ratio = UINT16_C(4);
        const FFT_FIR_PROFILE *profile_stage1 =
            fft_fir_core0_select_profile(active_freq, stage1_ratio, get_is_high_power_mode());
        if (profile_stage1 == nullptr) {
            return;
        }

        uint32_t input_len = profile_stage1->input_len;
        uint32_t stage1_out_len = input_len * stage1_ratio;
        uint32_t output_len = stage1_out_len * UINT32_C(2);

        if (size_buf < (int32_t)input_len) {
            return;
        }
        if (get_size_remain(&buffer_upsr_data_0) < (int32_t)output_len) {
            return;
        }

        if (!ringbuf_read_array(
                buffer_copy_from_ep_left_ch,
                buffer_copy_from_ep_right_ch,
                input_len,
                &buffer_ep
            )) {
            return;
        }

        uint32_t produced_stage1 = fft_fir_core0_process_block(
            profile_stage1,
            buffer_copy_from_ep_left_ch,
            buffer_copy_from_ep_right_ch,
            fft_stage1_L,
            fft_stage1_R
        );
        if (produced_stage1 == UINT32_C(0) || produced_stage1 != stage1_out_len) {
            return;
        }

        const float *hb_even = is_44k1_family ? fft_fir_halfband_even_44 : fft_fir_halfband_even_48;
        float hb_center = is_44k1_family ? fft_fir_halfband_center_44 : fft_fir_halfband_center_48;
        uint32_t hb_len =
            is_44k1_family ? FFT_FIR_HALF_BAND_EVEN_TAPS_44 : FFT_FIR_HALF_BAND_EVEN_TAPS_48;
        uint32_t hb_center_index =
            is_44k1_family ? FFT_FIR_HALF_BAND_CENTER_INDEX_44 : FFT_FIR_HALF_BAND_CENTER_INDEX_48;
        float *hb_state_L = is_44k1_family ? hb_state_L_44 : hb_state_L_48;
        float *hb_state_R = is_44k1_family ? hb_state_R_44 : hb_state_R_48;

        halfband_interp2(
            fft_stage1_L,
            fft_output_L,
            produced_stage1,
            hb_even,
            hb_len,
            hb_center,
            hb_center_index,
            hb_state_L
        );
        halfband_interp2(
            fft_stage1_R,
            fft_output_R,
            produced_stage1,
            hb_even,
            hb_len,
            hb_center,
            hb_center_index,
            hb_state_R
        );

        ringbuf_write_array(fft_output_L, fft_output_R, output_len, &buffer_upsr_data_0);
        return;
    }

    const FFT_FIR_PROFILE *profile =
        fft_fir_core0_select_profile(active_freq, ratio, get_is_high_power_mode());
    if (profile == nullptr) {
        return;
    }

    uint32_t input_len = profile->input_len;
    uint32_t output_len = input_len * profile->up_ratio;

    if (size_buf < (int32_t)input_len) {
        return;
    }
    if (get_size_remain(&buffer_upsr_data_0) < (int32_t)output_len) {
        return;
    }

    if (!ringbuf_read_array(
            buffer_copy_from_ep_left_ch,
            buffer_copy_from_ep_right_ch,
            input_len,
            &buffer_ep
        )) {
        return;
    }

    uint32_t produced = fft_fir_core0_process_block(
        profile,
        buffer_copy_from_ep_left_ch,
        buffer_copy_from_ep_right_ch,
        fft_output_L,
        fft_output_R
    );
    if (produced == UINT32_C(0)) {
        return;
    }

    ringbuf_write_array(fft_output_L, fft_output_R, produced, &buffer_upsr_data_0);
}
