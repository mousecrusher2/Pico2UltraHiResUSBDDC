/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "transmit_to_dac.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <hardware/pio.h>
#include <pico/stdlib.h>

#include "common.h"
#include "fft_fir_coef.h"
#include "i2s_dma.h"
#include "i2s_pio_interface.h"
#include "ringbuffer.h"
#include "upsampling.h"

// 1ブロックの最大のサンプル数
#define SIZE_BLOCK_OUT (SIZE_I2S_DMA_BLOCK / UINT32_C(2))
#define SIZE_BLOCK_IN (SIZE_BLOCK_OUT / CORE1_UP_RATIO_MAX)

static_assert(SIZE_BLOCK_IN >= FFT_FIR_MAX_INPUT, "CORE1_PROCESS_US is too small");
// 出力を始めるときに、すべてのブロックを埋められるようにする
static_assert(
    SIZE_BLOCK_IN * DEPTH_DMA_TX_BUFFER <= (uint32_t)SIZE_BUFFER_FB_THRESHOLD,
    "SIZE_BUFFER_FB_THRESHOLD is too small to fill all DMA blocks"
);

// 以下のデータは、アトミック変数を除いてCore1だけが読み書きする

static pio_hw_t *const pio = pio0;
static const uint32_t sm = UINT32_C(0);
static pio_sm_config sm_config;
static uint32_t offset;

// 1ブロックのアップサンプリング前と後のサンプル数 出力を始めるときに決める
static uint32_t block_in_len;
static uint32_t block_out_len;

atomic_bool enable_output = false;
_Atomic uint32_t time_start_output_us;

// PIOのFIFOを空にして、フレームの先頭から始める 分周率も設定し直す
static void restart_pio(void) {
    I2S_freq_init(pio, sm, &sm_config, offset);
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

    // PIO I2Sの初期化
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
}

// アップサンプリングに使用するメモリを静的確保
static float from_core0_Lch[SIZE_BLOCK_IN];
static float from_core0_Rch[SIZE_BLOCK_IN];
static float upsr_core1_Lch[SIZE_BLOCK_OUT];
static float upsr_core1_Rch[SIZE_BLOCK_OUT];

// 1ブロックの長さを決める
static void set_block_len(void) {
    uint32_t freq_in = active_freq * get_ratio_upsampling_core0(active_freq);
    uint32_t in_len =
        (uint32_t)((uint64_t)freq_in * CORE1_PROCESS_US / UINT64_C(1000000)); // us -> s
    uint32_t core1_block_len = upsampling_core1_get_block_len();

    if (in_len < core1_block_len) {
        in_len = core1_block_len;
    }
    if (in_len > SIZE_BLOCK_IN) {
        in_len = SIZE_BLOCK_IN;
    }
    if (core1_block_len > UINT32_C(0)) {
        in_len -= in_len % core1_block_len;
    }
    // CORE1_PROCESS_USが小さくても、長さ0のブロックにはしない
    if (in_len == UINT32_C(0)) {
        in_len = UINT32_C(1);
    }

    block_in_len = in_len;
    block_out_len = in_len * get_ratio_upsampling_core1();
}

// 1ブロックをアップサンプリングしてDMAに渡す
// 入力がin_lenしかないときと、アップサンプリングの出力が足りないときは、残りを無音にする
// 空いているブロックか入力がないときは、何もせずにfalseを返す
static bool __not_in_flash_func(submit_block)(uint32_t in_len) {
    uint32_t *block = i2s_dma_get_free_block();
    if (block == NULL) {
        return false;
    }
    if (!ringbuf_read_array(from_core0_Lch, from_core0_Rch, in_len, &buffer_upsr_data_0)) {
        return false;
    }
    if (in_len < block_in_len) {
        memset(from_core0_Lch + in_len, 0, sizeof(float) * (block_in_len - in_len));
        memset(from_core0_Rch + in_len, 0, sizeof(float) * (block_in_len - in_len));
    }

    uint32_t out_len = upsampling_process_core1(
        from_core0_Lch,
        from_core0_Rch,
        upsr_core1_Lch,
        upsr_core1_Rch,
        block_in_len
    );
    if (out_len > block_out_len) {
        out_len = block_out_len;
    }

    uint32_t count = UINT32_C(0);
    for (uint32_t i = UINT32_C(0); i < out_len; i++) {
        block[count++] = (uint32_t)float_to_int32_saturating(upsr_core1_Lch[i]);
        block[count++] = (uint32_t)float_to_int32_saturating(upsr_core1_Rch[i]);
    }
    uint32_t block_len = block_out_len * UINT32_C(2);
    if (count < block_len) {
        memset(block + count, 0, sizeof(uint32_t) * (block_len - count));
    }
    i2s_dma_submit_block();
    return true;
}

// 溜まっているデータでDMA転送バッファを埋めてから、出力を始める
static void start_output(void) {
    set_block_len();
    restart_pio();
    i2s_dma_prepare(block_out_len * UINT32_C(2));

    bool is_submitted = true;
    while (is_submitted) {
        is_submitted = submit_block(block_in_len);
    }

    atomic_store_explicit(&time_start_output_us, time_us_32(), memory_order_relaxed);
    atomic_store_explicit(&enable_output, true, memory_order_release);
    i2s_dma_start();
}

// 溜まっているデータを、1ブロックに足りなくてもDMAに渡す データがないときはfalseを返す
static bool __not_in_flash_func(submit_remaining)(void) {
    int32_t length = get_size_using(&buffer_upsr_data_0);
    if (length <= INT32_C(0)) {
        return false;
    }
    return submit_block((uint32_t)length < block_in_len ? (uint32_t)length : block_in_len);
}

// フラッシュにある呼び出し元に展開されないようにする
bool __no_inline_not_in_flash_func(transmit_to_dac_task)(void) {
    if (!atomic_load_explicit(&enable_output, memory_order_relaxed)) {
        // バッファに規定量以上のデータが溜まってから出力開始
        if (get_size_using(&buffer_upsr_data_0) <= SIZE_BUFFER_FB_THRESHOLD) {
            return false;
        }
        start_output();
        return true;
    }

    if (!i2s_dma_is_running()) {
        // 1ブロックに足りないデータは、途中に無音が入らないように、DMAが止まるまで続きを待ってから送る
        // 止まったことを確かめてから水位を読むので、それまでに届いたデータを残して停止することはない
        if (i2s_dma_get_pending() == UINT32_C(0) && !submit_remaining()) {
            // 入ってくるデータが枯渇し、すべてのデータを送信完了したので出力停止
            atomic_store_explicit(&enable_output, false, memory_order_release);
            return true;
        }
        // 今渡したブロックか、DMAが止まってから渡したブロックを送る
        i2s_dma_start();
        return true;
    }

    return submit_block(block_in_len);
}

void stop_output(void) {
    i2s_dma_abort();
    restart_pio();
    atomic_store_explicit(&enable_output, false, memory_order_release);
}
