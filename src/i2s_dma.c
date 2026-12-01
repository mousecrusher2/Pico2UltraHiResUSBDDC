/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "i2s_dma.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <hardware/dma.h>
#include <hardware/irq.h>
#include <hardware/pio.h>
#include <hardware/structs/dma_debug.h>
#include <hardware/sync.h>
#include <pico.h>

#include "common.h"

// 数からブロックの位置を求めるので、数が一周しても連続するように2のべき乗にする
// 送信中のブロック、次のブロックと、書き込み中のブロックが必要なので、3以上にする
static_assert(
    DEPTH_DMA_TX_BUFFER >= UINT32_C(3)
        && (DEPTH_DMA_TX_BUFFER & (DEPTH_DMA_TX_BUFFER - UINT32_C(1))) == UINT32_C(0),
    "DEPTH_DMA_TX_BUFFER must be a power of 2 and at least 3"
);

static uint32_t blocks[DEPTH_DMA_TX_BUFFER][SIZE_I2S_DMA_BLOCK];

// 同じDREQに複数のチャンネルをつないではいけないので、FIFOに書き込むのはデータチャンネルだけ
static uint32_t data_ch;
static uint32_t ctrl_ch;
static dma_channel_config data_config;
static dma_channel_config ctrl_config;

// データチャンネルが次に送るブロック 制御チャンネルが読む
// 止まっているときはNULL
static _Atomic(const uint32_t *) next_block;
static_assert(sizeof(next_block) == sizeof(uint32_t), "next_block must be a single DMA word");

// 提出したブロック、next_blockに書き込んだブロック、送り終えたブロックの数
// released_count <= assigned_count <= submitted_count
// 一周しても差は正しいので、0に戻さない
static _Atomic uint32_t submitted_count; // i2s_dma_submit_blockだけが書き換える
static _Atomic uint32_t assigned_count; // 割り込みと、割り込みを禁止したi2s_dma_abortが書き換える
static _Atomic uint32_t released_count; // 割り込みと、割り込みを禁止したi2s_dma_abortが書き換える

static atomic_bool is_running = false;

static inline uint32_t *get_block(uint32_t count) {
    return blocks[count % DEPTH_DMA_TX_BUFFER];
}

// 制御チャンネルがnext_blockを渡し終えたときと、データチャンネルがNULLを受け取って止まったときに呼ばれる
// 渡したブロックを送り終える前に、その次のブロックをnext_blockに書き込む
// 間に合わなければ同じブロックがもう一度送られるが、送信中のブロックを空きと誤解することはない
static void __not_in_flash_func(i2s_dma_irq_handler)(void) {
    bool is_handed = dma_channel_get_irq0_status(ctrl_ch);
    bool is_stopped = dma_channel_get_irq0_status(data_ch);
    // DMAが読み終わる前に、ブロックを空きにしないようにする
    __dmb();

    if (!is_stopped) {
        // i2s_dma_abortが取り消した割り込みが、保留されたままになっていることがある
        if (!is_handed) {
            return;
        }
        // NULLを渡したときは、データチャンネルの割り込みで処理する
        if (atomic_load_explicit(&next_block, memory_order_relaxed) == NULL) {
            dma_channel_acknowledge_irq0(ctrl_ch);
            return;
        }
    }

    // 止まっていなければ、最後にnext_blockに書き込んだブロックを送っている
    // 止まっていれば、next_blockに書き込んだブロックをすべて送り終えている
    uint32_t assigned = atomic_load_explicit(&assigned_count, memory_order_relaxed);
    uint32_t released = is_stopped ? assigned : assigned - UINT32_C(1);
    atomic_store_explicit(&released_count, released, memory_order_release);

    const uint32_t *next = NULL;
    if (assigned != atomic_load_explicit(&submitted_count, memory_order_acquire)) {
        next = get_block(assigned);
        atomic_store_explicit(&assigned_count, assigned + UINT32_C(1), memory_order_relaxed);
    }
    atomic_store_explicit(&next_block, next, memory_order_relaxed);
    __dmb();

    // ここまでにnext_blockがもう一度渡されていれば、その割り込みも合わせて消す
    // 渡されたのが書き換えた後のブロックのときは、次も同じブロックが送られるが、空きにはしないので安全
    // NULLが渡されたときは、データチャンネルの割り込みが残るので、止まったことは失われない
    while (dma_channel_is_busy(ctrl_ch)) {
        tight_loop_contents();
    }
    dma_channel_acknowledge_irq0(ctrl_ch);

    if (is_stopped) {
        dma_channel_acknowledge_irq0(data_ch);
        if (next != NULL) {
            dma_channel_start(ctrl_ch);
        } else {
            atomic_store_explicit(&is_running, false, memory_order_release);
        }
    }
}

