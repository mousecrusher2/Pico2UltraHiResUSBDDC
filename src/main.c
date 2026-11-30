/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include <hardware/clocks.h>
#include <hardware/sync.h>
#include <hardware/timer.h>
#include <hardware/vreg.h>
#include <pico/multicore.h>
#include <pico/stdlib.h>

#include "common.h"
#include "core1.h"
#include "ess_specific.h"
#include "nonblocking_i2c.h"
#include "ringbuffer.h"
#include "transmit_to_dac.h"
#include "upsampling.h"
#include "usb_device_control.h"

// パワー管理
atomic_bool is_high_power_mode = true;
static bool idle_clock_down = false; // HIGH_POWER but LP settings applied (idle)

// タイマー割り込み
static struct repeating_timer timer0; // __wfi()から定期的に復帰する

// Dynamic timer0 period + activity tracking for low-power idle
// The period varies dynamically (CORE0_WFI_PLAY_US while playing /
// CORE0_WFI_IDLE_US while idle). Housekeeping cadence is enforced by an
// absolute-time gate (CORE0_HOUSEKEEPING_US), so it is always 500ms.
static uint32_t core0_timer_period_us = TIMER0_US;
static uint64_t last_audio_time_us = UINT64_C(0);
static uint64_t next_housekeeping_us = UINT64_C(0);

// ring buffer
#define IS_POWER_OF_2(x) ((x) > UINT32_C(0) && ((x) & ((x) - UINT32_C(1))) == UINT32_C(0))
static_assert(IS_POWER_OF_2(SIZE_EP_BUFFER), "SIZE_EP_BUFFER must be a power of 2");
static_assert(IS_POWER_OF_2(SIZE_UPSAMPLE_CORE0), "SIZE_UPSAMPLE_CORE0 must be a power of 2");

// USB EP受け取り用
static float buffer_ep_data_L[SIZE_EP_BUFFER];
static float buffer_ep_data_R[SIZE_EP_BUFFER];
RINGBUFFER buffer_ep = {
    .buffer_L = buffer_ep_data_L,
    .buffer_R = buffer_ep_data_R,
    .size_buffer = SIZE_EP_BUFFER,
};

// Core1転送用
static float buffer_upsr_data_L[SIZE_UPSAMPLE_CORE0];
static float buffer_upsr_data_R[SIZE_UPSAMPLE_CORE0];
RINGBUFFER buffer_upsr_data_0 = {
    .buffer_L = buffer_upsr_data_L,
    .buffer_R = buffer_upsr_data_R,
    .size_buffer = SIZE_UPSAMPLE_CORE0,
};

// I2C ring buffer
I2C_RINGBUFFER i2c_ringbuffer0;

// Audio State
AUDIO_STATE audio_state;
uint32_t active_freq = AUDIO_INITIAL_FREQ;
_Atomic uint32_t now_playing = UINT32_C(0);
static uint32_t now_playing_old = UINT32_C(0);
static bool is_cleared_buffer = false;

// I2C送信インターバル
static absolute_time_t time_start_i2c_transfer = UINT64_C(0);

// 処理はメインループで行うので、割り込みを起こすだけでよい
static bool core0_timer_callback(__unused struct repeating_timer *t) {
    return true;
}

// Change timer0's period at runtime. Re-arms the timer only on actual changes,
// so calling this every loop iteration is cheap.
// NOTE: cancel/restart must be atomic here: the timer ISR reads timer0 until
// the cancellation is processed.
static void core0_timer_set_period(uint32_t period_us) {
    if (period_us == UINT32_C(0) || period_us == core0_timer_period_us) {
        return;
    }
    uint32_t save = save_and_disable_interrupts();
    core0_timer_period_us = period_us;
    cancel_repeating_timer(&timer0);
    add_repeating_timer_us(-(int64_t)core0_timer_period_us, core0_timer_callback, NULL, &timer0);
    restore_interrupts(save);
}

// Core1を止めて、溜まっているデータとフィルタの状態をクリアする
// 戻った時点でCore1は止まっているので、周波数やクロックを変更してからcore1_resumeを呼ぶ
static void pause_core1_and_clear_audio(void) {
    // Core1が止まるのを待つ間に届いたデータを捨てないように、先にクリアする
    clear_ringbuffer(&buffer_ep);

    // 読み出し側のCore1が止まっているので、Core0からクリアできる
    core1_pause();
    clear_ringbuffer(&buffer_upsr_data_0);
    clear_bq_filter_delay();
}

// 周波数とパワーモードを変更する
static void change_audio_config(uint32_t freq, bool is_high_power) {
    if (USE_ESS_DAC && KIND_ESS_DAC == ES9038Q2M) {
        ess_dac_mute();
    }
    pause_core1_and_clear_audio();
    active_freq = freq;
    atomic_store_explicit(&is_high_power_mode, is_high_power, memory_order_relaxed);
    renew_clock(is_high_power);
    idle_clock_down = false;
    core1_resume();
}

