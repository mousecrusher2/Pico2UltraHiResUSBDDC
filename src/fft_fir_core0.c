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

static constexpr uint32_t FFT_FIR_RFFT_CACHE_SLOTS = UINT32_C(4);

static_assert(FFT_FIR_MAX_FFT_LEN >= FFT_FIR_MAX_INPUT * UINT32_C(2), "head FFT does not fit");
static_assert(FFT_FIR_MAX_FFT_LEN >= FFT_FIR_TAIL_FFT_LEN, "tail FFT does not fit");

static float fft_time[FFT_FIR_MAX_FFT_LEN];
static float fft_freq[FFT_FIR_MAX_FFT_LEN];
// 入力ブロックのFFT 位相ごとにfft_freqを上書きするので、別に残しておく
static float input_freq[FFT_FIR_MAX_INPUT * UINT32_C(2)];

typedef struct {
    // head: 位相ごとの、次のブロックに足す後半
    float head_overlap[FFT_FIR_MAX_UP_RATIO][FFT_FIR_MAX_INPUT];
    // tail: tail_block_len個たまるまでの入力
    float tail_in[FFT_FIR_TAIL_BLOCK_LEN];
    uint32_t tail_in_fill;
    // tail: 直近tail_parts個の、tail_block_len個ずつの入力のFFT(リングバッファ)
    float tail_x_hist[FFT_FIR_MAX_TAIL_PARTS][FFT_FIR_TAIL_FFT_LEN];
    uint32_t tail_hist_index;
    // tail: 位相ごとの、次のブロックに足す後半
    float tail_overlap[FFT_FIR_MAX_UP_RATIO][FFT_FIR_TAIL_BLOCK_LEN];
    // tail: 位相ごとの結果 headの出力にinput_len個ずつ足していく
    float tail_out[FFT_FIR_MAX_UP_RATIO][FFT_FIR_TAIL_BLOCK_LEN];
    uint32_t tail_out_index;
} FFT_FIR_STATE;

static FFT_FIR_STATE state_L;
static FFT_FIR_STATE state_R;

typedef struct {
    uint16_t fft_len;
    bool ready;
    arm_rfft_fast_instance_f32 inst;
} FFT_FIR_RFFT_CACHE;

static FFT_FIR_RFFT_CACHE rfft_cache[FFT_FIR_RFFT_CACHE_SLOTS];

// arm_rfft_fast_f32が対応する長さの論理和
static constexpr uint32_t FFT_FIR_RFFT_SUPPORTED_LENS =
    UINT32_C(32) | UINT32_C(64) | UINT32_C(128) | UINT32_C(256) | UINT32_C(512) | UINT32_C(1024)
    | UINT32_C(2048) | UINT32_C(4096);
static_assert(
    (FFT_FIR_USED_FFT_LENS & ~FFT_FIR_RFFT_SUPPORTED_LENS) == UINT32_C(0),
    "arm_rfft_fast_f32 does not support an FFT length"
);

// arm_rfft_fast_init_f32はすべての長さのテーブルを参照するので、長さごとの初期化関数を呼ぶ
// プロファイルが使わない長さは条件が定数の偽になり、その長さのテーブルはリンクされない
static bool fft_fir_rfft_init(arm_rfft_fast_instance_f32 *inst, uint16_t fft_len) {
    arm_status status = ARM_MATH_ARGUMENT_ERROR;
    switch (fft_len) {
        case UINT16_C(32):
            if ((FFT_FIR_USED_FFT_LENS & UINT32_C(32)) != UINT32_C(0)) {
                status = arm_rfft_fast_init_32_f32(inst);
            }
            break;
        case UINT16_C(64):
            if ((FFT_FIR_USED_FFT_LENS & UINT32_C(64)) != UINT32_C(0)) {
                status = arm_rfft_fast_init_64_f32(inst);
            }
            break;
        case UINT16_C(128):
            if ((FFT_FIR_USED_FFT_LENS & UINT32_C(128)) != UINT32_C(0)) {
                status = arm_rfft_fast_init_128_f32(inst);
            }
            break;
        case UINT16_C(256):
            if ((FFT_FIR_USED_FFT_LENS & UINT32_C(256)) != UINT32_C(0)) {
                status = arm_rfft_fast_init_256_f32(inst);
            }
            break;
        case UINT16_C(512):
            if ((FFT_FIR_USED_FFT_LENS & UINT32_C(512)) != UINT32_C(0)) {
                status = arm_rfft_fast_init_512_f32(inst);
            }
            break;
        case UINT16_C(1024):
            if ((FFT_FIR_USED_FFT_LENS & UINT32_C(1024)) != UINT32_C(0)) {
                status = arm_rfft_fast_init_1024_f32(inst);
            }
            break;
        case UINT16_C(2048):
            if ((FFT_FIR_USED_FFT_LENS & UINT32_C(2048)) != UINT32_C(0)) {
                status = arm_rfft_fast_init_2048_f32(inst);
            }
            break;
        case UINT16_C(4096):
            if ((FFT_FIR_USED_FFT_LENS & UINT32_C(4096)) != UINT32_C(0)) {
                status = arm_rfft_fast_init_4096_f32(inst);
            }
            break;
        default:
            break;
    }
    return status == ARM_MATH_SUCCESS;
}

