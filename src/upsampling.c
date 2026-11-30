/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "upsampling.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <hardware/sync.h>
#include <pico.h>

#include "common.h"
#include "fft_fir_coef.h"
#include "fft_fir_core0.h"
#include "fft_fir_core1.h"
#include "ringbuffer.h"
#include "upsampling_bq.h"

// 2x Half-band FIR (time domain)
static float hb_state_L_44[FFT_FIR_HALF_BAND_EVEN_TAPS_44];
static float hb_state_R_44[FFT_FIR_HALF_BAND_EVEN_TAPS_44];
static float hb_state_L_48[FFT_FIR_HALF_BAND_EVEN_TAPS_48];
static float hb_state_R_48[FFT_FIR_HALF_BAND_EVEN_TAPS_48];
static float hb_state_core1_L_44_hi[FFT_FIR_HALF_BAND_EVEN_TAPS_44_HI];
static float hb_state_core1_R_44_hi[FFT_FIR_HALF_BAND_EVEN_TAPS_44_HI];
static float hb_state_core1_L_48_hi[FFT_FIR_HALF_BAND_EVEN_TAPS_48_HI];
static float hb_state_core1_R_48_hi[FFT_FIR_HALF_BAND_EVEN_TAPS_48_HI];

typedef struct {
    uint32_t index;
    float hist[CORE1_POLY_PHASE_LEN_MAX];
} CORE1_POLY_STATE;

static CORE1_POLY_STATE core1_poly_state_L;
static CORE1_POLY_STATE core1_poly_state_R;
static const CORE1_POLY_PROFILE *core1_poly_profile_active;

