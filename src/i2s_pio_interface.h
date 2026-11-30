/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef I2S_PIO_INTERFACE_H_
#define I2S_PIO_INTERFACE_H_

#include <stdint.h>

#include <hardware/pio.h>

void I2S_16bit_program_init(
    PIO pio,
    uint32_t sm,
    uint32_t data_pin,
    uint32_t sideset_base,
    uint32_t freq,
    pio_sm_config *sm_config_out,
    uint32_t *offset_out
);
void I2S_32bit_program_init(
    PIO pio,
    uint32_t sm,
    uint32_t data_pin,
    uint32_t sideset_base,
    uint32_t freq,
    pio_sm_config *sm_config_out,
    uint32_t *offset_out
);
void I2S_32bit_inv_program_init(
    PIO pio,
    uint32_t sm,
    uint32_t data_pin,
    uint32_t sideset_base,
    uint32_t freq,
    pio_sm_config *sm_config_out,
    uint32_t *offset_out
);
void I2S_freq_init(PIO pio, uint32_t sm, pio_sm_config *sm_config, uint32_t offset);

#endif /* I2S_PIO_INTERFACE_H_ */
