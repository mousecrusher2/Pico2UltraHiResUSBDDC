/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "i2s_dma.h"

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include <hardware/dma.h>
#include <hardware/pio.h>
#include <hardware/structs/dma_debug.h>
#include <hardware/sync.h>
#include <pico.h>

static constexpr uint32_t WORDS_PER_FRAME = UINT32_C(2);
static constexpr uint32_t RING_WORDS = I2S_DMA_RING_FRAMES * WORDS_PER_FRAME;

// DMAのリング機能は、2のべき乗の大きさで、その大きさに揃えたアドレスにしか使えない
static constexpr uint32_t RING_SIZE_BITS = UINT32_C(15);
static constexpr uint32_t RING_BYTES = RING_WORDS * (uint32_t)sizeof(uint32_t);
static_assert(
    RING_BYTES == UINT32_C(1) << RING_SIZE_BITS,
    "I2S_DMA_RING_FRAMES must fill the DMA ring of RING_SIZE_BITS"
);

alignas(RING_BYTES) static uint32_t ring[RING_WORDS];

static uint32_t dma_ch;
static dma_channel_config dma_config;

// DMAが読み終えたフレーム数と、書き込んだフレーム数
// read_count <= write_count <= read_count + I2S_DMA_RING_FRAMES
// 一周しても差は正しいので、0に戻さない
// 送信中の割り込みと、割り込みを止めた後のメインループから読み書きするので、アトミックにする
static _Atomic uint32_t read_count;
static _Atomic uint32_t write_count;

static inline uint32_t *get_frame(uint32_t count) {
    return ring + ((count & (I2S_DMA_RING_FRAMES - UINT32_C(1))) * WORDS_PER_FRAME);
}

// リングバッファの末尾までのフレーム数
static inline uint32_t get_frames_to_end(uint32_t count) {
    return I2S_DMA_RING_FRAMES - (count & (I2S_DMA_RING_FRAMES - UINT32_C(1)));
}

static void clear_frames(uint32_t start, uint32_t length) {
    uint32_t to_end = get_frames_to_end(start);
    uint32_t length1 = length < to_end ? length : to_end;
    memset(get_frame(start), 0, sizeof(uint32_t) * WORDS_PER_FRAME * length1);
    memset(ring, 0, sizeof(uint32_t) * WORDS_PER_FRAME * (length - length1));
}

void i2s_dma_init(PIO pio, uint32_t sm) {
    dma_ch = (uint32_t)dma_claim_unused_channel(true);

    dma_config = dma_channel_get_default_config(dma_ch);
    channel_config_set_transfer_data_size(&dma_config, DMA_SIZE_32);
    channel_config_set_read_increment(&dma_config, true);
    channel_config_set_write_increment(&dma_config, false);
    // 読むアドレスを、リングバッファの末尾から先頭に戻す
    channel_config_set_ring(&dma_config, false, RING_SIZE_BITS);
    channel_config_set_dreq(&dma_config, pio_get_dreq(pio, sm, true));
    dma_channel_configure(
        dma_ch,
        &dma_config,
        &pio->txf[sm],
        ring,
        dma_encode_endless_transfer_count(),
        false
    );
}

void i2s_dma_prepare(void) {
    memset(ring, 0, sizeof(ring));
    atomic_store_explicit(&read_count, UINT32_C(0), memory_order_relaxed);
    atomic_store_explicit(&write_count, UINT32_C(0), memory_order_relaxed);
    dma_channel_set_read_addr(dma_ch, ring, false);
    // 書き込むと、値によらずDREQのカウンタがクリアされ、FIFOの空きの通知がやり直される
    dma_debug_hw->ch[dma_ch].dbg_ctdreq = UINT32_C(0);
}

void i2s_dma_start(void) {
    // DMAが読む前に、データの書き込みを完了させる
    __dmb();
    dma_channel_start(dma_ch);
}

void i2s_dma_stop(void) {
    // 有効なまま中止すると、再び起動することがあるので、先に無効にする(RP2350-E5)
    dma_channel_config disabled_config = dma_config;
    channel_config_set_enable(&disabled_config, false);
    dma_channel_set_config(dma_ch, &disabled_config, false);

    uint32_t mask = UINT32_C(1) << dma_ch;
    dma_hw->abort = mask;
    while (dma_hw->abort & mask) {
        tight_loop_contents();
    }
    // BUSYが落ちるまでは、再び起動してはいけない
    while (dma_channel_is_busy(dma_ch)) {
        tight_loop_contents();
    }

    dma_channel_set_config(dma_ch, &dma_config, false);
}

void i2s_dma_update(void) {
    // READ_ADDRは、読み終えると次に読むアドレスに進む
    uintptr_t read_addr = (uintptr_t)dma_hw->ch[dma_ch].read_addr;
    // DMAが読み終える前に、フレームを0で埋めないようにする
    __dmb();

    // Lchだけを読んだフレームは、まだ読み終えていない
    uint32_t index =
        (uint32_t)((read_addr - (uintptr_t)ring) / (sizeof(uint32_t) * WORDS_PER_FRAME));
    uint32_t read = atomic_load_explicit(&read_count, memory_order_relaxed);
    // 前回からDMAが1周していなければ、進んだ数は正しい
    uint32_t advanced = (index - read) & (I2S_DMA_RING_FRAMES - UINT32_C(1));
    clear_frames(read, advanced);
    read += advanced;
    atomic_store_explicit(&read_count, read, memory_order_relaxed);

    // 書き込んだフレームより先を読んでいれば、そこまでは無音を送ったので、続きはその次から書き込む
    uint32_t written = atomic_load_explicit(&write_count, memory_order_relaxed);
    if ((int32_t)(read - written) > INT32_C(0)) {
        atomic_store_explicit(&write_count, read, memory_order_relaxed);
    }
}

uint32_t i2s_dma_get_free(void) {
    uint32_t read = atomic_load_explicit(&read_count, memory_order_relaxed);
    uint32_t written = atomic_load_explicit(&write_count, memory_order_relaxed);
    return read + I2S_DMA_RING_FRAMES - written;
}

uint32_t i2s_dma_get_pending(void) {
    uint32_t read = atomic_load_explicit(&read_count, memory_order_relaxed);
    uint32_t written = atomic_load_explicit(&write_count, memory_order_relaxed);
    return written - read;
}

void i2s_dma_write(const uint32_t *data, uint32_t length) {
    uint32_t written = atomic_load_explicit(&write_count, memory_order_relaxed);
    uint32_t to_end = get_frames_to_end(written);
    uint32_t length1 = length < to_end ? length : to_end;
    memcpy(get_frame(written), data, sizeof(uint32_t) * WORDS_PER_FRAME * length1);
    memcpy(
        ring,
        data + (WORDS_PER_FRAME * length1),
        sizeof(uint32_t) * WORDS_PER_FRAME * (length - length1)
    );
    atomic_store_explicit(&write_count, written + length, memory_order_relaxed);
}
