/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef _NONBLOCKING_I2C_H_
#define _NONBLOCKING_I2C_H_

#include <stdbool.h>
#include <stddef.h>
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

typedef struct RB_I2C {
    volatile uint16_t size_buffer;
    volatile uint16_t write_point;
    volatile uint16_t read_point;
    volatile int16_t size_using;
    I2C_RB_DATA *buffer;
} I2C_RINGBUFFER;

// main.c
extern I2C_RINGBUFFER i2c_ringbuffer0;

void i2c_dma_initialize(i2c_inst_t *i2c);
bool i2c_dma_is_busy(void);
void i2c_write_dma(
    i2c_inst_t *i2c,
    uint8_t addr_7bit,
    const uint8_t *data,
    size_t len,
    bool nostop
);

int16_t initialize_i2c_ringbuffer(uint16_t size, I2C_RINGBUFFER *ringbuffer);
void clear_i2c_ringbuffer(I2C_RINGBUFFER *ringbuffer);
bool i2c_ringbuf_is_full(I2C_RINGBUFFER *ringbuffer);
int64_t i2c_ringbuf_get_size_using(I2C_RINGBUFFER *ringbuffer);
int64_t i2c_ringbuf_get_size_remain(I2C_RINGBUFFER *ringbuffer);
uint32_t i2c_ringbuf_get_read_point(I2C_RINGBUFFER *ringbuffer);
uint32_t i2c_ringbuf_get_write_point(I2C_RINGBUFFER *ringbuffer);
int16_t i2c_ringbuf_write(I2C_RB_DATA *input, I2C_RINGBUFFER *ringbuffer);
int16_t i2c_ringbuf_read(I2C_RB_DATA *output, I2C_RINGBUFFER *ringbuffer);
void i2c_ringbuf_set_data(
    i2c_inst_t *i2c,
    uint8_t addr_7bit,
    const uint8_t *data,
    size_t len,
    bool nostop,
    I2C_RB_DATA *output
);
void i2c_dma_stop_and_clear(void);

#endif
