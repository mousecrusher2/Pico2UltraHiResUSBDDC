/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef ESS_SPECIFIC_H_
#define ESS_SPECIFIC_H_

#include <stdint.h>

// ESS DAC Kind
typedef enum : uint8_t {
    ESS_DAC_NONE = 0,
    ES9010K2M = 1,
    ES9038Q2M = 2,
    ES9039Q2M = 3,
    ES9038PRO = 4,
    ES9039PRO = 5,
} ESS_DAC_KIND;

// ESS DAC Default ADDR
static constexpr uint32_t ADDR0_NONE = UINT32_C(0x00);
static constexpr uint32_t ADDR0_ES9010K2M = UINT32_C(0x90);
static constexpr uint32_t ADDR0_ES9038Q2M = UINT32_C(0x90);
static constexpr uint32_t ADDR0_ES9039Q2M = UINT32_C(0x90);
static constexpr uint32_t ADDR0_ES9039PRO = UINT32_C(0x90);
static constexpr uint32_t ADDR1_ES9039PRO = UINT32_C(0x92);

void ess_dac_i2c_setup(void);
void ess_dac_initialize(void);
void ess_dac_activate(void);

void ess_dac_volume(void);
[[nodiscard]] bool get_ess_dac_mute(void);
void ess_dac_mute(void);
void ess_dac_unmute(void);

#endif
