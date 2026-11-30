/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include <hardware/clocks.h>
#include <hardware/i2c.h>
#include <hardware/timer.h>
#include <hardware/vreg.h>
#include <pico/stdlib.h>

#include "common.h"
#include "ess_specific.h"
#include "nonblocking_i2c.h"
#include "transmit_to_dac.h"

static void renew_cpu_clock(bool is_high_power) {
    // CPUクロックを再設定
    switch (audio_state.freq) {
        // 設定によっては44.1kHz系と48kHz系のクロックが同じになる
        // NOLINTNEXTLINE(bugprone-branch-clone)
        case UINT32_C(192000):
        case UINT32_C(96000):
        case UINT32_C(48000):
            if (is_high_power) {
                vreg_set_voltage(V_CORE_HI);
                busy_wait_us(UINT64_C(100));
                set_sys_clock_khz(SYS_CLOCK_KHZ_48K, true);
                busy_wait_us(UINT64_C(50));
            } else {
                set_sys_clock_khz(SYS_CLOCK_KHZ_LP_48K, true);
                busy_wait_us(UINT64_C(100));
                vreg_set_voltage(V_CORE_LO);
                busy_wait_us(UINT64_C(50));
            }
            break;
        case UINT32_C(176400):
        case UINT32_C(88200):
        case UINT32_C(44100):
        default:
            if (is_high_power) {
                vreg_set_voltage(V_CORE_HI);
                busy_wait_us(UINT64_C(100));
                set_sys_clock_khz(SYS_CLOCK_KHZ_44K, true);
                busy_wait_us(UINT64_C(50));
            } else {
                set_sys_clock_khz(SYS_CLOCK_KHZ_LP_44K, true);
                busy_wait_us(UINT64_C(100));
                vreg_set_voltage(V_CORE_LO);
                busy_wait_us(UINT64_C(50));
            }
            break;
    }
}

void renew_clock(bool is_high_power) {
    // Core0の割り込みタイマを停止
    cancel_timer0();

    // CPUクロックを再設定
    renew_cpu_clock(is_high_power);

    // Core0の割り込みタイマを再開
    restart_timer0();

    // DMAをクリア
    dma_stop_and_clear();

    // PIO分周率を再設定
    reset_i2s_freq();

    // I2C周波数を再設定
    // i2c_set_baudrate(I2C_PORT, 104 * 100000);
}

// Idle clock-down (HIGH_POWER mode only):
//   enter=true  -> switch to LOW_POWER settings (208MHz / V_CORE_LO 1.05V)
//   enter=false -> restore the real HIGH_POWER settings for the current family
// The logical power-mode flag (is_high_power_mode) is intentionally NOT
// touched here, so upsampling ratios are unchanged; this function must only
// be called when no audio processing is about to run (idle) or synchronously
// before processing resumes. Same teardown sequence as renew_clock(): timer +
// DMA + PIO divider recompute (clk_sys dependent). USB keeps running at all
// times (clk_usb is independent of sys clock / vreg changes).
void renew_clock_idle_down(bool enter) {
    // Core0の割り込みタイマを停止
    cancel_timer0();

    if (enter) {
        // Downclock: LP settings regardless of the logical mode.
        switch (audio_state.freq) {
            // 設定によっては44.1kHz系と48kHz系のクロックが同じになる
            // NOLINTNEXTLINE(bugprone-branch-clone)
            case UINT32_C(192000):
            case UINT32_C(96000):
            case UINT32_C(48000):
                set_sys_clock_khz(SYS_CLOCK_KHZ_LP_48K, true);
                busy_wait_us(UINT64_C(100));
                vreg_set_voltage(V_CORE_LO);
                busy_wait_us(UINT64_C(50));
                break;
            case UINT32_C(176400):
            case UINT32_C(88200):
            case UINT32_C(44100):
            default:
                set_sys_clock_khz(SYS_CLOCK_KHZ_LP_44K, true);
                busy_wait_us(UINT64_C(100));
                vreg_set_voltage(V_CORE_LO);
                busy_wait_us(UINT64_C(50));
                break;
        }
    } else {
        // Restore: use the real power mode (HP path: vreg first, then clock).
        renew_cpu_clock(is_high_power_mode);
    }

    // Core0の割り込みタイマを再開
    restart_timer0();

    // DMAをクリア（状態のリコンサイルも兼ねる）
    dma_stop_and_clear();

    // PIO分周率を再設定（clk_sys 変更に必須）
    reset_i2s_freq();
}

// DACを設定するためのI2C
void setup_I2C(void) {
    // run at 100kHz.
    i2c_init(I2C_PORT, UINT32_C(104) * UINT32_C(1000));
    gpio_set_function(I2C_SDA, GPIO_FUNC_I2C);
    gpio_set_function(I2C_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(I2C_SDA);
    gpio_pull_up(I2C_SCL);

    i2c_dma_initialize(I2C_PORT);
}

void volume_control(void) {
    if (!audio_state.mute) {
        if (ENABLE_ESS_DAC_VOLUME) {
            audio_state.vol_float = 1.0F;
            ess_dac_volume();
        } else {
            audio_state.vol_float = saturation_f32(
                powf(10.0F, (float)audio_state.acq_volume / (float)VOLUME_RESOLUTION / 20.0F),
                1.0F,
                0.0F
            );
        }
    } else {
        audio_state.vol_float = 0.0F;
    }
}
