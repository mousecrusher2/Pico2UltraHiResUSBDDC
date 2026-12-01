/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef COMMON_H_
#define COMMON_H_

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "ess_specific.h"
#include "ringbuffer.h"

#define CORE1_FIR_MODE_HALF_BAND (UINT32_C(0))
#define CORE1_FIR_MODE_POLYPHASE (UINT32_C(1))
#define CORE1_FIR_MODE_FFT (UINT32_C(2))

// User Configurable ------------------------------------------------------------------

// Test mode
#define TEST_MODE (true)
#define TEST_PIN1 (UINT32_C(1))
#define TEST_PIN2 (UINT32_C(2))

// String Desc.
#define MFG_NAME ("ArqAlice")
#define DEVICE_NAME ("Pico2 UltraHiRes USB-DDC")
#define WEBSITE_ADDR ("y.tomi0131@gmail.com:")

// Faster I2S slew rate
#define I2S_SLEWRATE_FAST_ENABLE (true)

// Enhancement I2S signal output current
#define I2S_STRENGTH_REINFORCE_ENABLE (true)

// Power Mode Switch Pin
// The Hi-Power Mode, Core0 uses 384KHz FIR Filter
#define POWER_MODE_SWITCH_PIN (UINT32_C(0))
#define ALWAYS_HIGH_POWER (true)
#define ALWAYS_LOW_POWER (false)

// I2C
#define I2C_PORT (i2c1)
#define I2C_SDA (UINT32_C(6))
#define I2C_SCL (UINT32_C(7))

// I2S Pin : sideset0:BCLK, sideset1:LRCK (if No Changed)
#define I2S_SIDESET_CHANGE (false)
#define I2S_DATA_PIN (UINT32_C(26))
#define I2S_SIDESET_BASE (UINT32_C(27))

// Upsampler control
// Core0 ratio is for 48k family; 96k uses /2, 192k uses /4 (min 1).
#define CORE0_UP_RATIO_HP (UINT16_C(8))
#define CORE0_UP_RATIO_LP (UINT16_C(4))
// Core1 ratio is applied directly (1/2/4 are supported).
#define CORE1_UP_RATIO_HP (UINT16_C(1))
#define CORE1_UP_RATIO_LP (UINT16_C(1))
#define DEFAULT_GAIN_RATIO (0.88F) // Adjust this according to your filter to avoid clipping.

// ESS DAC Specific
#define USE_ESS_DAC (false)
#define KIND_ESS_DAC (ESS_DAC_NONE)
#define I2C_ESS_DAC_ADDR (ADDR0_NONE)
#define ENABLE_ES9038Q2M_DEPOP (false)
#define ENABLE_ESS_DAC_VOLUME (false)
#define ENABLE_ESS_DAC_THD_COMPEN (false)
#define ENABLE_ESS_THD_COMPEN_VOL_CORR (false)
#define ESS_THD_COMPEN_C2 (INT16_C(0)) // 16bit signed int
#define ESS_THD_COMPEN_C3 (INT16_C(0)) // 16bit signed int
#define ESS_DPLL_BANDWIDTH (UINT8_C(0xA0)) // 0~255, 0 is DPLL off
#define ESS_DPLL_LOCKSPEED (UINT8_C(8)) // 0~16
#define LR_SWAP (false)
#define TIME_ES9038Q2M_DEPOP_USEC (UINT32_C(40000))
#define DAC_ENABLE_PIN (UINT32_C(5))

// Other Function
#define USE_EXT_POWER_ENABLE (false)
#define EXT_POWER_ENABLE_PIN (UINT32_C(3))
#define BOOT_WAIT_TIME_US (UINT64_C(50000))

// User Configurable end ------------------------------------------------------------

// システムクロック
#define SYS_CLOCK_KHZ_44K (UINT32_C(336000))
#define SYS_CLOCK_KHZ_48K (UINT32_C(336000))
#define SYS_CLOCK_KHZ_LP_44K (UINT32_C(208000))
#define SYS_CLOCK_KHZ_LP_48K (UINT32_C(208000))
// 208M8/48k/64 = 67.968->68, 208M8/44k1/64 = 73.979->74

// Core Voltage
// #define V_CORE_HI VREG_VOLTAGE_1_50
#define V_CORE_HI VREG_VOLTAGE_1_25
#define V_CORE_LO VREG_VOLTAGE_1_05

