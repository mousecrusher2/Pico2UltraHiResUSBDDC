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

// PIOの送信FIFOに、リングバッファのデータを送り続けるDMA
//
// DMAはリングバッファを読み続け、末尾まで読むと先頭に戻る(DMAのリング機能)
// 転送数を数えないモードなので、i2s_dma_stopを呼ぶまで止まらない
// i2s_dma_updateが送り終えたところを0で埋めるので、データを書き足さなければ無音を送る
//
// 送り終えたところを0で埋める前にDMAが1周すると、古いデータをもう一度送る(ループする)
// これを防ぐため、送信中はi2s_dma_updateを、1周を送る時間より短い間隔で呼び続ける
// 遅れたときにループするのは次に呼ぶまでの間だけで、呼んだ後は正しい状態に戻る
//
// DMAの割り込みは使わない 以下の関数は、同時に呼ばないようにする
// 位置と長さは、LchとRchの2ワードを1つとするフレーム数で数える

// リングバッファの長さ(フレーム数) DMAのリング機能で折り返せる最大の32KBにする
static constexpr uint32_t I2S_DMA_RING_FRAMES = UINT32_C(4096);

void i2s_dma_init(PIO pio, uint32_t sm);

// リングバッファを無音にして、読む位置と書き込む位置を先頭に戻す
// 止まっている間に、PIOのFIFOをクリアしてから呼ぶ
void i2s_dma_prepare(void);

// 送信を始める i2s_dma_prepareの後に呼ぶ
void i2s_dma_start(void);

// 送信を止める フレームの途中で止まるので、再び始める前にi2s_dma_prepareを呼ぶ
void i2s_dma_stop(void);

// DMAが読み終えた位置まで読む位置を進め、読み終えたフレームを0で埋める
// 書き込んだフレームをすべて読み終えていれば、書き込む位置も読む位置まで進める
void i2s_dma_update(void);

// 書き込める空きのフレーム数
[[nodiscard]] uint32_t i2s_dma_get_free(void);

// 書き込んでから、まだDMAが読み終えていないフレーム数
[[nodiscard]] uint32_t i2s_dma_get_pending(void);

// LchとRchを交互に並べたデータを書き込む 長さはi2s_dma_get_freeの値以下にする
void i2s_dma_write(const uint32_t *data, uint32_t length);

#endif /* I2S_DMA_H_ */
