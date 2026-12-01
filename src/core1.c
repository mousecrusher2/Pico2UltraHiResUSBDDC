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

// Core0が、Core1の起動に必要な初期化を終えたことを示す
static atomic_bool is_core0_ready = false;

// Core0からの停止要求と、Core1が停止していることを示す応答
static atomic_bool pause_requested = false;
static atomic_bool is_paused = false;

void core1_pause(void) {
    atomic_store_explicit(&pause_requested, true, memory_order_release);
    // Core1がイベントを待っていれば起こす
    __dsb();
    __sev();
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
    atomic_store_explicit(&is_paused, false, memory_order_release);
}

_Noreturn static void core1_main(void) {
    // Core0がcore1_launchより前に行った初期化を見る
    while (!atomic_load_explicit(&is_core0_ready, memory_order_acquire)) {
        tight_loop_contents();
    }

    // I2S初期化
    init_i2s_interface();

    while (true) {
        pause_if_requested();

        if (TEST_MODE) {
            gpio_put(TEST_PIN2, true);
        }
        bool has_more_work = transmit_to_dac_task();
        if (TEST_MODE) {
            gpio_put(TEST_PIN2, false);
        }
        // DMAの割り込みか、Core0からのイベントを待つ
        // イベントは記憶されるので、待ち始める前に起きていれば、すぐに次の処理に進む
        if (ENABLE_LOW_POWER_IDLE_CORE1 && !has_more_work) {
            __wfe();
        }
    }
}

void core1_launch(void) {
    atomic_store_explicit(&is_core0_ready, true, memory_order_release);
    multicore_launch_core1(core1_main);
}