// Low-power idle (WFI) configuration
// When there is no audio work pending, the cores wait-for-interrupt instead of
// busy-looping. The host connection (USB) is preserved because the USB clock/PLL
// stay running (WFI only halts the core until the next interrupt).
// Per-core enable flags (kept separate for bring-up / fault isolation):
//   CORE0: WFI when there is no audio to upsample; wakes on timer0 (250us) or USB IRQ.
//   CORE1: WFI when the output path is fully quiesced; wakes on a dedicated
//          alarm pool created ON Core1 (hardware alarm 2 -> TIMER_IRQ_2, so the
//          wake IRQ is enabled in Core1's own NVIC).
// Set CORE1 to false to fall back to busy-wait on Core1.
#define ENABLE_LOW_POWER_IDLE_CORE0 (true)
#define ENABLE_LOW_POWER_IDLE_CORE1 (true)
// Core1 WFI poll period (us) while PLAYBACK is active but this iteration has
// nothing to submit (TX ring full / input starved). Keeps DMA re-arm latency
// well below one 2ms chunk, so no underrun.
#define CORE1_WFI_PLAY_US (UINT64_C(250))
// Core1 WFI poll period (us) while output is fully quiesced (stopped/idle).
#define CORE1_WFI_IDLE_US (UINT64_C(1000))
// Core0 WFI poll periods (us), realized by dynamically changing timer0's
// period: 250us while playing, 1ms while idle. Core0 WFI wakes on timer0
// (proven) and on USB IRQ.
#define CORE0_WFI_PLAY_US (UINT32_C(250))
#define CORE0_WFI_IDLE_US (UINT32_C(1000))
// "Playing" window: an audio packet arrived within this time => playing.
#define CORE0_PLAY_DETECT_US (INT64_C(20000))
// Idle clock-down for HIGH_POWER mode: when no audio has arrived for
// IDLE_DOWN_DELAY_US (and no DMA/output is active), the chip runs at the
// LOW_POWER settings (208MHz / V_CORE_LO = 1.05V). The moment any processing
// is about to resume (new packet / non-empty buffers / DMA running), the
// original HIGH_POWER settings (336MHz / V_CORE_HI) are restored synchronously
// BEFORE upsampling runs. USB enumeration is unaffected (clk_usb is
// independent of sys clock/voltage).
#define ENABLE_IDLE_DOWN_CLOCK (true)
#define IDLE_DOWN_DELAY_US (INT64_C(100000))
// Housekeeping cadence in the main loop via absolute-time gate (500ms, same
// as the original fixed 250us * 2000 ticks).
#define CORE0_HOUSEKEEPING_US (UINT64_C(500000))
// (legacy) generic idle poll interval kept for reference
#define IDLE_WFI_POLL_US CORE1_WFI_IDLE_US

// 初期オーディオサンプル周波数
#define AUDIO_INITIAL_FREQ (UINT32_C(44100))

// アップサンプリング倍率(Core0)
// 設定によってはHPとLPの値が同じになる
// NOLINTBEGIN(bugprone-branch-clone)
#define CORE0_UP_RATIO_MAX \
    ((CORE0_UP_RATIO_HP) > (CORE0_UP_RATIO_LP) ? (CORE0_UP_RATIO_HP) : (CORE0_UP_RATIO_LP))
#define CORE1_UP_RATIO_MAX \
    ((CORE1_UP_RATIO_HP) > (CORE1_UP_RATIO_LP) ? (CORE1_UP_RATIO_HP) : (CORE1_UP_RATIO_LP))
// NOLINTEND(bugprone-branch-clone)

// FIR Filter Type: LINEAR or MINIMUM (Unavailable)
#define LINEAR

// Core1 FIR Filter Mode
#define CORE1_FIR_MODE (CORE1_FIR_MODE_POLYPHASE)

// DCDC Control
#define DCDC_MODE_PIN (UINT32_C(23))

// LED
#define ONBOARD_LED_PIN (UINT32_C(25))

// Core0 Timer0 period (us) __wfi()からの復帰用
#define TIMER0_US (INT32_C(250))

// Core1 DMA/processing chunk size (us). Larger values give more upsampling time.
#define CORE1_PROCESS_US (UINT32_C(2000))

// エンドポイントバッファサイズ((96+1)kHz*1ms=97以上あればよい)
#define SIZE_EP_BUFFER (UINT32_C(512))

// アップサンプリングバッファサイズ
#define SIZE_UPSAMPLE_CORE0 (UINT32_C(8192)) // Core0 Upsampling Buffer Size (samples per channel)

// DMA転送バッファサイズ 3以上あればよい
#define DEPTH_DMA_TX_BUFFER (UINT32_C(3))

// FB水位(50%が望ましい)
#define SIZE_BUFFER_FB_THRESHOLD ((int32_t)(SIZE_UPSAMPLE_CORE0 / UINT32_C(2)))

// Feedback(±1サンプルになる値を返す 基準は1000)
#define FB_ADJ_LIMIT (INT32_C(1000))

// アップサンプリング時のデータサイズ増減幅
#define OSR_ADJ_SIZE (INT32_C(1))

