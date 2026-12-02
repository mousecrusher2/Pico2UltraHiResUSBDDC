/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include <stdatomic.h>
#include <stdint.h>

#include <hardware/clocks.h>
#include <hardware/sync.h>
#include <hardware/timer.h>
#include <hardware/vreg.h>
#include <pico/stdlib.h>

#include "common.h"
#include "core1.h"
#include "ess_specific.h"
#include "nonblocking_i2c.h"
#include "ringbuffer.h"
#include "transmit_to_dac.h"
#include "upsampling.h"
#include "usb_device_control.h"

atomic_bool is_high_power_mode = true;
static bool idle_clock_down = false; // High Powerモードだがアイドル中でLow Power設定を適用中

static struct repeating_timer timer0; // __wfi()から定期的に復帰する

// timer0の周期は再生中とアイドル中で切り替える(定期処理の間隔はCORE0_HOUSEKEEPING_USで管理)
static uint32_t core0_timer_period_us = TIMER0_US;
static uint64_t last_audio_time_us = UINT64_C(0);
static uint64_t next_housekeeping_us = UINT64_C(0);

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
    .is_reader_waiting_event = false, // 読み出し側もCore0
};

// Core1転送用
static float buffer_upsr_data_L[SIZE_UPSAMPLE_CORE0];
static float buffer_upsr_data_R[SIZE_UPSAMPLE_CORE0];
RINGBUFFER buffer_upsr_data_0 = {
    .buffer_L = buffer_upsr_data_L,
    .buffer_R = buffer_upsr_data_R,
    .size_buffer = SIZE_UPSAMPLE_CORE0,
    .is_reader_waiting_event = true,
};

I2C_RINGBUFFER i2c_ringbuffer0;

AUDIO_STATE audio_state;
uint32_t active_freq = AUDIO_INITIAL_FREQ;
_Atomic uint32_t now_playing = UINT32_C(0);
static uint32_t now_playing_old = UINT32_C(0);
static bool is_cleared_buffer = false;

static absolute_time_t time_start_i2c_transfer = UINT64_C(0);

// 処理はメインループで行うので、割り込みを起こすだけでよい
static bool core0_timer_callback(struct repeating_timer *) {
    return true;
}