void i2s_dma_init(PIO pio, uint32_t sm) {
    data_ch = (uint32_t)dma_claim_unused_channel(true);
    ctrl_ch = (uint32_t)dma_claim_unused_channel(true);

    data_config = dma_channel_get_default_config(data_ch);
    channel_config_set_transfer_data_size(&data_config, DMA_SIZE_32);
    channel_config_set_read_increment(&data_config, true);
    channel_config_set_write_increment(&data_config, false);
    channel_config_set_dreq(&data_config, pio_get_dreq(pio, sm, true));
    channel_config_set_chain_to(&data_config, ctrl_ch);
    // ブロックを送り終えたときではなく、NULLを受け取ったときに割り込みを起こす
    channel_config_set_irq_quiet(&data_config, true);
    dma_channel_configure(
        data_ch,
        &data_config,
        &pio->txf[sm],
        NULL, // 制御チャンネルが書き込む
        UINT32_C(0), // i2s_dma_prepareで設定する
        false
    );

    ctrl_config = dma_channel_get_default_config(ctrl_ch);
    channel_config_set_transfer_data_size(&ctrl_config, DMA_SIZE_32);
    channel_config_set_read_increment(&ctrl_config, false);
    channel_config_set_write_increment(&ctrl_config, false);
    dma_channel_configure(
        ctrl_ch,
        &ctrl_config,
        &dma_hw->ch[data_ch].al3_read_addr_trig,
        &next_block,
        dma_encode_transfer_count(UINT32_C(1)),
        false
    );

    irq_set_exclusive_handler(DMA_IRQ_0, i2s_dma_irq_handler);
    dma_set_irq0_channel_mask_enabled((UINT32_C(1) << data_ch) | (UINT32_C(1) << ctrl_ch), true);
    irq_set_enabled(DMA_IRQ_0, true);
}

void i2s_dma_prepare(uint32_t block_len) {
    dma_channel_set_transfer_count(data_ch, dma_encode_transfer_count(block_len), false);
    // 書き込むと、値によらずDREQのカウンタがクリアされ、FIFOの空きの通知がやり直される
    dma_debug_hw->ch[data_ch].dbg_ctdreq = UINT32_C(0);
}

uint32_t *__not_in_flash_func(i2s_dma_get_free_block)(void) {
    if (i2s_dma_get_pending() >= DEPTH_DMA_TX_BUFFER) {
        return NULL;
    }
    return get_block(atomic_load_explicit(&submitted_count, memory_order_relaxed));
}

void __not_in_flash_func(i2s_dma_submit_block)(void) {
    // 割り込みがブロックをDMAに渡す前に、データの書き込みを完了させる
    __dmb();
    uint32_t submitted = atomic_load_explicit(&submitted_count, memory_order_relaxed);
    atomic_store_explicit(&submitted_count, submitted + UINT32_C(1), memory_order_release);
}

uint32_t __not_in_flash_func(i2s_dma_get_pending)(void) {
    uint32_t submitted = atomic_load_explicit(&submitted_count, memory_order_relaxed);
    uint32_t released = atomic_load_explicit(&released_count, memory_order_acquire);
    return submitted - released;
}

void __not_in_flash_func(i2s_dma_start)(void) {
    atomic_store_explicit(&is_running, true, memory_order_relaxed);
    __dmb();
    // next_blockはNULLなのでまだ何も送られないが、データチャンネルの割り込みが最初のブロックを渡す
    dma_channel_start(ctrl_ch);
}

bool __not_in_flash_func(i2s_dma_is_running)(void) {
    return atomic_load_explicit(&is_running, memory_order_acquire);
}

// チャンネルを無効にし、連鎖もしないようにする
static void disable_channel(uint32_t ch, const dma_channel_config *config) {
    dma_channel_config disabled_config = *config;
    channel_config_set_enable(&disabled_config, false);
    channel_config_set_chain_to(&disabled_config, ch);
    dma_channel_set_config(ch, &disabled_config, false);
}

void i2s_dma_abort(void) {
    uint32_t mask = (UINT32_C(1) << data_ch) | (UINT32_C(1) << ctrl_ch);
    uint32_t save = save_and_disable_interrupts();

    // 有効なまま中止すると、連鎖で再び起動することがあるので、先に無効にする(RP2350-E5)
    disable_channel(data_ch, &data_config);
    disable_channel(ctrl_ch, &ctrl_config);
    dma_hw->abort = mask;
    while (dma_hw->abort & mask) {
        tight_loop_contents();
    }
    // BUSYが落ちるまでは、再び起動してはいけない
    while (dma_channel_is_busy(data_ch) || dma_channel_is_busy(ctrl_ch)) {
        tight_loop_contents();
    }
    dma_channel_acknowledge_irq0(data_ch);
    dma_channel_acknowledge_irq0(ctrl_ch);
    // DMAが読み終わる前に、ブロックを空きにしないようにする
    __dmb();

    uint32_t submitted = atomic_load_explicit(&submitted_count, memory_order_relaxed);
    atomic_store_explicit(&assigned_count, submitted, memory_order_relaxed);
    atomic_store_explicit(&released_count, submitted, memory_order_relaxed);
    atomic_store_explicit(&next_block, NULL, memory_order_relaxed);
    atomic_store_explicit(&is_running, false, memory_order_relaxed);

    dma_channel_set_config(data_ch, &data_config, false);
    dma_channel_set_config(ctrl_ch, &ctrl_config, false);
    restore_interrupts(save);
}
