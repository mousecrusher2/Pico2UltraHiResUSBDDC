/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "transmit_to_dac.h"

#include <stdatomic.h>
#include <stdint.h>

#include <hardware/pio.h>
#include <hardware/timer.h>
#include <pico/stdlib.h>

#include "common.h"
#include "i2s_dma.h"
#include "i2s_pio_interface.h"
#include "ringbuffer.h"

// 出力の最大の周波数
static constexpr uint32_t MAX_OUTPUT_FREQ = UINT32_C(48'000) * CORE0_UP_RATIO;

// 出力の周波数が最大のときに、DMAがリングバッファを1周する時間(us)
static constexpr uint32_t RING_LAP_US =
    (uint32_t)((uint64_t)I2S_DMA_RING_FRAMES * UINT64_C(1'000'000) / MAX_OUTPUT_FREQ);

// 割り込みが1周期遅れても、DMAが1周する前に読み終えたフレームを0で埋められるようにする
static_assert(
    CORE1_TRANSMIT_PERIOD_US * UINT32_C(2) <= RING_LAP_US,
    "CORE1_TRANSMIT_PERIOD_US is too long for the I2S DMA ring buffer"
);

// 1回に変換してDMAに渡す最大のフレーム数
static constexpr uint32_t SIZE_CHUNK = UINT32_C(256);

// 以下のデータは、アトミック変数を除いてCore1だけが読み書きする
// 出力中はタイマー割り込みだけが使い、止まっている間はメインループだけが使う

static pio_hw_t *const pio = pio0;
static constexpr uint32_t sm = UINT32_C(0);
static pio_sm_config sm_config;
static uint32_t offset;

// 出力中に、DMAにデータを渡すタイマー割り込みのアラーム
static uint32_t alarm_num;
static absolute_time_t alarm_time;

static float from_core0_Lch[SIZE_CHUNK];
static float from_core0_Rch[SIZE_CHUNK];
static uint32_t chunk[SIZE_CHUNK * UINT32_C(2)];

atomic_bool enable_output = false;
_Atomic uint32_t time_start_output_us;

// PIOのFIFOを空にして、フレームの先頭から始める 分周率も設定し直す
static void restart_pio(void) {
    I2S_freq_init(pio, sm, &sm_config, offset);
}

// 届いているデータを、リングバッファの空きの分だけ32bit整数に変換してDMAに渡す
static void write_received_data(void) {
    while (true) {
        int32_t received = get_size_using(&buffer_upsr_data_0);
        if (received <= INT32_C(0)) {
            return;
        }
        uint32_t length = i2s_dma_get_free();
        if ((uint32_t)received < length) {
            length = (uint32_t)received;
        }
        if (length > SIZE_CHUNK) {
            length = SIZE_CHUNK;
        }
        if (length == UINT32_C(0)
            || !ringbuf_read_array(from_core0_Lch, from_core0_Rch, length, &buffer_upsr_data_0)) {
            return;
        }

        for (uint32_t i = UINT32_C(0); i < length; i++) {
            chunk[i * UINT32_C(2)] = (uint32_t)float_to_int32_saturating(from_core0_Lch[i]);
            chunk[(i * UINT32_C(2)) + UINT32_C(1)] =
                (uint32_t)float_to_int32_saturating(from_core0_Rch[i]);
        }
        i2s_dma_write(chunk, length);
    }
}

// 前回の目標の時刻から1周期後に、次のタイマー割り込みを起こす
static void schedule_alarm(void) {
    alarm_time = delayed_by_us(alarm_time, CORE1_TRANSMIT_PERIOD_US);
    // 割り込みが遅れて目標の時刻を過ぎていれば、今から1周期後にする
    while (hardware_alarm_set_target(alarm_num, alarm_time)) {
        alarm_time = make_timeout_time_us(CORE1_TRANSMIT_PERIOD_US);
    }
}

// 出力中に、DMAが読み終えたフレームを0で埋め、届いたデータを書き足す
// メインループが別の処理をしていても、割り込みなので止まらずに動く
static void transmit_alarm_callback(uint) {
    // stop_outputが取り消す前に、割り込みが起きていることがある
    if (!atomic_load_explicit(&enable_output, memory_order_acquire)) {
        return;
    }

    if (TEST_MODE) {
        gpio_put(TEST_PIN2, true);
    }

    i2s_dma_update();
    write_received_data();

    if (i2s_dma_get_pending() == UINT32_C(0)) {
        // 入ってくるデータが枯渇し、すべてのデータを送信完了したので出力停止
        // PIOはFIFOに残っている無音を送ってから止まる
        i2s_dma_stop();
        atomic_store_explicit(&enable_output, false, memory_order_release);
    } else {
        schedule_alarm();
    }

    if (TEST_MODE) {
        gpio_put(TEST_PIN2, false);
    }
}

void init_i2s_interface(void) {
    if (I2S_SLEWRATE_FAST_ENABLE) {
        gpio_set_slew_rate(I2S_DATA_PIN, GPIO_SLEW_RATE_FAST);
        gpio_set_slew_rate(I2S_SIDESET_BASE, GPIO_SLEW_RATE_FAST);
        gpio_set_slew_rate(I2S_SIDESET_BASE + UINT32_C(1), GPIO_SLEW_RATE_FAST);
    }

    if (I2S_STRENGTH_REINFORCE_ENABLE) {
        gpio_set_drive_strength(I2S_DATA_PIN, GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_drive_strength(I2S_SIDESET_BASE, GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_drive_strength(I2S_SIDESET_BASE + UINT32_C(1), GPIO_DRIVE_STRENGTH_12MA);
    }

    if (I2S_SIDESET_CHANGE) {
        I2S_32bit_inv_program_init(
            pio,
            sm,
            I2S_DATA_PIN,
            I2S_SIDESET_BASE,
            AUDIO_INITIAL_FREQ,
            &sm_config,
            &offset
        );
    } else {
        I2S_32bit_program_init(
            pio,
            sm,
            I2S_DATA_PIN,
            I2S_SIDESET_BASE,
            AUDIO_INITIAL_FREQ,
            &sm_config,
            &offset
        );
    }

    i2s_dma_init(pio, sm);

    // アラームの割り込みは、この関数を呼んだCore1で動く
    alarm_num = (uint32_t)hardware_alarm_claim_unused(true);
    hardware_alarm_set_callback(alarm_num, transmit_alarm_callback);
}

// 溜まっているデータでリングバッファを埋めてから、出力を始める
static void start_output(void) {
    restart_pio();
    i2s_dma_prepare();
    write_received_data();

    atomic_store_explicit(&time_start_output_us, time_us_32(), memory_order_relaxed);
    atomic_store_explicit(&enable_output, true, memory_order_release);
    i2s_dma_start();

    alarm_time = get_absolute_time();
    schedule_alarm();
}

void transmit_to_dac_task(void) {
    // 出力中は、タイマー割り込みがデータを渡す
    if (atomic_load_explicit(&enable_output, memory_order_acquire)) {
        return;
    }

    // バッファに規定量以上のデータが溜まってから出力開始
    if (get_size_using(&buffer_upsr_data_0) <= SIZE_BUFFER_FB_THRESHOLD) {
        return;
    }
    start_output();
}

void stop_output(void) {
    // 取り消す前に割り込みが起きても、何もしないようにする
    atomic_store_explicit(&enable_output, false, memory_order_release);
    hardware_alarm_cancel(alarm_num);
    i2s_dma_stop();
    restart_pio();
}
