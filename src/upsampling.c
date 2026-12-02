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

static float buffer_copy_from_ep_left_ch[FFT_FIR_BLOCK_LEN];
static float buffer_copy_from_ep_right_ch[FFT_FIR_BLOCK_LEN];
static float fft_output_L[FFT_FIR_MAX_OUTPUT];
static float fft_output_R[FFT_FIR_MAX_OUTPUT];

// 入力がFFT_FIR_BLOCK_LEN個たまったら、1ブロックをアップサンプリングする
void upsampling_process_core0(void) {
    const FFT_FIR_PROFILE *profile =
        fft_fir_core0_select_profile(active_freq, get_ratio_upsampling_core0(active_freq));
    if (profile == nullptr) {
        return;
    }

    uint32_t output_len = FFT_FIR_BLOCK_LEN * profile->up_ratio;

    if (get_size_using(&buffer_ep) < (int32_t)FFT_FIR_BLOCK_LEN) {
        return;
    }
    if (get_size_remain(&buffer_upsr_data_0) < (int32_t)output_len) {
        return;
    }

    if (!ringbuf_read_array(
            buffer_copy_from_ep_left_ch,
            buffer_copy_from_ep_right_ch,
            FFT_FIR_BLOCK_LEN,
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