static arm_rfft_fast_instance_f32 *fft_fir_get_rfft(uint16_t fft_len) {
    for (uint32_t i = UINT32_C(0); i < FFT_FIR_RFFT_CACHE_SLOTS; i++) {
        if (rfft_cache[i].ready && rfft_cache[i].fft_len == fft_len) {
            return &rfft_cache[i].inst;
        }
    }
    for (uint32_t i = UINT32_C(0); i < FFT_FIR_RFFT_CACHE_SLOTS; i++) {
        if (!rfft_cache[i].ready) {
            if (!fft_fir_rfft_init(&rfft_cache[i].inst, fft_len)) {
                return nullptr;
            }
            rfft_cache[i].fft_len = fft_len;
            rfft_cache[i].ready = true;
            return &rfft_cache[i].inst;
        }
    }
    return nullptr;
}

static void rfft_packed_mul_store(
    float *__restrict dst,
    const float *__restrict x,
    const float *__restrict h,
    uint32_t fft_len
) {
    dst[0] = x[0] * h[0];
    dst[1] = x[1] * h[1];
    uint32_t half = fft_len / UINT32_C(2);
    if (half > UINT32_C(1)) {
        arm_cmplx_mult_cmplx_f32(
            x + UINT32_C(2),
            h + UINT32_C(2),
            dst + UINT32_C(2),
            half - UINT32_C(1)
        );
    }
}

static void rfft_packed_mul_accum(
    float *__restrict dst,
    const float *__restrict x,
    const float *__restrict h,
    float *__restrict scratch,
    uint32_t fft_len
) {
    dst[0] += x[0] * h[0];
    dst[1] += x[1] * h[1];
    uint32_t half = fft_len / UINT32_C(2);
    if (half > UINT32_C(1)) {
        arm_cmplx_mult_cmplx_f32(
            x + UINT32_C(2),
            h + UINT32_C(2),
            scratch + UINT32_C(2),
            half - UINT32_C(1)
        );
        arm_add_f32(
            dst + UINT32_C(2),
            scratch + UINT32_C(2),
            dst + UINT32_C(2),
            (half - UINT32_C(1)) * UINT32_C(2)
        );
    }
}

// プロファイルの長さがバッファと処理の前提に合うか
static bool fft_fir_profile_is_valid(const FFT_FIR_PROFILE *profile) {
    uint32_t input_len = profile->input_len;
    uint32_t up_ratio = profile->up_ratio;
    if (input_len == UINT32_C(0) || input_len > FFT_FIR_MAX_INPUT
        || profile->head_fft_len != input_len * UINT32_C(2)) {
        return false;
    }
    if (up_ratio == UINT32_C(0) || up_ratio > FFT_FIR_MAX_UP_RATIO) {
        return false;
    }
    if (profile->tail_parts == UINT32_C(0)) {
        return true;
    }

    uint32_t tail_block_len = profile->tail_block_len;
    // tailの結果はtail_block_len - input_len個遅れて足すので、その遅れはinput_len以下にする
    if (tail_block_len < input_len || tail_block_len > input_len * UINT32_C(2)
        || (tail_block_len % input_len) != UINT32_C(0)) {
        return false;
    }
    if (tail_block_len > FFT_FIR_TAIL_BLOCK_LEN
        || profile->tail_fft_len != tail_block_len * UINT32_C(2)) {
        return false;
    }
    return profile->tail_parts <= FFT_FIR_MAX_TAIL_PARTS && profile->h_tail_fft != nullptr;
}

