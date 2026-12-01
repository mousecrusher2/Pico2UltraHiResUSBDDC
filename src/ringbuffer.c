/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#include "ringbuffer.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <hardware/sync.h>
#include <pico.h>

int32_t __not_in_flash_func(get_size_using)(const RINGBUFFER *ringbuffer) {
    // read_countを先に読むので、write_countを追い越していることはない
    uint32_t read_count = atomic_load_explicit(&ringbuffer->read_count, memory_order_acquire);
    uint32_t write_count = atomic_load_explicit(&ringbuffer->write_count, memory_order_acquire);
    return (int32_t)(write_count - read_count);
}

int32_t __not_in_flash_func(get_size_remain)(const RINGBUFFER *ringbuffer) {
    return (int32_t)ringbuffer->size_buffer - get_size_using(ringbuffer);
}

void clear_ringbuffer(RINGBUFFER *ringbuffer) {
    uint32_t write_count = atomic_load_explicit(&ringbuffer->write_count, memory_order_acquire);
    atomic_store_explicit(&ringbuffer->read_count, write_count, memory_order_release);
}

bool __not_in_flash_func(ringbuf_read_array)(
    float *output_L,
    float *output_R,
    uint32_t size,
    RINGBUFFER *ringbuffer
) {
    uint32_t read_count = atomic_load_explicit(&ringbuffer->read_count, memory_order_relaxed);
    uint32_t write_count = atomic_load_explicit(&ringbuffer->write_count, memory_order_acquire);
    if (write_count - read_count < size) {
        return false;
    }

    uint32_t read_point = read_count & (ringbuffer->size_buffer - UINT32_C(1));
    uint32_t size_to_end = ringbuffer->size_buffer - read_point;
    uint32_t size1 = size < size_to_end ? size : size_to_end;
    uint32_t size2 = size - size1;

    memcpy(output_L, ringbuffer->buffer_L + read_point, sizeof(float) * size1);
    memcpy(output_R, ringbuffer->buffer_R + read_point, sizeof(float) * size1);
    if (size2 > UINT32_C(0)) {
        memcpy(output_L + size1, ringbuffer->buffer_L, sizeof(float) * size2);
        memcpy(output_R + size1, ringbuffer->buffer_R, sizeof(float) * size2);
    }

    // 読み出しが終わってから、書き込み側に領域を渡す
    atomic_store_explicit(&ringbuffer->read_count, read_count + size, memory_order_release);
    return true;
}

bool __not_in_flash_func(ringbuf_write_array)(
    const float *input_L,
    const float *input_R,
    uint32_t size,
    RINGBUFFER *ringbuffer
) {
    uint32_t write_count = atomic_load_explicit(&ringbuffer->write_count, memory_order_relaxed);
    uint32_t read_count = atomic_load_explicit(&ringbuffer->read_count, memory_order_acquire);
    if (ringbuffer->size_buffer - (write_count - read_count) < size) {
        return false;
    }

    uint32_t write_point = write_count & (ringbuffer->size_buffer - UINT32_C(1));
    uint32_t size_to_end = ringbuffer->size_buffer - write_point;
    uint32_t size1 = size < size_to_end ? size : size_to_end;
    uint32_t size2 = size - size1;

    memcpy(ringbuffer->buffer_L + write_point, input_L, sizeof(float) * size1);
    memcpy(ringbuffer->buffer_R + write_point, input_R, sizeof(float) * size1);
    if (size2 > UINT32_C(0)) {
        memcpy(ringbuffer->buffer_L, input_L + size1, sizeof(float) * size2);
        memcpy(ringbuffer->buffer_R, input_R + size1, sizeof(float) * size2);
    }

    // 書き込みが終わってから、読み出し側に領域を渡す
    atomic_store_explicit(&ringbuffer->write_count, write_count + size, memory_order_release);
    // 読み出し側のコアがイベントを待っていれば起こす
    if (ringbuffer->is_reader_waiting_event) {
        __dsb();
        __sev();
    }
    return true;
}
