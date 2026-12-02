/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "fft_fir_core0.h"

#include <stdint.h>
#include <string.h>

#include <arm_math.h>

#include "fft_fir_coef.h"

// 1ブロックの入力の、FFTによる畳み込み(オーバーラップ加算)の前提
static_assert(
    FFT_FIR_FFT_LEN == FFT_FIR_BLOCK_LEN * UINT32_C(2),
    "FFT length must be twice the block"
);

static float fft_time[FFT_FIR_FFT_LEN];
static float fft_freq[FFT_FIR_FFT_LEN];
// 入力ブロックのFFT 位相ごとにfft_freqを上書きするので、別に残しておく
static float input_freq[FFT_FIR_FFT_LEN];

typedef struct {
    // 位相ごとの、次のブロックに足す後半
    float overlap[FFT_FIR_MAX_UP_RATIO][FFT_FIR_BLOCK_LEN];
} FFT_FIR_STATE;

static FFT_FIR_STATE state_L;
static FFT_FIR_STATE state_R;

static arm_rfft_fast_instance_f32 rfft;
static bool rfft_ready = false;

// arm_rfft_fast_f32が対応する長さの論理和
static constexpr uint32_t FFT_FIR_RFFT_SUPPORTED_LENS =
    UINT32_C(32) | UINT32_C(64) | UINT32_C(128) | UINT32_C(256) | UINT32_C(512) | UINT32_C(1024)
    | UINT32_C(2048) | UINT32_C(4096);
static_assert(
    (FFT_FIR_FFT_LEN & FFT_FIR_RFFT_SUPPORTED_LENS) == FFT_FIR_FFT_LEN
        && (FFT_FIR_FFT_LEN & (FFT_FIR_FFT_LEN - UINT32_C(1))) == UINT32_C(0),
    "arm_rfft_fast_f32 does not support the FFT length"
);

// arm_rfft_fast_init_f32はすべての長さのテーブルを参照するので、長さごとの初期化関数を呼ぶ
// FFT_FIR_FFT_LENは定数なので、使わない長さのテーブルはリンクされない
static bool fft_fir_rfft_init(arm_rfft_fast_instance_f32 *inst) {
    arm_status status = ARM_MATH_ARGUMENT_ERROR;
    switch (FFT_FIR_FFT_LEN) {
        case UINT32_C(32):
            status = arm_rfft_fast_init_32_f32(inst);
            break;
        case UINT32_C(64):
            status = arm_rfft_fast_init_64_f32(inst);
            break;
        case UINT32_C(128):
            status = arm_rfft_fast_init_128_f32(inst);
            break;
        case UINT32_C(256):
            status = arm_rfft_fast_init_256_f32(inst);
            break;
        case UINT32_C(512):
            status = arm_rfft_fast_init_512_f32(inst);
            break;
        case UINT32_C(1024):
            status = arm_rfft_fast_init_1024_f32(inst);
            break;
        case UINT32_C(2048):
            status = arm_rfft_fast_init_2048_f32(inst);
            break;
        case UINT32_C(4096):
            status = arm_rfft_fast_init_4096_f32(inst);
            break;
        default:
            break;
    }
    return status == ARM_MATH_SUCCESS;
}

// arm_rfft_fast_f32の形式のスペクトル同士の積
// 先頭の2個は実数の直流とナイキスト周波数の成分、残りは複素数
static void
rfft_packed_mul_store(float *__restrict dst, const float *__restrict x, const float *__restrict h) {
    dst[0] = x[0] * h[0];
    dst[1] = x[1] * h[1];
    arm_cmplx_mult_cmplx_f32(
        x + UINT32_C(2),
        h + UINT32_C(2),
        dst + UINT32_C(2),
        (FFT_FIR_FFT_LEN / UINT32_C(2)) - UINT32_C(1)
    );
}

// 1チャンネルの1ブロックをup_ratio倍にする
// 位相ごとのタップを、FFTによる畳み込み(オーバーラップ加算)で入力にかけ、出力に位相の順に並べる
static void fft_fir_process(
    const FFT_FIR_PROFILE *profile,
    const float *input,
    float *output,
    FFT_FIR_STATE *state
) {
    uint32_t up_ratio = profile->up_ratio;

    memcpy(fft_time, input, sizeof(float) * FFT_FIR_BLOCK_LEN);
    memset(fft_time + FFT_FIR_BLOCK_LEN, 0, sizeof(float) * (FFT_FIR_FFT_LEN - FFT_FIR_BLOCK_LEN));
    arm_rfft_fast_f32(&rfft, fft_time, input_freq, UINT8_C(0));

    for (uint32_t phase = UINT32_C(0); phase < up_ratio; phase++) {
        rfft_packed_mul_store(fft_freq, input_freq, profile->h_fft + (phase * FFT_FIR_FFT_LEN));
        arm_rfft_fast_f32(&rfft, fft_freq, fft_time, UINT8_C(1));

        float *overlap = state->overlap[phase];
        float *out = output + phase;
        for (uint32_t i = UINT32_C(0); i < FFT_FIR_BLOCK_LEN; i++, out += up_ratio) {
            *out = fft_time[i] + overlap[i];
        }
        memcpy(overlap, fft_time + FFT_FIR_BLOCK_LEN, sizeof(float) * FFT_FIR_BLOCK_LEN);
    }
}

void fft_fir_core0_reset(void) {
    memset(&state_L, 0, sizeof(state_L));
    memset(&state_R, 0, sizeof(state_R));
}

const FFT_FIR_PROFILE *fft_fir_core0_select_profile(uint32_t freq, uint16_t ratio) {
    const FFT_FIR_PROFILE *profile;
    switch (freq) {
        case UINT32_C(44'100):
            profile = &fft_fir_profile_in44100_to_352800_u8;
            break;
        case UINT32_C(88'200):
            profile = &fft_fir_profile_in88200_to_352800_u4;
            break;
        case UINT32_C(48'000):
            profile = &fft_fir_profile_in48000_to_384000_u8;
            break;
        case UINT32_C(96'000):
            profile = &fft_fir_profile_in96000_to_384000_u4;
            break;
        default:
            return nullptr;
    }
    // I2Sの周波数を決めている倍率と違うプロファイルは使わない
    if (profile->up_ratio != ratio) {
        return nullptr;
    }
    return profile;
}

uint32_t fft_fir_core0_process_block(
    const FFT_FIR_PROFILE *profile,
    const float *in_L,
    const float *in_R,
    float *out_L,
    float *out_R
) {
    if (profile == nullptr || profile->up_ratio == UINT16_C(0)
        || profile->up_ratio > FFT_FIR_MAX_UP_RATIO) {
        return UINT32_C(0);
    }
    if (!rfft_ready) {
        if (!fft_fir_rfft_init(&rfft)) {
            return UINT32_C(0);
        }
        rfft_ready = true;
    }

    fft_fir_process(profile, in_L, out_L, &state_L);
    fft_fir_process(profile, in_R, out_R, &state_R);

    return FFT_FIR_BLOCK_LEN * profile->up_ratio;
}
