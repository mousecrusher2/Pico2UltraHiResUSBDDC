/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef I2S_DMA_H_
#define I2S_DMA_H_

#include <stdint.h>

#include <hardware/pio.h>

#include "common.h"

// PIOの送信FIFOに、固定長のブロックを途切れなく送るDMA
//
// データチャンネルがブロックをFIFOに送り、終わると制御チャンネルに連鎖する
// 制御チャンネルは、次のブロックのアドレスをデータチャンネルのREAD_ADDR_TRIGに書き込む
// 次のブロックがなければnullptrを書き込むので、データチャンネルは起動せずに止まる
//
// 次のブロックは、制御チャンネルが前のブロックを渡し終えたときの割り込みが決める
// 割り込みはi2s_dma_initを呼んだコアで動くので、以下の関数はすべて同じコアから呼ぶ

// 1ブロックの最大の長さ(ワード数)
static constexpr uint32_t SIZE_I2S_DMA_BLOCK =
    (UINT32_C(49) * UINT32_C(2) * CORE0_UP_RATIO_MAX * CORE1_UP_RATIO_MAX * CORE1_PROCESS_US
        / UINT32_C(1000))
    + UINT32_C(256);

void i2s_dma_init(PIO pio, uint32_t sm);

// ブロックの長さ(ワード数)を設定し、DMAが数えているFIFOの空きを合わせ直す
// 止まっている間に、FIFOをクリアしてから呼ぶ 長さは1以上SIZE_I2S_DMA_BLOCK以下にする
void i2s_dma_prepare(uint32_t block_len);

// データを書き込むブロックを返す 空きがないときはnullptrを返す
// 書き込んだ後に、i2s_dma_submit_blockを呼ぶ
[[nodiscard]] uint32_t *i2s_dma_get_free_block(void);
void i2s_dma_submit_block(void);

// 提出してから、まだ送り終えていないブロックの数
[[nodiscard]] uint32_t i2s_dma_get_pending(void);

// 提出したブロックの送信を始める 止まっている間に呼ぶ
void i2s_dma_start(void);

// 提出したブロックをすべて送り終えると、止まってfalseになる
// 止まった後に提出したブロックは、i2s_dma_startを呼ぶまで送られない
[[nodiscard]] bool i2s_dma_is_running(void);

// 送信を中止し、提出したブロックを捨てる
// ブロックの途中で止まるので、再び始める前に、FIFOをクリアしてi2s_dma_prepareを呼ぶ
void i2s_dma_abort(void);

#endif /* I2S_DMA_H_ */