// 1チャンネルの1ブロックをup_ratio倍にする
// 位相ごとのタップの先頭input_len個(head)を、FFTによる畳み込み(オーバーラップ加算)で入力にかけ、
// 出力に位相の順に並べる
static void fft_fir_process_head(
    const FFT_FIR_PROFILE *profile,
    arm_rfft_fast_instance_f32 *rfft,
    const float *input,
    float *output,
    FFT_FIR_STATE *state
) {
    uint32_t input_len = profile->input_len;
    uint32_t up_ratio = profile->up_ratio;
    uint32_t fft_len = profile->head_fft_len;

    memcpy(fft_time, input, sizeof(float) * input_len);
    memset(fft_time + input_len, 0, sizeof(float) * (fft_len - input_len));
    arm_rfft_fast_f32(rfft, fft_time, input_freq, UINT8_C(0));

    for (uint32_t phase = UINT32_C(0); phase < up_ratio; phase++) {
        rfft_packed_mul_store(
            fft_freq,
            input_freq,
            profile->h_head_fft + (phase * fft_len),
            fft_len
        );
        arm_rfft_fast_f32(rfft, fft_freq, fft_time, UINT8_C(1));

        float *overlap = state->head_overlap[phase];
        float *out = output + phase;
        for (uint32_t i = UINT32_C(0); i < input_len; i++, out += up_ratio) {
            *out = fft_time[i] + overlap[i];
        }
        memcpy(overlap, fft_time + input_len, sizeof(float) * input_len);
    }
}

// 1チャンネルの1ブロックの出力に、残りのタップ(tail)の畳み込みを足す
// tail_block_len個の入力がたまるたびに、直近tail_parts個の入力ブロックとtailの係数の積の和から
// 位相ごとの結果を求め、それをheadの出力にinput_len個ずつ足す
// 結果はtail_block_len - input_len個遅れて足されるので、係数はその分だけ前にずらしてある
// (make_digitalFilter/make_fft_fir_coef.pyのbuild_head_tail_fft)
static void fft_fir_process_tail(
    const FFT_FIR_PROFILE *profile,
    arm_rfft_fast_instance_f32 *rfft,
    const float *input,
    float *output,
    FFT_FIR_STATE *state
) {
    uint32_t input_len = profile->input_len;
    uint32_t up_ratio = profile->up_ratio;
    uint32_t block_len = profile->tail_block_len;
    uint32_t fft_len = profile->tail_fft_len;
    uint32_t parts = profile->tail_parts;

    // プロファイルが変わっても、バッファの外を読み書きしない
    if (state->tail_in_fill + input_len > block_len) {
        state->tail_in_fill = UINT32_C(0);
    }
    if (state->tail_out_index + input_len > block_len) {
        state->tail_out_index = UINT32_C(0);
    }
    if (state->tail_hist_index >= parts) {
        state->tail_hist_index = UINT32_C(0);
    }

    memcpy(state->tail_in + state->tail_in_fill, input, sizeof(float) * input_len);
    state->tail_in_fill += input_len;

    if (state->tail_in_fill == block_len) {
        memcpy(fft_time, state->tail_in, sizeof(float) * block_len);
        memset(fft_time + block_len, 0, sizeof(float) * (fft_len - block_len));
        arm_rfft_fast_f32(rfft, fft_time, state->tail_x_hist[state->tail_hist_index], UINT8_C(0));

        for (uint32_t phase = UINT32_C(0); phase < up_ratio; phase++) {
            const float *h_phase = profile->h_tail_fft + (phase * parts * fft_len);
            uint32_t hist_index = state->tail_hist_index;
            rfft_packed_mul_store(fft_freq, state->tail_x_hist[hist_index], h_phase, fft_len);
            // part個前の入力ブロックに、part番目の係数をかける
            for (uint32_t part = UINT32_C(1); part < parts; part++) {
                hist_index =
                    (hist_index == UINT32_C(0)) ? parts - UINT32_C(1) : hist_index - UINT32_C(1);
                rfft_packed_mul_accum(
                    fft_freq,
                    state->tail_x_hist[hist_index],
                    h_phase + (part * fft_len),
                    fft_time,
                    fft_len
                );
            }
            arm_rfft_fast_f32(rfft, fft_freq, fft_time, UINT8_C(1));

            float *overlap = state->tail_overlap[phase];
            arm_add_f32(fft_time, overlap, state->tail_out[phase], block_len);
            memcpy(overlap, fft_time + block_len, sizeof(float) * block_len);
        }

        state->tail_hist_index++;
        if (state->tail_hist_index >= parts) {
            state->tail_hist_index = UINT32_C(0);
        }
        state->tail_in_fill = UINT32_C(0);
        state->tail_out_index = UINT32_C(0);
    }

    for (uint32_t phase = UINT32_C(0); phase < up_ratio; phase++) {
        const float *tail_out = state->tail_out[phase] + state->tail_out_index;
        float *out = output + phase;
        for (uint32_t i = UINT32_C(0); i < input_len; i++, out += up_ratio) {
            *out += tail_out[i];
        }
    }
    state->tail_out_index += input_len;
    if (state->tail_out_index >= block_len) {
        state->tail_out_index = UINT32_C(0);
    }
}

