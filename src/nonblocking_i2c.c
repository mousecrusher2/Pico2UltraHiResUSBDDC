/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "nonblocking_i2c.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <hardware/dma.h>
#include <hardware/i2c.h>
#include <hardware/irq.h>
#include <hardware/sync.h>
#include <pico.h>

#include "common.h"

// I2Cの割り込みと共有する
static atomic_bool is_transferring_data;
static _Atomic(i2c_hw_t *) transferring_i2c_hw;
static uint32_t dma_ch;
static dma_channel_config c_dma;
static uint32_t i2c_tx_cmd_data[SIZE_I2C_TRANSFER_MAX];

static void i2c_irq_handler(void);

void i2c_dma_initialize(i2c_inst_t *i2c) {
    dma_ch = (uint32_t)dma_claim_unused_channel(true);

    c_dma = dma_channel_get_default_config(dma_ch);
    channel_config_set_transfer_data_size(&c_dma, DMA_SIZE_32);
    channel_config_set_read_increment(&c_dma, true);
    channel_config_set_write_increment(&c_dma, false);
    channel_config_set_dreq(&c_dma, i2c_get_dreq(i2c, true));
}

bool i2c_dma_is_busy(void) {
    return atomic_load_explicit(&is_transferring_data, memory_order_acquire);
}

void i2c_write_dma(
    i2c_inst_t *i2c,
    uint8_t addr_7bit,
    const uint8_t *data,
    uint32_t len,
    bool nostop
) {
    if (len == UINT32_C(0) || len > SIZE_I2C_TRANSFER_MAX || data == NULL) {
        return;
    }

    // dma動作中は終わるまで待機
    while (dma_channel_is_busy(dma_ch)) {
        tight_loop_contents();
    }
    // DMAが読み終わる前に、次のコマンドデータを書き込まないようにする
    __dmb();

    // I2Cのアドレスを格納し、割り込み処理をセット
    i2c_hw_t *hw;
    uint irq_num;
    if (i2c == i2c0) {
        hw = i2c0_hw;
        irq_num = I2C0_IRQ;
    } else if (i2c == i2c1) {
        hw = i2c1_hw;
        irq_num = I2C1_IRQ;
    } else {
        return; // 不正なI2Cを指定したらreturnする
    }

    // コマンドデータを作成
    for (uint32_t byte_ctr = UINT32_C(0); byte_ctr < len; byte_ctr++) {
        bool first = (byte_ctr == UINT32_C(0));
        bool last = (byte_ctr == len - UINT32_C(1));

        i2c_tx_cmd_data[byte_ctr] =
            bool_to_bit(first && i2c->restart_on_next) << I2C_IC_DATA_CMD_RESTART_LSB
            | bool_to_bit(last && !nostop) << I2C_IC_DATA_CMD_STOP_LSB | *data++;
    }

    // I2C無効化 → アドレス設定 → 有効化
    hw->enable = UINT32_C(0);
    hw->tar = addr_7bit; // 7bitアドレス（左にシフトしない）
    hw->enable = UINT32_C(1);

    atomic_store_explicit(&transferring_i2c_hw, hw, memory_order_relaxed);
    atomic_store_explicit(&is_transferring_data, true, memory_order_relaxed);
    // 割り込みを有効にする前に、割り込みが使うデータの書き込みを完了させる
    atomic_signal_fence(memory_order_seq_cst);
    // 送信FIFOはDMAがデータを入れるまで空なので、ここではTX_EMPTY割り込みを有効にしない
    hw->clr_stop_det; // 前回までの割り込みフラグをクリア
    hw->clr_tx_abrt;
    hw->intr_mask = I2C_IC_INTR_MASK_M_STOP_DET_BITS | I2C_IC_INTR_MASK_M_TX_ABRT_BITS;
    irq_set_exclusive_handler(irq_num, i2c_irq_handler);
    irq_set_enabled(irq_num, true);
    irq_set_priority(irq_num, UINT8_C(0));

    // DMAを開始する前に、コマンドデータの書き込みを完了させる
    __dmb();

    // DMAで先頭〜(n-2)バイト送信
    dma_channel_configure(
        dma_ch,
        &c_dma,
        &hw->data_cmd, // 書き込み先
        i2c_tx_cmd_data, // 読み込み元
        len,
        true // 即開始
    );
    if (nostop) {
        // STOPを送らないときは、送信FIFOが空になったことで完了を判定する
        hw->intr_mask |= I2C_IC_INTR_MASK_M_TX_EMPTY_BITS;
    }

    // nostop means we are now at the end of a *message* but not the end of a *transfer*
    i2c->restart_on_next = nostop;
}

