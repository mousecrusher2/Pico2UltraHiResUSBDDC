/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef FFT_FIR_CORE0_H_
#define FFT_FIR_CORE0_H_

#include <stdint.h>

#include "fft_fir_coef.h"

void fft_fir_core0_reset(void);
// 入力の周波数と倍率に合うプロファイルを返す ないときはnullptrを返す
[[nodiscard]] const FFT_FIR_PROFILE *fft_fir_core0_select_profile(uint32_t freq, uint16_t ratio);
// 左右それぞれFFT_FIR_BLOCK_LEN個の入力をup_ratio倍にし、1チャンネルあたりの出力の数を返す
// 処理できないときは0を返す
[[nodiscard]] uint32_t fft_fir_core0_process_block(
    const FFT_FIR_PROFILE *profile,
    const float *in_L,
    const float *in_R,
    float *out_L,
    float *out_R
);

#endif /* FFT_FIR_CORE0_H_ */
