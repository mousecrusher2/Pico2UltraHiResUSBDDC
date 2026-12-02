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
#include <stdint.h>

#include "ess_specific.h"
#include "ringbuffer.h"

typedef enum : uint8_t {
    CORE1_FIR_MODE_HALF_BAND = 0,
    CORE1_FIR_MODE_POLYPHASE = 1,
    CORE1_FIR_MODE_FFT = 2,
} CORE1_FIR_MODE_TYPE;

// User Configurable ------------------------------------------------------------------

static constexpr bool TEST_MODE = true;
static constexpr uint32_t TEST_PIN1 = UINT32_C(1);
static constexpr uint32_t TEST_PIN2 = UINT32_C(2);

static constexpr char MFG_NAME[] = "ArqAlice";
static constexpr char DEVICE_NAME[] = "Pico2 UltraHiRes USB-DDC";
static constexpr char WEBSITE_ADDR[] = "y.tomi0131@gmail.com:";

static constexpr bool I2S_SLEWRATE_FAST_ENABLE = true;

static constexpr bool I2S_STRENGTH_REINFORCE_ENABLE = true;

// High PowerモードではCore0が最大384kHzのFIRフィルタを使う
static constexpr uint32_t POWER_MODE_SWITCH_PIN = UINT32_C(0);
static constexpr bool ALWAYS_HIGH_POWER = true;
static constexpr bool ALWAYS_LOW_POWER = false;

#define I2C_PORT (i2c1)
static constexpr uint32_t I2C_SDA = UINT32_C(6);
static constexpr uint32_t I2C_SCL = UINT32_C(7);

// I2S_SIDESET_CHANGEがfalseのとき、sideset0がBCLK、sideset1がLRCK
static constexpr bool I2S_SIDESET_CHANGE = false;
static constexpr uint32_t I2S_DATA_PIN = UINT32_C(26);
static constexpr uint32_t I2S_SIDESET_BASE = UINT32_C(27);

// Core0の倍率は44.1/48kHz系の値(96kHz系は1/2、192kHz系は1/4、下限1)
static constexpr uint16_t CORE0_UP_RATIO_HP = UINT16_C(8);
static constexpr uint16_t CORE0_UP_RATIO_LP = UINT16_C(4);
// Core1の倍率はそのまま適用される(1/2/4に対応)
static constexpr uint16_t CORE1_UP_RATIO_HP = UINT16_C(1);
static constexpr uint16_t CORE1_UP_RATIO_LP = UINT16_C(1);
// クリップを防ぐためのゲイン(フィルタに合わせて調整する)
static constexpr float DEFAULT_GAIN_RATIO = 0.88F;