// ボリューム管理
#define VOLUME_RESOLUTION (INT16_C(256))
#define MIN_VOLUME (-INT16_C(64) * VOLUME_RESOLUTION)
#define MAX_VOLUME (INT16_C(0) * VOLUME_RESOLUTION)
#define DEFAULT_VOLUME (INT16_C(0) * VOLUME_RESOLUTION)

// ノンブロッキングI2C
#define SIZE_I2C_RINGBUFFER (UINT32_C(8))
#define SIZE_I2C_TRANSFER_MAX (UINT32_C(32))
#define SIZE_I2C_TRANSFER_UNIT (UINT32_C(2))
#define I2C_ESS_DAC_TRANSFER_INTERVAL_USEC (INT64_C(90))

typedef struct {
    // 周波数系列軸・倍率軸用(既存) ホストが要求した周波数で、USBの割り込みで書き換える
    _Atomic uint32_t freq;
    // 以下はUSBの割り込みだけが読み書きする(USBを開始するまではmainで初期化する)
    uint32_t bit_depth; // ビット深度軸用(追加)
    int16_t now_volume;
    int16_t acq_volume;
    float vol_float;
    int16_t vol_mul;
    uint32_t vol_shift;
    bool mute;
} AUDIO_STATE;

// main.c
extern RINGBUFFER buffer_ep; // USBの割り込みが書き込み、Core0のメインループが読み出す
extern RINGBUFFER buffer_upsr_data_0; // Core0のメインループが書き込み、Core1が読み出す

extern AUDIO_STATE audio_state;
// 信号処理で使うサンプル周波数 Core1を止めている間に、Core0のメインループだけが書き換える
extern uint32_t active_freq;
extern atomic_bool is_high_power_mode; // Core0のメインループだけが書き換える
extern _Atomic uint32_t now_playing; // USBの割り込みだけが書き換える

// general_func.c
void setup_I2C(void);
void volume_control(void);
void renew_clock(bool is_high_power);
void renew_clock_idle_down(bool enter);

static inline bool get_is_high_power_mode(void) {
    return atomic_load_explicit(&is_high_power_mode, memory_order_relaxed);
}

static inline int32_t saturation_i32(int32_t in, int32_t max, int32_t min) {
    if (in > max) {
        return max;
    }
    if (in < min) {
        return min;
    }
    return in;
}

static inline float saturation_f32(float in, float max, float min) {
    if (in > max) {
        return max;
    }
    if (in < min) {
        return min;
    }
    return in;
}

// float型をint32_t型に飽和変換する int32_tで表せない値をそのまま変換するのは未定義動作
static inline int32_t float_to_int32_saturating(float in) {
    // 2147483520.0Fは、int32_tで表せる最大のfloat
    return (int32_t)fmaxf(fminf(in, 2147483520.0F), -2147483648.0F);
}

// int32_t型をfloat型にまとめてキャスト
static inline void int32_to_float_array(const int32_t *input, float *output, uint32_t length) {
    for (uint32_t i = UINT32_C(0); i < length; i++) {
        output[i] = (float)input[i];
    }
}

// float型をint32_t型にまとめて飽和変換する
static inline void
float_to_int32_saturating_array(const float *input, int32_t *output, uint32_t length) {
    for (uint32_t i = UINT32_C(0); i < length; i++) {
        output[i] = float_to_int32_saturating(input[i]);
    }
}

// アップサンプリング倍率をビットシフト量に変換する関数
static inline uint16_t ratio_to_bitshift(uint16_t ratio) {
    switch (ratio) {
        case UINT16_C(2):
            return UINT16_C(1);
        case UINT16_C(4):
            return UINT16_C(2);
        case UINT16_C(8):
            return UINT16_C(3);
        default:
            return UINT16_C(0);
    }
}

// アップサンプリング倍率取得関数(Core0)
static inline uint16_t get_ratio_upsampling_core0(uint32_t freq) {
    uint16_t base = get_is_high_power_mode() ? CORE0_UP_RATIO_HP : CORE0_UP_RATIO_LP;
    uint16_t ratio;
    switch (freq) {
        case UINT32_C(192000):
        case UINT32_C(176400):
            ratio = base >> UINT16_C(2);
            break;
        case UINT32_C(96000):
        case UINT32_C(88200):
            ratio = base >> UINT16_C(1);
            break;
        case UINT32_C(48000):
        case UINT32_C(44100):
        default:
            ratio = base;
            break;
    }

    if (ratio == UINT16_C(0)) {
        return UINT16_C(1);
    }
    return ratio;
}

static inline uint16_t get_ratio_upsampling_core1(void) {
    // 設定によってはHPとLPの値が同じになる
    // NOLINTNEXTLINE(bugprone-branch-clone)
    uint16_t ratio = get_is_high_power_mode() ? CORE1_UP_RATIO_HP : CORE1_UP_RATIO_LP;
    if (ratio == UINT16_C(0)) {
        return UINT16_C(1);
    }
    return ratio;
}

#endif
