/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef FFT_FIR_CORE1_H_
#define FFT_FIR_CORE1_H_

#include <stdint.h>

#include "fft_fir_coef.h"

void fft_fir_core1_init(void);
void fft_fir_core1_reset(void);
[[nodiscard]] const FFT_FIR_PROFILE *
fft_fir_core1_select_profile(uint32_t freq, uint16_t ratio, bool is_high_power);
[[nodiscard]] uint32_t fft_fir_core1_process_block(
    const FFT_FIR_PROFILE *profile,
    const float *in_L,
    const float *in_R,
    float *out_L,
    float *out_R
);

#endif /* FFT_FIR_CORE1_H_ */