static constexpr bool USE_ESS_DAC = false;
static constexpr ESS_DAC_KIND KIND_ESS_DAC = ESS_DAC_NONE;
static constexpr uint32_t I2C_ESS_DAC_ADDR = ADDR0_NONE;
static constexpr bool ENABLE_ES9038Q2M_DEPOP = false;
static constexpr bool ENABLE_ESS_DAC_VOLUME = false;
static constexpr bool ENABLE_ESS_DAC_THD_COMPEN = false;
static constexpr bool ENABLE_ESS_THD_COMPEN_VOL_CORR = false;
static constexpr int16_t ESS_THD_COMPEN_C2 = INT16_C(0);
static constexpr int16_t ESS_THD_COMPEN_C3 = INT16_C(0);
static constexpr uint8_t ESS_DPLL_BANDWIDTH = UINT8_C(0xA0); // 0~255 (0でDPLL無効)
static constexpr uint8_t ESS_DPLL_LOCKSPEED = UINT8_C(8); // 0~16
static constexpr bool LR_SWAP = false;
static constexpr uint32_t TIME_ES9038Q2M_DEPOP_USEC = UINT32_C(40'000);
static constexpr uint32_t DAC_ENABLE_PIN = UINT32_C(5);

static constexpr bool USE_EXT_POWER_ENABLE = false;
static constexpr uint32_t EXT_POWER_ENABLE_PIN = UINT32_C(3);
static constexpr uint64_t BOOT_WAIT_TIME_US = UINT64_C(50'000);

// User Configurable end ------------------------------------------------------------

static constexpr uint32_t SYS_CLOCK_KHZ_44K = UINT32_C(336'000);
static constexpr uint32_t SYS_CLOCK_KHZ_48K = UINT32_C(336'000);
static constexpr uint32_t SYS_CLOCK_KHZ_LP_44K = UINT32_C(208'000);
static constexpr uint32_t SYS_CLOCK_KHZ_LP_48K = UINT32_C(208'000);

#define V_CORE_HI VREG_VOLTAGE_1_25
#define V_CORE_LO VREG_VOLTAGE_1_05

// アイドル時の待機を有効にする(Core0はWFI、Core1はWFE)
// USBクロックは止まらないため、ホストとの接続は維持される
static constexpr bool ENABLE_LOW_POWER_IDLE_CORE0 = true;
static constexpr bool ENABLE_LOW_POWER_IDLE_CORE1 = true;

// Core0のWFI復帰用タイマーの周期(us) 再生中とアイドル中で切り替える
static constexpr uint32_t CORE0_WFI_PLAY_US = UINT32_C(250);
static constexpr uint32_t CORE0_WFI_IDLE_US = UINT32_C(1000);
// この時間(us)以内に音声パケットが届いていれば再生中とみなす
static constexpr int64_t CORE0_PLAY_DETECT_US = INT64_C(20'000);

// High Powerモードで無音がIDLE_DOWN_DELAY_US(us)続いたとき、一時的にLow Power設定へ下げる
// 処理を再開する直前に元のクロックと電圧へ戻す
static constexpr bool ENABLE_IDLE_DOWN_CLOCK = true;
static constexpr int64_t IDLE_DOWN_DELAY_US = INT64_C(100'000);

// Core0メインループの定期処理の間隔(us)
static constexpr uint64_t CORE0_HOUSEKEEPING_US = UINT64_C(500'000);

static constexpr uint32_t AUDIO_INITIAL_FREQ = UINT32_C(44'100);

static constexpr uint16_t CORE0_UP_RATIO_MAX =
    CORE0_UP_RATIO_HP > CORE0_UP_RATIO_LP ? CORE0_UP_RATIO_HP : CORE0_UP_RATIO_LP;
static constexpr uint16_t CORE1_UP_RATIO_MAX =
    CORE1_UP_RATIO_HP > CORE1_UP_RATIO_LP ? CORE1_UP_RATIO_HP : CORE1_UP_RATIO_LP;

static constexpr CORE1_FIR_MODE_TYPE CORE1_FIR_MODE = CORE1_FIR_MODE_POLYPHASE;

static constexpr uint32_t DCDC_MODE_PIN = UINT32_C(23);
static constexpr uint32_t ONBOARD_LED_PIN = UINT32_C(25);

// Core0の__wfi()復帰用タイマーの初期周期(us)
static constexpr int32_t TIMER0_US = INT32_C(250);

// Core1のDMA1ブロックあたりの処理時間(us)
// すべてのブロックの入力がSIZE_BUFFER_FB_THRESHOLDに収まる必要がある(transmit_to_dac.cで確認する)
static constexpr uint32_t CORE1_PROCESS_US = UINT32_C(2000);

// (96+1)kHz*1ms=97以上、かつ2のべき乗
static constexpr uint32_t SIZE_EP_BUFFER = UINT32_C(512);

// Core0のアップサンプリング出力バッファ長(1chあたりのサンプル数、2のべき乗)
static constexpr uint32_t SIZE_UPSAMPLE_CORE0 = UINT32_C(8192);

// DMA転送バッファサイズ(ブロック数) 3以上の2のべき乗
// すべてのブロックの入力がSIZE_BUFFER_FB_THRESHOLDに収まる必要がある(transmit_to_dac.cで確認する)
static constexpr uint32_t DEPTH_DMA_TX_BUFFER = UINT32_C(4);

// フィードバックの目標水位(50%が望ましい)
static constexpr int32_t SIZE_BUFFER_FB_THRESHOLD = (int32_t)(SIZE_UPSAMPLE_CORE0 / UINT32_C(2));

// フィードバックの補正上限(Hz、1000で±1サンプル/ms)
static constexpr int32_t FB_ADJ_LIMIT = INT32_C(1000);

// アップサンプリング時のデータサイズ増減幅
static constexpr int32_t OSR_ADJ_SIZE = INT32_C(1);

static constexpr int16_t VOLUME_RESOLUTION = INT16_C(256);
static constexpr int16_t MIN_VOLUME = -INT16_C(64) * VOLUME_RESOLUTION;
static constexpr int16_t MAX_VOLUME = INT16_C(0) * VOLUME_RESOLUTION;
static constexpr int16_t DEFAULT_VOLUME = INT16_C(0) * VOLUME_RESOLUTION;

static constexpr uint32_t SIZE_I2C_RINGBUFFER = UINT32_C(8);
static constexpr uint32_t SIZE_I2C_TRANSFER_MAX = UINT32_C(32);
static constexpr uint32_t SIZE_I2C_TRANSFER_UNIT = UINT32_C(2);
static constexpr int64_t I2C_ESS_DAC_TRANSFER_INTERVAL_USEC = INT64_C(90);

typedef struct {
    // 以下はCore0のメインループだけが書き換え、USBの割り込みも読み出す
    _Atomic uint32_t freq; // ホストが要求した周波数
    _Atomic uint32_t bit_depth;
    _Atomic float vol_float;
    // 以下はCore0のメインループだけが読み書きする
    int16_t now_volume;
    int16_t acq_volume;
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

[[nodiscard]] static inline bool get_is_high_power_mode(void) {
    return atomic_load_explicit(&is_high_power_mode, memory_order_relaxed);
}

[[nodiscard]] static inline int32_t saturation_i32(int32_t in, int32_t max, int32_t min) {
    if (in > max) {
        return max;
    }
    if (in < min) {
        return min;
    }
    return in;
}

// NaNはmaxにする
[[nodiscard]] static inline float saturation_f32(float in, float max, float min) {
    return fmaxf(fminf(in, max), min);
}

// float型をint32_t型に飽和変換する int32_tで表せない値をそのまま変換するのは未定義動作
[[nodiscard]] static inline int32_t float_to_int32_saturating(float in) {
    // 2'147'483'520.0Fは、int32_tで表せる最大のfloat
    return (int32_t)saturation_f32(in, 2'147'483'520.0F, -2'147'483'648.0F);
}

static inline void int32_to_float_array(const int32_t *input, float *output, uint32_t length) {
    for (uint32_t i = UINT32_C(0); i < length; i++) {
        output[i] = (float)input[i];
    }
}

static inline void
float_to_int32_saturating_array(const float *input, int32_t *output, uint32_t length) {
    for (uint32_t i = UINT32_C(0); i < length; i++) {
        output[i] = float_to_int32_saturating(input[i]);
    }
}

[[nodiscard]] static inline uint16_t ratio_to_bitshift(uint16_t ratio) {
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

[[nodiscard]] static inline uint16_t get_ratio_upsampling_core0(uint32_t freq) {
    uint16_t base = get_is_high_power_mode() ? CORE0_UP_RATIO_HP : CORE0_UP_RATIO_LP;
    uint16_t ratio;
    switch (freq) {
        case UINT32_C(192'000):
        case UINT32_C(176'400):
            ratio = base >> UINT16_C(2);
            break;
        case UINT32_C(96'000):
        case UINT32_C(88'200):
            ratio = base >> UINT16_C(1);
            break;
        case UINT32_C(48'000):
        case UINT32_C(44'100):
        default:
            ratio = base;
            break;
    }

    if (ratio == UINT16_C(0)) {
        return UINT16_C(1);
    }
    return ratio;
}

[[nodiscard]] static inline uint16_t get_ratio_upsampling_core1(void) {
    uint16_t ratio = get_is_high_power_mode() ? CORE1_UP_RATIO_HP : CORE1_UP_RATIO_LP;
    if (ratio == UINT16_C(0)) {
        return UINT16_C(1);
    }
    return ratio;
}

#endif /* COMMON_H_ */
