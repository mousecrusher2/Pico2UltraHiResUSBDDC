/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef ESS_SPECIFIC_H_
#define ESS_SPECIFIC_H_

#include <stdbool.h>
#include <stdint.h>

// ESS DAC Kind
#define ESS_DAC_NONE UINT8_C(0)
#define ES9010K2M UINT8_C(1)
#define ES9038Q2M UINT8_C(2)
#define ES9039Q2M UINT8_C(3)
#define ES9038PRO UINT8_C(4)
#define ES9039PRO UINT8_C(5)

// ESS DAC Default ADDR
#define ADDR0_NONE UINT32_C(0x00)
#define ADDR0_ES9010K2M UINT32_C(0x90)
#define ADDR0_ES9038Q2M UINT32_C(0x90)
#define ADDR0_ES9039Q2M UINT32_C(0x90)
#define ADDR0_ES9039PRO UINT32_C(0x90)
#define ADDR1_ES9039PRO UINT32_C(0x92)

void ess_dac_i2c_setup(void);
void ess_dac_initialize(void);
void ess_dac_activate(void);

void ess_dac_volume(void);
bool get_ess_dac_mute(void);
void ess_dac_mute(void);
void ess_dac_unmute(void);

#endif
