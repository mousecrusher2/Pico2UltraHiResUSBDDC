/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef RINGBUFFER_H_
#define RINGBUFFER_H_

#include <stdatomic.h>
#include <stdint.h>

// 書き込み側と読み出し側が1つずつ(割り込みとメインループ、またはCore0とCore1)のリングバッファ
// LchとRchは1組のカウンタを共有するので、ずれることはない
typedef struct {
    float *buffer_L;
    float *buffer_R;
    uint32_t size_buffer; // 2のべき乗
    bool is_reader_waiting_event; // 読み出し側が別のコアで、イベントを待つ(WFE)ならtrue
    // 書き込んだ数と読み出した数 一周しても差は正しいので、0に戻さない
    _Atomic uint32_t write_count; // 書き込み側だけが書き換える
    _Atomic uint32_t read_count; // 読み出し側だけが書き換える
} RINGBUFFER;

[[nodiscard]] int32_t get_size_using(const RINGBUFFER *ringbuffer);
[[nodiscard]] int32_t get_size_remain(const RINGBUFFER *ringbuffer);

// 溜まっているデータを捨てる 読み出し側からだけ呼ぶ
void clear_ringbuffer(RINGBUFFER *ringbuffer);

// データが足りないときは、何も読み出さずにfalseを返す 読み出し側からだけ呼ぶ
[[nodiscard]] bool
ringbuf_read_array(float *output_L, float *output_R, uint32_t size, RINGBUFFER *ringbuffer);

// 空きが足りないときは、何も書き込まずにfalseを返す 書き込み側からだけ呼ぶ
bool ringbuf_write_array(
    const float *input_L,
    const float *input_R,
    uint32_t size,
    RINGBUFFER *ringbuffer
);

#endif /* RINGBUFFER_H_ */