static void __not_in_flash_func(halfband_interp2)(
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

// ARM FIR構造体

// ARM FIR 状態保存バッファ

// アップサンプリングフィルタの初期化処理
void init_upsampling_filter(void) {
    upsampling_bq_init();
    clear_bq_filter_delay();
    fft_fir_core0_init();
    fft_fir_core1_init();
}

static void clear_core1_halfband_state(void) {
    for (uint16_t i = UINT16_C(0); i < FFT_FIR_HALF_BAND_EVEN_TAPS_44_HI; i++) {
        hb_state_core1_L_44_hi[i] = 0.0F;
        hb_state_core1_R_44_hi[i] = 0.0F;
    }
    for (uint16_t i = UINT16_C(0); i < FFT_FIR_HALF_BAND_EVEN_TAPS_48_HI; i++) {
        hb_state_core1_L_48_hi[i] = 0.0F;
        hb_state_core1_R_48_hi[i] = 0.0F;
    }
}

static void clear_core1_polyphase_state(void) {
    memset(&core1_poly_state_L, 0, sizeof(core1_poly_state_L));
    memset(&core1_poly_state_R, 0, sizeof(core1_poly_state_R));
    core1_poly_profile_active = NULL;
}

// BiQuad-IIRフィルタの遅延バッファをクリアする
void clear_bq_filter_delay(void) {
    upsampling_bq_clear_state();
    for (uint16_t i = UINT16_C(0); i < FFT_FIR_HALF_BAND_EVEN_TAPS_44; i++) {
        hb_state_L_44[i] = 0.0F;
        hb_state_R_44[i] = 0.0F;
    }
    for (uint16_t i = UINT16_C(0); i < FFT_FIR_HALF_BAND_EVEN_TAPS_48; i++) {
        hb_state_L_48[i] = 0.0F;
        hb_state_R_48[i] = 0.0F;
    }
    clear_core1_halfband_state();
    clear_core1_polyphase_state();
    fft_fir_core0_reset();
    fft_fir_core1_reset();
}

#if CORE1_FIR_MODE == CORE1_FIR_MODE_POLYPHASE
static void __not_in_flash_func(polyphase_interp2)(
    const CORE1_POLY_PROFILE *profile,
    const float *input,
    float *output,
    uint32_t length,
    CORE1_POLY_STATE *state
) {
    uint32_t phase_len = profile->phase_len;
    const float *even = profile->even_taps;
    const float *odd = profile->odd_taps;
    uint32_t idx = state->index;

    for (uint32_t n = UINT32_C(0); n < length; n++) {
        idx++;
        if (idx >= phase_len) {
            idx = UINT32_C(0);
        }
        state->hist[idx] = input[n];

        float acc_even = 0.0F;
        float acc_odd = 0.0F;
        uint32_t h = idx;
        for (uint32_t k = UINT32_C(0); k < phase_len; k++) {
            float sample = state->hist[h];
            acc_even += even[k] * sample;
            acc_odd += odd[k] * sample;
            if (h == UINT32_C(0)) {
                h = phase_len - UINT32_C(1);
            } else {
                h--;
            }
        }

        output[(n * UINT32_C(2))] = acc_even;
        output[(n * UINT32_C(2)) + UINT32_C(1)] = acc_odd;
    }
    state->index = idx;
}
#endif

uint32_t upsampling_core1_get_block_len(void) {
    uint16_t ratio = get_ratio_upsampling_core1();
    if (ratio <= UINT16_C(1)) {
        return UINT32_C(0);
    }
    if (ratio == UINT16_C(4)) {
        return UINT32_C(0);
    }

    uint32_t freq_in = active_freq * get_ratio_upsampling_core0(active_freq);
    uint32_t freq_out = freq_in * ratio;
    if (freq_out == UINT32_C(1536000)) {
        return UINT32_C(0);
    }
#if CORE1_FIR_MODE == CORE1_FIR_MODE_POLYPHASE
    if (ratio == UINT16_C(2)) {
        return UINT32_C(0);
    }
#elif CORE1_FIR_MODE == CORE1_FIR_MODE_HALF_BAND
    if (ratio == UINT16_C(2) && freq_in >= UINT32_C(352800)) {
        return UINT32_C(0);
    }
#endif
    const FFT_FIR_PROFILE *profile =
        fft_fir_core1_select_profile(freq_in, ratio, get_is_high_power_mode());
    if (profile == NULL) {
        return UINT32_C(0);
    }

    return profile->input_len;
}

// アップサンプリングに使用するメモリを静的確保
static int32_t buffer_copy_from_ep_left_ch[FFT_FIR_MAX_INPUT];
static int32_t buffer_copy_from_ep_right_ch[FFT_FIR_MAX_INPUT];
static float fft_stage1_L[FFT_FIR_MAX_OUTPUT];
static float fft_stage1_R[FFT_FIR_MAX_OUTPUT];
static float fft_output_L[FFT_FIR_MAX_OUTPUT];
static float fft_output_R[FFT_FIR_MAX_OUTPUT];

void __not_in_flash_func(upsampling_process_core0)(void) {
    int32_t size_buf = get_size_using(&buffer_ep_Lch);
    uint16_t ratio = get_ratio_upsampling_core0(active_freq);
    uint32_t save;
    const FFT_FIR_PROFILE *profile;
    bool is_44k1_family =
        (active_freq == UINT32_C(44100) || active_freq == UINT32_C(88200)
            || active_freq == UINT32_C(176400));

    if (size_buf <= INT32_C(0)) {
        return;
    }

    if (ratio <= UINT16_C(1)) {
        uint32_t length = (uint32_t)saturation_i32(size_buf, FFT_FIR_MAX_INPUT, INT32_C(0));
        if (get_size_remain(&buffer_upsr_data_Lch_0) < (int32_t)length) {
            return;
        }

        save = save_and_disable_interrupts();
        ringbuf_read_array_no_spinlock(buffer_copy_from_ep_left_ch, length, &buffer_ep_Lch);
        ringbuf_read_array_no_spinlock(buffer_copy_from_ep_right_ch, length, &buffer_ep_Rch);
        restore_interrupts(save);

        save = save_and_disable_interrupts();
        ringbuf_write_array_spinlock(buffer_copy_from_ep_left_ch, length, &buffer_upsr_data_Lch_0);
        ringbuf_write_array_spinlock(buffer_copy_from_ep_right_ch, length, &buffer_upsr_data_Rch_0);
        restore_interrupts(save);
        return;
    }

    uint16_t stage1_ratio = UINT16_C(0);
    if (ratio == UINT16_C(8) && !get_is_high_power_mode()) {
        stage1_ratio = UINT16_C(4);
    }

    if (stage1_ratio > UINT16_C(0)) {
        const FFT_FIR_PROFILE *profile_stage1 =
            fft_fir_core0_select_profile(active_freq, stage1_ratio, get_is_high_power_mode());
        if (profile_stage1 == NULL) {
            goto single_stage;
        }

        uint32_t input_len = profile_stage1->input_len;
        uint32_t stage1_out_len = input_len * stage1_ratio;
        uint32_t output_len = stage1_out_len * UINT32_C(2);
        if (output_len != (input_len * ratio)) {
            goto single_stage;
        }

        if (size_buf < (int32_t)input_len) {
            return;
        }
        if (get_size_remain(&buffer_upsr_data_Lch_0) < (int32_t)output_len) {
            return;
        }

        save = save_and_disable_interrupts();
        ringbuf_read_array_no_spinlock(buffer_copy_from_ep_left_ch, input_len, &buffer_ep_Lch);
        ringbuf_read_array_no_spinlock(buffer_copy_from_ep_right_ch, input_len, &buffer_ep_Rch);
        restore_interrupts(save);

        uint32_t produced_stage1 = fft_fir_core0_process_block_stage(
            profile_stage1,
            (float *)buffer_copy_from_ep_left_ch,
            (float *)buffer_copy_from_ep_right_ch,
            fft_stage1_L,
            fft_stage1_R,
            UINT8_C(0)
        );
        if (produced_stage1 == UINT32_C(0) || produced_stage1 != stage1_out_len) {
            return;
        }

        const float *hb_even = is_44k1_family ? fft_fir_halfband_even_44 : fft_fir_halfband_even_48;
        float hb_center = is_44k1_family ? fft_fir_halfband_center_44 : fft_fir_halfband_center_48;
        // 係数によっては44.1kHz系と48kHz系の値が同じになる
        // NOLINTBEGIN(bugprone-branch-clone)
        uint32_t hb_len =
            is_44k1_family ? FFT_FIR_HALF_BAND_EVEN_TAPS_44 : FFT_FIR_HALF_BAND_EVEN_TAPS_48;
        uint32_t hb_center_index =
            is_44k1_family ? FFT_FIR_HALF_BAND_CENTER_INDEX_44 : FFT_FIR_HALF_BAND_CENTER_INDEX_48;
        // NOLINTEND(bugprone-branch-clone)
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

        save = save_and_disable_interrupts();
        ringbuf_write_array_spinlock((int32_t *)fft_output_L, output_len, &buffer_upsr_data_Lch_0);
        ringbuf_write_array_spinlock((int32_t *)fft_output_R, output_len, &buffer_upsr_data_Rch_0);
        restore_interrupts(save);
        return;
    }

single_stage:
    profile = fft_fir_core0_select_profile(active_freq, ratio, get_is_high_power_mode());
    if (profile == NULL) {
        return;
    }

    uint32_t input_len = profile->input_len;
    uint32_t output_len = input_len * profile->up_ratio;

    if (size_buf < (int32_t)input_len) {
        return;
    }
    if (get_size_remain(&buffer_upsr_data_Lch_0) < (int32_t)output_len) {
        return;
    }

    save = save_and_disable_interrupts();
    ringbuf_read_array_no_spinlock(buffer_copy_from_ep_left_ch, input_len, &buffer_ep_Lch);
    ringbuf_read_array_no_spinlock(buffer_copy_from_ep_right_ch, input_len, &buffer_ep_Rch);
    restore_interrupts(save);

    uint32_t produced = fft_fir_core0_process_block(
        profile,
        (float *)buffer_copy_from_ep_left_ch,
        (float *)buffer_copy_from_ep_right_ch,
        fft_output_L,
        fft_output_R
    );
    if (produced == UINT32_C(0)) {
        return;
    }

    save = save_and_disable_interrupts();
    ringbuf_write_array_spinlock((int32_t *)fft_output_L, produced, &buffer_upsr_data_Lch_0);
    ringbuf_write_array_spinlock((int32_t *)fft_output_R, produced, &buffer_upsr_data_Rch_0);
    restore_interrupts(save);
}

uint32_t __not_in_flash_func(upsampling_process_core1)(
    float *in_L,
    float *in_R,
    float *out_L,
    float *out_R,
    uint32_t length
) {
    uint16_t ratio = get_ratio_upsampling_core1();
    if (ratio <= UINT16_C(1)) {
        memcpy(out_L, in_L, sizeof(float) * length);
        memcpy(out_R, in_R, sizeof(float) * length);
        return length;
    }
    if (ratio == UINT16_C(4)) {
        goto fallback_iir;
    }

    uint32_t freq_in = active_freq * get_ratio_upsampling_core0(active_freq);
#if CORE1_FIR_MODE == CORE1_FIR_MODE_POLYPHASE
    if (ratio == UINT16_C(2)) {
        const CORE1_POLY_PROFILE *profile = NULL;
        switch (freq_in) {
            case UINT32_C(88200):
                profile = get_is_high_power_mode() ? &core1_poly_in88200_to_176400_u2_hp
                                                   : &core1_poly_in88200_to_176400_u2_lp;
                break;
            case UINT32_C(96000):
                profile = get_is_high_power_mode() ? &core1_poly_in96000_to_192000_u2_hp
                                                   : &core1_poly_in96000_to_192000_u2_lp;
                break;
            case UINT32_C(176400):
                profile = get_is_high_power_mode() ? &core1_poly_in176400_to_352800_u2_hp
                                                   : &core1_poly_in176400_to_352800_u2_lp;
                break;
            case UINT32_C(192000):
                profile = get_is_high_power_mode() ? &core1_poly_in192000_to_384000_u2_hp
                                                   : &core1_poly_in192000_to_384000_u2_lp;
                break;
            case UINT32_C(352800):
                profile = get_is_high_power_mode() ? &core1_poly_in352800_to_705600_u2_hp
                                                   : &core1_poly_in352800_to_705600_u2_lp;
                break;
            case UINT32_C(384000):
                profile = get_is_high_power_mode() ? &core1_poly_in384000_to_768000_u2_hp
                                                   : &core1_poly_in384000_to_768000_u2_lp;
                break;
            default:
                break;
        }
        if (profile != NULL) {
            if (core1_poly_profile_active != profile) {
                clear_core1_polyphase_state();
                core1_poly_profile_active = profile;
            }
            polyphase_interp2(profile, in_L, out_L, length, &core1_poly_state_L);
            polyphase_interp2(profile, in_R, out_R, length, &core1_poly_state_R);
            return length * UINT32_C(2);
        }
    }
#elif CORE1_FIR_MODE == CORE1_FIR_MODE_HALF_BAND
    bool is_44k1_family =
        (active_freq == UINT32_C(44100) || active_freq == UINT32_C(88200)
            || active_freq == UINT32_C(176400));
    if (ratio == UINT16_C(2) && freq_in >= UINT32_C(352800)) {
        const float *hb_even =
            is_44k1_family ? fft_fir_halfband_even_44_hi : fft_fir_halfband_even_48_hi;
        float hb_center =
            is_44k1_family ? fft_fir_halfband_center_44_hi : fft_fir_halfband_center_48_hi;
        // 係数によっては44.1kHz系と48kHz系の値が同じになる
        // NOLINTBEGIN(bugprone-branch-clone)
        uint32_t hb_len =
            is_44k1_family ? FFT_FIR_HALF_BAND_EVEN_TAPS_44_HI : FFT_FIR_HALF_BAND_EVEN_TAPS_48_HI;
        uint32_t hb_center_index = is_44k1_family ? FFT_FIR_HALF_BAND_CENTER_INDEX_44_HI
                                                  : FFT_FIR_HALF_BAND_CENTER_INDEX_48_HI;
        // NOLINTEND(bugprone-branch-clone)
        float *hb_state_L = is_44k1_family ? hb_state_core1_L_44_hi : hb_state_core1_L_48_hi;
        float *hb_state_R = is_44k1_family ? hb_state_core1_R_44_hi : hb_state_core1_R_48_hi;
        halfband_interp2(
            in_L,
            out_L,
            length,
            hb_even,
            hb_len,
            hb_center,
            hb_center_index,
            hb_state_L
        );
        halfband_interp2(
            in_R,
            out_R,
            length,
            hb_even,
            hb_len,
            hb_center,
            hb_center_index,
            hb_state_R
        );
        return length * UINT32_C(2);
    }
#endif
    const FFT_FIR_PROFILE *profile =
        fft_fir_core1_select_profile(freq_in, ratio, get_is_high_power_mode());
    if (profile == NULL) {
        goto fallback_iir;
    }

    uint32_t block_len = profile->input_len;
    if (block_len == UINT32_C(0) || length < block_len) {
        return UINT32_C(0);
    }

    uint32_t blocks = length / block_len;
    uint32_t out_count = UINT32_C(0);
    for (uint32_t b = UINT32_C(0); b < blocks; b++) {
        uint32_t offset = b * block_len;
        uint32_t produced = fft_fir_core1_process_block(
            profile,
            in_L + offset,
            in_R + offset,
            out_L + out_count,
            out_R + out_count
        );
        if (produced == UINT32_C(0)) {
            return UINT32_C(0);
        }
        out_count += produced;
    }
    return out_count;

fallback_iir:
    if (ratio == UINT16_C(4)) {
        return upsampling_bq_4x(in_L, in_R, out_L, out_R, length);
    }
    if (ratio == UINT16_C(2)) {
        return upsampling_bq_2x(in_L, in_R, out_L, out_R, length);
    }
    return length;
}
