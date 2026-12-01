/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "core1.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include <hardware/sync.h>
#include <pico/multicore.h>
#include <pico/stdlib.h>

#include "common.h"
#include "transmit_to_dac.h"

// Core1 wake-up alarm pool.
//
// IMPORTANT (why a dedicated pool is required):
// The default alarm pool is backed by hardware alarm 0 (TIMER_IRQ_0). Its
// handler dispatch and irq_set_enabled() live on whichever core created it
// (Core0 here, via timer0), and irq_set_enabled() only affects the CALLING
// core's NVIC on RP2350. A timer on the default pool therefore dispatches on
// Core0 and NEVER wakes Core1 from WFI (this was the original failure: Core1
// slept forever, DMA starved, no I2S output).
//
// Fix: create a dedicated pool on an otherwise-unused hardware alarm (2 ->
// TIMER_IRQ_2) WHILE RUNNING ON CORE1. irq_add_shared_handler/irq_set_enabled
// then take effect in Core1's NVIC, so the callback runs on Core1 and WFI is
// released.
//
// The wake source is a ONE-SHOT alarm armed just before each WFI, so the poll
// period can vary by state:
//   - output quiesced (stopped/idle): CORE1_WFI_IDLE_US (1ms)
//   - playing but nothing to submit (TX ring full): CORE1_WFI_PLAY_US (250us)
//     (DMA completion is polled, not IRQ-driven, so we must keep waking
//      promptly to re-arm DMA; 250us is far below one 2ms chunk => safe)
#define CORE1_WAKE_ALARM (UINT32_C(2))
static alarm_pool_t *core1_wake_pool = NULL;

// One-shot wake callback: does nothing but generate the Core1 TIMER_IRQ_2
// event that releases __wfi(). Returning 0 => alarm does not repeat.
static int64_t core1_wake_callback(__unused alarm_id_t id, __unused void *user_data) {
    return INT64_C(0);
}

// Core0が、Core1の起動に必要な初期化を終えたことを示す
static atomic_bool is_core0_ready = false;

// Core0からの停止要求と、Core1が停止していることを示す応答
static atomic_bool pause_requested = false;
static atomic_bool is_paused = false;

void core1_pause(void) {
    atomic_store_explicit(&pause_requested, true, memory_order_release);
    while (!atomic_load_explicit(&is_paused, memory_order_acquire)) {
        tight_loop_contents();
    }
}

void core1_resume(void) {
    atomic_store_explicit(&pause_requested, false, memory_order_release);
    // 次のcore1_pauseが、今回の応答を見て停止したと誤解しないように待つ
    while (atomic_load_explicit(&is_paused, memory_order_acquire)) {
        tight_loop_contents();
    }
}

// Core0から要求されていれば、再開されるまで停止する
static void pause_if_requested(void) {
    if (!atomic_load_explicit(&pause_requested, memory_order_acquire)) {
        return;
    }

    stop_output();
    atomic_store_explicit(&is_paused, true, memory_order_release);
    while (atomic_load_explicit(&pause_requested, memory_order_acquire)) {
        tight_loop_contents();
    }
    // 周波数やCPUクロックが変わっているので、PIO分周率を再設定する
    reset_i2s_freq();
    atomic_store_explicit(&is_paused, false, memory_order_release);
}

_Noreturn static void core1_main(void) {
    // Core0がcore1_launchより前に行った初期化を見る
    while (!atomic_load_explicit(&is_core0_ready, memory_order_acquire)) {
        tight_loop_contents();
    }

    // I2S初期化
    init_i2s_interface();

    if (ENABLE_LOW_POWER_IDLE_CORE1) {
        core1_wake_pool = alarm_pool_create(CORE1_WAKE_ALARM, UINT32_C(1));
    }

    while (true) {
        pause_if_requested();

        if (TEST_MODE) {
            gpio_put(TEST_PIN2, true);
        }
        dma_tx_start();
        if (TEST_MODE) {
            gpio_put(TEST_PIN2, false);
        }

        if (ENABLE_LOW_POWER_IDLE_CORE1 && core1_wake_pool) {
            bool quiesced = dma_tx_is_quiesced();
            bool nothing_to_submit = dma_tx_no_submit_pending();

            // Only WFI when there is genuinely nothing to do right now:
            //  - output fully stopped (idle), or
            //  - playing but the TX ring is full (waiting for DMA completion).
            // Otherwise the core must keep servicing DMA submission without
            // sleeping (underrun => audible glitch).
            if (quiesced || nothing_to_submit) {
                uint64_t poll_us = quiesced ? CORE1_WFI_IDLE_US : CORE1_WFI_PLAY_US;
                alarm_pool_add_alarm_at(
                    core1_wake_pool,
                    delayed_by_us(get_absolute_time(), poll_us),
                    core1_wake_callback,
                    NULL,
                    true
                );
                __wfi();
            } else {
                sleep_us(UINT64_C(5));
            }
        } else {
            sleep_us(UINT64_C(5));
        }
    }
}

void core1_launch(void) {
    atomic_store_explicit(&is_core0_ready, true, memory_order_release);
    multicore_launch_core1(core1_main);
}
