/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include <math.h>
#include <stdatomic.h>
#include <stdint.h>

#include <hardware/clocks.h>
#include <hardware/i2c.h>
#include <hardware/timer.h>
#include <hardware/vreg.h>
#include <pico/stdlib.h>

#include "common.h"
#include "ess_specific.h"
#include "nonblocking_i2c.h"

// CPUクロックを再設定する
// Core1のPIO分周率はCPUクロックから計算するので、Core1を止めている間に呼ぶ
void renew_clock(bool is_high_power) {
    switch (active_freq) {
        case UINT32_C(192'000):
        case UINT32_C(96'000):
        case UINT32_C(48'000):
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
        case UINT32_C(176'400):
        case UINT32_C(88'200):
        case UINT32_C(44'100):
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

// High Powerモードのアイドル時に、一時的にLow Powerのクロック・電圧設定へ切り替える
// is_high_power_modeは変更しないため、アップサンプリング倍率は維持される
// renew_clockと同様、Core1を止めている間に呼ぶ
void renew_clock_idle_down(bool enter) {
    if (enter) {
        switch (active_freq) {
            case UINT32_C(192'000):
            case UINT32_C(96'000):
            case UINT32_C(48'000):
                set_sys_clock_khz(SYS_CLOCK_KHZ_LP_48K, true);
                busy_wait_us(UINT64_C(100));
                vreg_set_voltage(V_CORE_LO);
                busy_wait_us(UINT64_C(50));
                break;
            case UINT32_C(176'400):
            case UINT32_C(88'200):
            case UINT32_C(44'100):
            default:
                set_sys_clock_khz(SYS_CLOCK_KHZ_LP_44K, true);
                busy_wait_us(UINT64_C(100));
                vreg_set_voltage(V_CORE_LO);
                busy_wait_us(UINT64_C(50));
                break;
        }
    } else {
        renew_clock(get_is_high_power_mode());
    }
}

void setup_I2C(void) {
    i2c_init(I2C_PORT, UINT32_C(104'000));
    gpio_set_function(I2C_SDA, GPIO_FUNC_I2C);
    gpio_set_function(I2C_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(I2C_SDA);
    gpio_pull_up(I2C_SCL);

    i2c_dma_initialize(I2C_PORT);
}

void volume_control(void) {
    float volume = 0.0F;
    if (!audio_state.mute) {
        if (ENABLE_ESS_DAC_VOLUME) {
            volume = 1.0F;
            ess_dac_volume();
        } else {
            volume = saturation_f32(
                powf(10.0F, (float)audio_state.acq_volume / (float)VOLUME_RESOLUTION / 20.0F),
                1.0F,
                0.0F
            );
        }
    }
    atomic_store_explicit(&audio_state.vol_float, volume, memory_order_relaxed);
}