// 割り込みで受け付けた要求と、定期的な処理を行う
static void core0_housekeeping(void) {
    // ホストから要求された周波数に切り替える
    uint32_t requested_freq = atomic_load_explicit(&audio_state.freq, memory_order_relaxed);
    if (requested_freq != active_freq) {
        change_audio_config(requested_freq, get_is_high_power_mode());
        last_audio_time_us = time_us_64(); // すぐに再生が始まるので、クロックを下げない
    }

    // ES9038Q2Mの周波数切り替え時のノイズ対策
    if (USE_ESS_DAC && KIND_ESS_DAC == ES9038Q2M && get_ess_dac_mute()) {
        if (atomic_load_explicit(&enable_output, memory_order_acquire)) {
            uint32_t elapsed_us =
                time_us_32() - atomic_load_explicit(&time_start_output_us, memory_order_relaxed);
            if (elapsed_us > TIME_ES9038Q2M_DEPOP_USEC) {
                ess_dac_unmute();
            }
        }
    }

    // Absolute-time gate: housekeeping runs every CORE0_HOUSEKEEPING_US
    // (500ms) regardless of the current dynamic timer period.
    uint64_t now_us = time_us_64();
    if ((int64_t)(now_us - next_housekeeping_us) < INT64_C(0)) {
        return;
    }
    next_housekeeping_us = now_us + CORE0_HOUSEKEEPING_US;

    // パワーモード切り替え
    bool is_high_power =
        (gpio_get(POWER_MODE_SWITCH_PIN) || ALWAYS_HIGH_POWER) && (!ALWAYS_LOW_POWER);
    if (is_high_power != get_is_high_power_mode()) {
        change_audio_config(active_freq, is_high_power);
    }

    gpio_put(ONBOARD_LED_PIN, is_high_power);

    // 再生停止時にアップサンプリングフラグとバッファをクリアする
    uint32_t now_playing_new = atomic_load_explicit(&now_playing, memory_order_relaxed);
    if ((now_playing_new == now_playing_old) && (!is_cleared_buffer)) {
        pause_core1_and_clear_audio();
        core1_resume();
        is_cleared_buffer = true;
    } else if (now_playing_new != now_playing_old) {
        is_cleared_buffer = false;
    }

    now_playing_old = now_playing_new;
}

