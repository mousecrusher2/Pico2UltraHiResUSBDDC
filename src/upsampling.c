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

// すべてのアップサンプリングフィルタの状態をクリアする
void clear_upsampling_state(void) {
    fft_fir_core0_reset();
}

static float buffer_copy_from_ep_left_ch[FFT_FIR_MAX_INPUT];
static float buffer_copy_from_ep_right_ch[FFT_FIR_MAX_INPUT];
static float fft_output_L[FFT_FIR_MAX_OUTPUT];
static float fft_output_R[FFT_FIR_MAX_OUTPUT];

void upsampling_process_core0(void) {
    int32_t size_buf = get_size_using(&buffer_ep);
    uint16_t ratio = get_ratio_upsampling_core0(active_freq);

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

    const FFT_FIR_PROFILE *profile = fft_fir_core0_select_profile(active_freq, ratio);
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