// 実行中にtimer0の周期を変更する(変更があるときだけ再設定する)
// キャンセルと再登録の間にタイマー割り込みがtimer0を読まないよう割り込みを禁止する
static void core0_timer_set_period(uint32_t period_us) {
    if (period_us == UINT32_C(0) || period_us == core0_timer_period_us) {
        return;
    }
    uint32_t save = save_and_disable_interrupts();
    core0_timer_period_us = period_us;
    cancel_repeating_timer(&timer0);
    add_repeating_timer_us(-(int64_t)core0_timer_period_us, core0_timer_callback, nullptr, &timer0);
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

// ホストから受け付けた要求の反映と、定期的な処理を行う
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

    // timer0の周期に依存せず、CORE0_HOUSEKEEPING_USごとに定期処理を実行する
    uint64_t now_us = time_us_64();
    if ((int64_t)(now_us - next_housekeeping_us) < INT64_C(0)) {
        return;
    }
    next_housekeeping_us = now_us + CORE0_HOUSEKEEPING_US;

    bool is_high_power =
        (gpio_get(POWER_MODE_SWITCH_PIN) || ALWAYS_HIGH_POWER) && (!ALWAYS_LOW_POWER);
    if (is_high_power != get_is_high_power_mode()) {
        change_audio_config(active_freq, is_high_power);
    }

    gpio_put(ONBOARD_LED_PIN, is_high_power);

    // 再生停止時にバッファとフィルタの状態をクリアする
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
    if (USE_EXT_POWER_ENABLE) {
        gpio_init(EXT_POWER_ENABLE_PIN);
        gpio_set_dir(EXT_POWER_ENABLE_PIN, GPIO_OUT);
        gpio_put(EXT_POWER_ENABLE_PIN, false);
        sleep_us(BOOT_WAIT_TIME_US);
        gpio_put(EXT_POWER_ENABLE_PIN, true);
    } else {
        sleep_us(BOOT_WAIT_TIME_US);
    }

    // 電圧を先に上げてからシステムクロックを引き上げる
    vreg_set_voltage(V_CORE_HI);
    sleep_ms(UINT32_C(2));
    set_sys_clock_khz(SYS_CLOCK_KHZ_44K, true);
    sleep_us(UINT64_C(1));

    stdout_uart_init();

    if (TEST_MODE) {
        gpio_init(TEST_PIN1);
        gpio_init(TEST_PIN2);
        gpio_set_dir(TEST_PIN1, GPIO_OUT);
        gpio_set_dir(TEST_PIN2, GPIO_OUT);
    }

    atomic_store_explicit(&audio_state.freq, AUDIO_INITIAL_FREQ, memory_order_relaxed);
    atomic_store_explicit(&audio_state.bit_depth, UINT32_C(16), memory_order_relaxed);
    audio_state.mute = false;

    gpio_init(POWER_MODE_SWITCH_PIN);
    gpio_set_dir(POWER_MODE_SWITCH_PIN, GPIO_IN);
    gpio_pull_down(POWER_MODE_SWITCH_PIN);

    gpio_init(ONBOARD_LED_PIN);
    gpio_set_dir(ONBOARD_LED_PIN, GPIO_OUT);
    gpio_put(ONBOARD_LED_PIN, true);

    setup_I2C();

    if (USE_ESS_DAC) {
        ess_dac_initialize();
        sleep_ms(UINT32_C(10));
    }

    init_upsampling_filter();

    add_repeating_timer_us(-TIMER0_US, core0_timer_callback, nullptr, &timer0);

    core1_launch();

    if (USE_ESS_DAC) {
        ess_dac_activate();
        sleep_ms(UINT32_C(10));
    }

    if (USE_ESS_DAC) {
        ess_dac_i2c_setup();
        clear_i2c_ringbuffer(&i2c_ringbuffer0);
    }

    // ホストからの要求に遅れずに応答できるように、初期化したらすぐにメインループに入る
    usb_sound_card_init();

    while (true) {
        usb_sound_card_task();
        core0_housekeeping();

        // High Powerモードのアイドル時クロックダウン
        // 処理を再開するときはアップサンプリングの前に元のクロック・電圧へ戻す
        if (ENABLE_IDLE_DOWN_CLOCK && (idle_clock_down || get_is_high_power_mode())) {
            bool work_pending = (get_size_using(&buffer_ep) > INT32_C(0))
                                || (get_size_using(&buffer_upsr_data_0) > INT32_C(0))
                                || atomic_load_explicit(&enable_output, memory_order_relaxed);
            bool audio_recent = ((int64_t)(time_us_64() - last_audio_time_us) < IDLE_DOWN_DELAY_US);
            bool want_down = get_is_high_power_mode() && !work_pending && !audio_recent;
            if (USE_ESS_DAC
                && (i2c_dma_is_busy()
                    || (i2c_ringbuf_get_size_using(&i2c_ringbuffer0) > UINT32_C(0)))) {
                want_down = false;
            }
            if (want_down != idle_clock_down) {
                idle_clock_down = want_down;
                core1_pause();
                renew_clock_idle_down(want_down);
                core1_resume();
            }
        }

        if (TEST_MODE) {
            gpio_put(TEST_PIN1, true);
        }
        upsampling_process_core0();
        if (TEST_MODE) {
            gpio_put(TEST_PIN1, false);
        }

        if (USE_ESS_DAC) {
            int64_t elapsed_us =
                absolute_time_diff_us(time_start_i2c_transfer, get_absolute_time());
            static int32_t size_transfer = INT32_C(0);

            if ((!i2c_dma_is_busy())
                && (elapsed_us
                    >= I2C_ESS_DAC_TRANSFER_INTERVAL_USEC * (size_transfer + INT32_C(1)))) {
                I2C_RB_DATA buffer;
                if (i2c_ringbuf_read(&buffer, &i2c_ringbuffer0)) {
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

        bool ess_pending =
            USE_ESS_DAC
            && ((i2c_ringbuf_get_size_using(&i2c_ringbuffer0) > UINT32_C(0)) || i2c_dma_is_busy());

        // 最後に音声パケットを受信した時刻を更新する
        static uint32_t now_playing_seen = UINT32_C(0);
        uint32_t now_playing_new = atomic_load_explicit(&now_playing, memory_order_relaxed);
        if (now_playing_new != now_playing_seen) {
            now_playing_seen = now_playing_new;
            last_audio_time_us = time_us_64();
        }

        // 再生中とアイドル中でtimer0の周期を切り替え、I2C送信がなければWFIで待機する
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