static void i2c_irq_handler(void) {
    i2c_hw_t *hw = atomic_load_explicit(&transferring_i2c_hw, memory_order_relaxed);
    uint32_t status = hw->intr_stat;

    if (status & I2C_IC_INTR_STAT_R_TX_ABRT_BITS) {
        // クリアすると送信FIFOが使えるようになるので、残りのデータを送らないように先にDMAを止める
        dma_channel_abort(dma_ch);
        bool is_arbitration_lost = hw->tx_abrt_source & I2C_IC_TX_ABRT_SOURCE_ARB_LOST_BITS;
        hw->clr_tx_abrt;
        // 中止のときも自動でSTOPが送られるので、それを待つ(調停に負けたときは送られない)
        if (!is_arbitration_lost && !(status & I2C_IC_INTR_STAT_R_STOP_DET_BITS)) {
            hw->intr_mask = I2C_IC_INTR_MASK_M_STOP_DET_BITS;
            return;
        }
    } else if (!(status & I2C_IC_INTR_STAT_R_STOP_DET_BITS) && dma_channel_is_busy(dma_ch)) {
        // TX_EMPTYになっていても、DMAがすべてのデータを送るまでは完了ではない
        return;
    }
    hw->clr_stop_det; // STOP割り込みフラグをクリア

    // I2Cの割り込み処理の割付を解除
    hw->intr_mask = UINT32_C(0);

    if (hw == i2c0_hw) {
        irq_remove_handler(I2C0_IRQ, i2c_irq_handler);
        irq_set_enabled(I2C0_IRQ, false);
    } else if (hw == i2c1_hw) {
        irq_remove_handler(I2C1_IRQ, i2c_irq_handler);
        irq_set_enabled(I2C1_IRQ, false);
    }
    atomic_store_explicit(&is_transferring_data, false, memory_order_release);
}

// ---------------------- ring buffer ----------------------
void clear_i2c_ringbuffer(I2C_RINGBUFFER *ringbuffer) {
    uint32_t save = save_and_disable_interrupts();
    ringbuffer->write_point = UINT32_C(0);
    ringbuffer->read_point = UINT32_C(0);
    ringbuffer->size_using = UINT32_C(0);
    restore_interrupts(save);
}

uint32_t i2c_ringbuf_get_size_using(const I2C_RINGBUFFER *ringbuffer) {
    uint32_t save = save_and_disable_interrupts();
    uint32_t size_using = ringbuffer->size_using;
    restore_interrupts(save);
    return size_using;
}

// 空きがないときは、何も書き込まずにfalseを返す
bool i2c_ringbuf_write(const I2C_RB_DATA *input, I2C_RINGBUFFER *ringbuffer) {
    uint32_t save = save_and_disable_interrupts();
    bool has_space = ringbuffer->size_using < SIZE_I2C_RINGBUFFER;
    if (has_space) {
        ringbuffer->buffer[ringbuffer->write_point] = *input;
        ringbuffer->write_point++;
        if (ringbuffer->write_point >= SIZE_I2C_RINGBUFFER) {
            ringbuffer->write_point = UINT32_C(0);
        }
        ringbuffer->size_using++;
    }
    restore_interrupts(save);
    return has_space;
}

// データがないときは、何も読み出さずにfalseを返す
bool i2c_ringbuf_read(I2C_RB_DATA *output, I2C_RINGBUFFER *ringbuffer) {
    uint32_t save = save_and_disable_interrupts();
    bool has_data = ringbuffer->size_using > UINT32_C(0);
    if (has_data) {
        *output = ringbuffer->buffer[ringbuffer->read_point];
        ringbuffer->read_point++;
        if (ringbuffer->read_point >= SIZE_I2C_RINGBUFFER) {
            ringbuffer->read_point = UINT32_C(0);
        }
        ringbuffer->size_using--;
    }
    restore_interrupts(save);
    return has_data;
}

void i2c_ringbuf_set_data(
    i2c_inst_t *i2c,
    uint8_t addr_7bit,
    const uint8_t *data,
    uint32_t len,
    bool nostop,
    I2C_RB_DATA *output
) {
    if (len > SIZE_I2C_TRANSFER_MAX) {
        len = UINT32_C(0); // 長さ0のデータは送信されない
    }

    output->i2c = i2c;
    output->addr_7bit = addr_7bit;
    memcpy(output->data, data, len * sizeof(uint8_t));
    output->len = (uint8_t)len;
    output->nostop = nostop;
}

void i2c_dma_stop_and_clear(void) {
    // DMAを強制停止
    dma_channel_abort(dma_ch);

    // DMAステータスをリセット
    dma_hw->ints1 = (UINT32_C(1) << dma_ch);

    atomic_store_explicit(&is_transferring_data, false, memory_order_release);
}
