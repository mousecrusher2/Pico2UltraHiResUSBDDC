/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef ESS_SPECIFIC_H_
#define ESS_SPECIFIC_H_

#include <stdbool.h>

// ESS DAC Kind
#define ESS_DAC_NONE 0
#define ES9010K2M 1
#define ES9038Q2M 2
#define ES9039Q2M 3
#define ES9038PRO 4
#define ES9039PRO 5

// ESS DAC Default ADDR
#define ADDR0_NONE 0x00U
#define ADDR0_ES9010K2M 0x90U
#define ADDR0_ES9038Q2M 0x90U
#define ADDR0_ES9039Q2M 0x90U
#define ADDR0_ES9039PRO 0x90U
#define ADDR1_ES9039PRO 0x92U

void ess_dac_i2c_setup(void);
void ess_dac_initialize(void);
void ess_dac_activate(void);

void ess_dac_volume(void);
bool get_ess_dac_mute(void);
void ess_dac_mute(void);
void ess_dac_unmute(void);

#endif
