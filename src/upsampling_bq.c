/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

// CMSIS(arm_math.h)とhardware/sync.hはclangで定義が衝突するため、このファイルではhardware/sync.hをincludeしない

#include "upsampling_bq.h"

#include <stdint.h>
#include <stdlib.h>

#include <arm_math.h>
#include <pico.h>

#include "upsampling.h"

// 双二次フィルタ構造体
static arm_biquad_casd_df1_inst_f32 biquad_filter3L;
static arm_biquad_casd_df1_inst_f32 biquad_filter3R;
static arm_biquad_casd_df1_inst_f32 biquad_filter4L;
static arm_biquad_casd_df1_inst_f32 biquad_filter4R;

// 双二次フィルタ状態バッファ
static float biquad3L_state[SIZE_BQ_FILTER_3 * UINT32_C(4)];
static float biquad3R_state[SIZE_BQ_FILTER_3 * UINT32_C(4)];
static float biquad4L_state[SIZE_BQ_FILTER_4 * UINT32_C(4)];
static float biquad4R_state[SIZE_BQ_FILTER_4 * UINT32_C(4)];

// 双二次フィルタ係数
static float biquad3_coeffs[SIZE_BQ_FILTER_3 * UINT32_C(5)];
static float biquad4_coeffs[SIZE_BQ_FILTER_4 * UINT32_C(5)];

// BiQuad-IIRフィルタの係数を初期化する
void upsampling_bq_init(void) {
    for (uint16_t i = UINT16_C(0); i < SIZE_BQ_FILTER_3; i++) {
        biquad3_coeffs[i * UINT16_C(5) + UINT16_C(0)] = coef_bq_filter_2x_3[i][0];
        biquad3_coeffs[i * UINT16_C(5) + UINT16_C(1)] = coef_bq_filter_2x_3[i][1];
        biquad3_coeffs[i * UINT16_C(5) + UINT16_C(2)] = coef_bq_filter_2x_3[i][2];
        biquad3_coeffs[i * UINT16_C(5) + UINT16_C(3)] = -coef_bq_filter_2x_3[i][4];
        biquad3_coeffs[i * UINT16_C(5) + UINT16_C(4)] = -coef_bq_filter_2x_3[i][5];
    }
    arm_biquad_cascade_df1_init_f32(
        &biquad_filter3L,
        SIZE_BQ_FILTER_3,
        biquad3_coeffs,
        biquad3L_state
    );
    arm_biquad_cascade_df1_init_f32(
        &biquad_filter3R,
        SIZE_BQ_FILTER_3,
        biquad3_coeffs,
        biquad3R_state
    );

    for (uint16_t i = UINT16_C(0); i < SIZE_BQ_FILTER_4; i++) {
        biquad4_coeffs[i * UINT16_C(5) + UINT16_C(0)] = coef_bq_filter_4x_0[i][0];
        biquad4_coeffs[i * UINT16_C(5) + UINT16_C(1)] = coef_bq_filter_4x_0[i][1];
        biquad4_coeffs[i * UINT16_C(5) + UINT16_C(2)] = coef_bq_filter_4x_0[i][2];
        biquad4_coeffs[i * UINT16_C(5) + UINT16_C(3)] = -coef_bq_filter_4x_0[i][4];
        biquad4_coeffs[i * UINT16_C(5) + UINT16_C(4)] = -coef_bq_filter_4x_0[i][5];
    }
    arm_biquad_cascade_df1_init_f32(
        &biquad_filter4L,
        SIZE_BQ_FILTER_4,
        biquad4_coeffs,
        biquad4L_state
    );
    arm_biquad_cascade_df1_init_f32(
        &biquad_filter4R,
        SIZE_BQ_FILTER_4,
        biquad4_coeffs,
        biquad4R_state
    );
}

// BiQuad-IIRフィルタの遅延バッファをクリアする
void upsampling_bq_clear_state(void) {
    for (uint16_t i = UINT16_C(0); i < SIZE_BQ_DELAY_3 * UINT32_C(4); i++) {
        biquad3L_state[i] = 0.0F;
        biquad3R_state[i] = 0.0F;
    }
    for (uint16_t i = UINT16_C(0); i < SIZE_BQ_DELAY_4 * UINT32_C(4); i++) {
        biquad4L_state[i] = 0.0F;
        biquad4R_state[i] = 0.0F;
    }
}

// upsampling biquad IIR filter NOS統合版 (RAM上で実行する)
static uint32_t __not_in_flash_func(fast_BQ_filter_2x_3)(
    uint32_t length,
    float *p_in,
    float *p_out,
    arm_biquad_casd_df1_inst_f32 *S
) {
    if (length == UINT32_C(0)) {
        return UINT32_C(0);
    }

    uint32_t length_buffer = length;
    float *NOS_buffer = (float *)malloc(sizeof(float) * (length << UINT32_C(1)));
    float *p_NOS_buffer = NOS_buffer;

    // サンプル数を2倍にする NOS方式
    while (length_buffer--) {
        *(p_NOS_buffer++) = *p_in;
        *(p_NOS_buffer++) = *(p_in++);
    }

    // BiQuad-IIRフィルタを実行する
    arm_biquad_cascade_df1_f32(S, NOS_buffer, p_out, length << UINT32_C(1));

    free(NOS_buffer);
    return length << UINT32_C(1);
}

// upsampling biquad IIR filter NOS統合版 (RAM上で実行する)
static uint32_t __not_in_flash_func(fast_BQ_filter_4x_0)(
    uint32_t length,
    float *p_in,
    float *p_out,
    arm_biquad_casd_df1_inst_f32 *S
) {
    if (length == UINT32_C(0)) {
        return UINT32_C(0);
    }

    uint32_t length_buffer = length;
    float *NOS_buffer = (float *)malloc(sizeof(float) * (length << UINT32_C(2)));
    float *p_NOS_buffer = NOS_buffer;

    // サンプル数を4倍にする NOS方式
    while (length_buffer--) {
        *(p_NOS_buffer++) = *p_in;
        *(p_NOS_buffer++) = *p_in;
        *(p_NOS_buffer++) = *p_in;
        *(p_NOS_buffer++) = *(p_in++);
    }

    // BiQuad-IIRフィルタを実行する
    arm_biquad_cascade_df1_f32(S, NOS_buffer, p_out, length << UINT32_C(2));

    free(NOS_buffer);
    return length << UINT32_C(2);
}

uint32_t __not_in_flash_func(upsampling_bq_2x)(
    float *in_L,
    float *in_R,
    float *out_L,
    float *out_R,
    uint32_t length
) {
    uint32_t len_L = fast_BQ_filter_2x_3(length, in_L, out_L, &biquad_filter3L);
    fast_BQ_filter_2x_3(length, in_R, out_R, &biquad_filter3R);
    return len_L;
}

uint32_t __not_in_flash_func(upsampling_bq_4x)(
    float *in_L,
    float *in_R,
    float *out_L,
    float *out_R,
    uint32_t length
) {
    uint32_t len_L = fast_BQ_filter_4x_0(length, in_L, out_L, &biquad_filter4L);
    fast_BQ_filter_4x_0(length, in_R, out_R, &biquad_filter4R);
    return len_L;
}
