/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef NONBLOCKING_I2C_H_
#define NONBLOCKING_I2C_H_

#include <stdint.h>

#include <hardware/i2c.h>

#include "common.h"

typedef struct I2C_RB_DATA {
    i2c_inst_t *i2c;
    uint8_t addr_7bit;
    uint8_t data[SIZE_I2C_TRANSFER_MAX];
    uint8_t len;
    bool nostop;
} I2C_RB_DATA;

// Core0のメインループだけが読み書きする
typedef struct RB_I2C {
    uint32_t write_point;
    uint32_t read_point;
    uint32_t size_using;
    I2C_RB_DATA buffer[SIZE_I2C_RINGBUFFER];
} I2C_RINGBUFFER;

// main.c
extern I2C_RINGBUFFER i2c_ringbuffer0;

void i2c_dma_initialize(i2c_inst_t *i2c);
[[nodiscard]] bool i2c_dma_is_busy(void);
void i2c_write_dma(
    i2c_inst_t *i2c,
    uint8_t addr_7bit,
    const uint8_t *data,
    uint32_t len,
    bool nostop
);

void clear_i2c_ringbuffer(I2C_RINGBUFFER *ringbuffer);
[[nodiscard]] uint32_t i2c_ringbuf_get_size_using(const I2C_RINGBUFFER *ringbuffer);
bool i2c_ringbuf_write(const I2C_RB_DATA *input, I2C_RINGBUFFER *ringbuffer);
[[nodiscard]] bool i2c_ringbuf_read(I2C_RB_DATA *output, I2C_RINGBUFFER *ringbuffer);
void i2c_ringbuf_set_data(
    i2c_inst_t *i2c,
    uint8_t addr_7bit,
    const uint8_t *data,
    uint32_t len,
    bool nostop,
    I2C_RB_DATA *output
);
void i2c_dma_stop_and_clear(void);

#endif /* NONBLOCKING_I2C_H_ */