int main(void) {
    // 外部電源有効化ピン
    if (USE_EXT_POWER_ENABLE) {
        gpio_init(EXT_POWER_ENABLE_PIN);
        gpio_set_dir(EXT_POWER_ENABLE_PIN, GPIO_OUT);
        gpio_put(EXT_POWER_ENABLE_PIN, false);
        sleep_us(BOOT_WAIT_TIME_US);
        gpio_put(EXT_POWER_ENABLE_PIN, true);
    } else {
        sleep_us(BOOT_WAIT_TIME_US);
    }

    // 動作電圧とクロックを引き上げる
    vreg_set_voltage(V_CORE_HI);
    sleep_ms(UINT32_C(2));
    set_sys_clock_khz(SYS_CLOCK_KHZ_44K, true);
    sleep_us(UINT64_C(1));

    stdout_uart_init();

    // テストモード用ピンを有効化
    if (TEST_MODE) {
        gpio_init(TEST_PIN1);
        gpio_init(TEST_PIN2);
        gpio_set_dir(TEST_PIN1, GPIO_OUT);
        gpio_set_dir(TEST_PIN2, GPIO_OUT);
    }

    // オーディオステータス初期化
    atomic_store_explicit(&audio_state.freq, AUDIO_INITIAL_FREQ, memory_order_relaxed);
    audio_state.bit_depth = UINT32_C(16);
    audio_state.mute = false;

    // パワーモード切り替え用
    gpio_init(POWER_MODE_SWITCH_PIN);
    gpio_set_dir(POWER_MODE_SWITCH_PIN, GPIO_IN);
    gpio_pull_down(POWER_MODE_SWITCH_PIN);

    // オンボードLED点灯用
    gpio_init(ONBOARD_LED_PIN);
    gpio_set_dir(ONBOARD_LED_PIN, GPIO_OUT);
    gpio_put(ONBOARD_LED_PIN, true);

    // DACチップ制御用I2Cの初期化
    setup_I2C();

    // ESS DACを初期化
    if (USE_ESS_DAC) {
        ess_dac_initialize();
        sleep_ms(UINT32_C(10));
    }

    // アップサンプリングフィルタを初期化する
    init_upsampling_filter();

    // Core0の__wfi()復帰用Timer割り込みをアタッチする
    add_repeating_timer_us(-TIMER0_US, core0_timer_callback, NULL, &timer0);

    // Core1を起動する Core1ではI2S出力処理をしている
    // ここまでの初期化がCore1から見えることを保証する
    __dmb();
    multicore_launch_core1(core1_main);

    // Activate DAC
    if (USE_ESS_DAC) {
        ess_dac_activate();
        sleep_ms(UINT32_C(10));
    }

    // ESS DAC SETUP
    if (USE_ESS_DAC) {
        ess_dac_i2c_setup();
        initialize_i2c_ringbuffer(SIZE_I2C_RINGBUFFER, &i2c_ringbuffer0);
    }

    usb_sound_card_init();
    sleep_ms(UINT32_C(100));

    // watchdog_enable(50, 1);

    while (true) {
        // watchdog_update();

        core0_housekeeping();

        // Idle clock-down state machine (HIGH_POWER mode only).
        // MUST run before upsampling: any pending work restores the original
        // HIGH_POWER clock/voltage synchronously (~150-300us, far below the
        // 5ms+ ep buffer headroom). Downclock only happens when fully idle:
        // no packets for IDLE_DOWN_DELAY_US, no buffered data, output quiesced,
        // no ESS I2C traffic.
#if ENABLE_IDLE_DOWN_CLOCK
        if (idle_clock_down || get_is_high_power_mode()) {
            bool work_pending = (get_size_using(&buffer_ep) > INT32_C(0))
                                || (get_size_using(&buffer_upsr_data_0) > INT32_C(0))
                                || atomic_load_explicit(&enable_output, memory_order_relaxed);
            bool audio_recent = ((int64_t)(time_us_64() - last_audio_time_us) < IDLE_DOWN_DELAY_US);
            bool want_down = get_is_high_power_mode() && !work_pending && !audio_recent;
#if USE_ESS_DAC
            if (i2c_dma_is_busy() || (i2c_ringbuf_get_size_using(&i2c_ringbuffer0) > INT64_C(0))) {
                want_down = false;
            }
#endif
            if (want_down != idle_clock_down) {
                idle_clock_down = want_down;
                core1_pause();
                renew_clock_idle_down(want_down);
                core1_resume();
            }
        }
#endif

        if (TEST_MODE) {
            gpio_put(TEST_PIN1, true);
        }
        upsampling_process_core0();
        if (TEST_MODE) {
            gpio_put(TEST_PIN1, false);
        }

        // ESS DAC用I2C送信処理
        if (USE_ESS_DAC) {
            int64_t elapsed_us =
                absolute_time_diff_us(time_start_i2c_transfer, get_absolute_time());
            static int32_t size_transfer = INT32_C(0);

            if ((!i2c_dma_is_busy())
                && (elapsed_us
                    >= I2C_ESS_DAC_TRANSFER_INTERVAL_USEC * (size_transfer + INT32_C(1)))) {
                int64_t size_using = i2c_ringbuf_get_size_using(&i2c_ringbuffer0);
                if (size_using > INT64_C(0)) {
                    I2C_RB_DATA buffer;
                    i2c_ringbuf_read(&buffer, &i2c_ringbuffer0);
                    i2c_write_dma(
                        buffer.i2c,
                        buffer.addr_7bit,
                        buffer.data,
                        buffer.len,
                        buffer.nostop
                    );
                    size_transfer = buffer.len;
                    time_start_i2c_transfer = get_absolute_time();
                }
            }
        }

#if USE_ESS_DAC
        bool ess_pending =
            (i2c_ringbuf_get_size_using(&i2c_ringbuffer0) > INT64_C(0)) || i2c_dma_is_busy();
#else
        bool ess_pending = false;
#endif

        // Low-power idle: when there is no audio to upsample and no I2C pending,
        // wait-for-interrupt instead of busy-looping. The core wakes on the next
        // event (USB buffer-status IRQ for new data, or timer0 housekeeping at
        // TIMER0_US). System/USB clocks keep running, so enumeration is preserved.
        // Track the last time audio data actually arrived (now_playing is
        // bumped by the USB audio packet handler).
        static uint32_t now_playing_seen = UINT32_C(0);
        uint32_t now_playing_new = atomic_load_explicit(&now_playing, memory_order_relaxed);
        if (now_playing_new != now_playing_seen) {
            now_playing_seen = now_playing_new;
            last_audio_time_us = time_us_64();
        }

        // Dynamic WFI poll period for Core0 (same idea as Core1):
        //   playing (recent packets) -> CORE0_WFI_PLAY_US (250us)
        //   idle (no recent packets) -> CORE0_WFI_IDLE_US (1ms)
        if (ENABLE_LOW_POWER_IDLE_CORE0) {
            bool playing = ((int64_t)(time_us_64() - last_audio_time_us) < CORE0_PLAY_DETECT_US);
            core0_timer_set_period(playing ? CORE0_WFI_PLAY_US : CORE0_WFI_IDLE_US);

            if (!ess_pending) {
                __wfi();
            }
        } else {
            sleep_us(UINT64_C(100));
        }
    }
}