void fft_fir_core0_reset(void) {
    memset(&state_L, 0, sizeof(state_L));
    memset(&state_R, 0, sizeof(state_R));
}

// Low Powerモードの8倍は、4倍のフィルタとハーフバンドの2段で行う(upsampling.c)ので、ここでは選ばない
const FFT_FIR_PROFILE *
fft_fir_core0_select_profile(uint32_t freq, uint16_t ratio, bool is_high_power) {
    switch (freq) {
        case UINT32_C(44'100):
            if (ratio == UINT16_C(8) && is_high_power) {
                return &fft_fir_profile_in44100_to_352800_u8_hp;
            }
            if (ratio == UINT16_C(4)) {
                return is_high_power ? &fft_fir_profile_in44100_to_176400_u4_hp
                                     : &fft_fir_profile_in44100_to_176400_u4_lp;
            }
            break;
        case UINT32_C(88'200):
            if (ratio == UINT16_C(4)) {
                return is_high_power ? &fft_fir_profile_in88200_to_352800_u4_hp
                                     : &fft_fir_profile_in88200_to_352800_u4_lp;
            }
            if (ratio == UINT16_C(2)) {
                return is_high_power ? &fft_fir_profile_in88200_to_176400_u2_hp
                                     : &fft_fir_profile_in88200_to_176400_u2_lp;
            }
            break;
        case UINT32_C(48'000):
            if (ratio == UINT16_C(8) && is_high_power) {
                return &fft_fir_profile_in48000_to_384000_u8_hp;
            }
            if (ratio == UINT16_C(4)) {
                return is_high_power ? &fft_fir_profile_in48000_to_192000_u4_hp
                                     : &fft_fir_profile_in48000_to_192000_u4_lp;
            }
            break;
        case UINT32_C(96'000):
            if (ratio == UINT16_C(4)) {
                return is_high_power ? &fft_fir_profile_in96000_to_384000_u4_hp
                                     : &fft_fir_profile_in96000_to_384000_u4_lp;
            }
            if (ratio == UINT16_C(2)) {
                return is_high_power ? &fft_fir_profile_in96000_to_192000_u2_hp
                                     : &fft_fir_profile_in96000_to_192000_u2_lp;
            }
            break;
        default:
            break;
    }
    return nullptr;
}

uint32_t fft_fir_core0_process_block(
    const FFT_FIR_PROFILE *profile,
    const float *in_L,
    const float *in_R,
    float *out_L,
    float *out_R
) {
    if (profile == nullptr || !fft_fir_profile_is_valid(profile)) {
        return UINT32_C(0);
    }

    arm_rfft_fast_instance_f32 *head_rfft = fft_fir_get_rfft(profile->head_fft_len);
    if (head_rfft == nullptr) {
        return UINT32_C(0);
    }
    fft_fir_process_head(profile, head_rfft, in_L, out_L, &state_L);
    fft_fir_process_head(profile, head_rfft, in_R, out_R, &state_R);

    if (profile->tail_parts > UINT32_C(0)) {
        arm_rfft_fast_instance_f32 *tail_rfft = fft_fir_get_rfft(profile->tail_fft_len);
        if (tail_rfft == nullptr) {
            return UINT32_C(0);
        }
        fft_fir_process_tail(profile, tail_rfft, in_L, out_L, &state_L);
        fft_fir_process_tail(profile, tail_rfft, in_R, out_R, &state_R);
    }

    return profile->input_len * profile->up_ratio;
}
