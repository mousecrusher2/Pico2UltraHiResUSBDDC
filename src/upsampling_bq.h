/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef UPSAMPLING_BQ_H_
#define UPSAMPLING_BQ_H_

#include <stdint.h>

void upsampling_bq_init(void);
void upsampling_bq_clear_state(void);
[[nodiscard]] uint32_t
upsampling_bq_2x(float *in_L, float *in_R, float *out_L, float *out_R, uint32_t length);
[[nodiscard]] uint32_t
upsampling_bq_4x(float *in_L, float *in_R, float *out_L, float *out_R, uint32_t length);

#endif /* UPSAMPLING_BQ_H_ */
