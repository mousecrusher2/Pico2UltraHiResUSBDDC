/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef TRANSMIT_TO_DAC_H_
#define TRANSMIT_TO_DAC_H_

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

// 以下の関数は、Core1からだけ呼ぶ
void init_i2s_interface(void);
void reset_i2s_freq(void);
void dma_tx_start(void);
void stop_output(void);

// Low-power idle support: shared output-running flag + quiesced predicate.
// enable_output is written by Core1 (dma_tx_start) and read by Core0 (depop timing).
extern atomic_bool enable_output;

// 出力開始時間 enable_outputがtrueになる前に書き込まれる
// 64bitのアトミック変数はロックフリーではないので、32bitで持つ
extern _Atomic uint32_t time_start_output_us;

// Returns true when output is fully stopped (no frame enabled and no DMA in flight).
// Used by Core1 to decide it is safe to enter WFI.
bool dma_tx_is_quiesced(void);

// Returns true when playback is running but there is nothing to submit right now
// (TX ring already full). Core1 may briefly WFI (poll ~CORE1_WFI_PLAY_US) instead
// of busy-waiting; a chunk is guaranteed to complete within CORE1_PROCESS_US, so
// re-arming within 250us cannot cause an underrun.
bool dma_tx_no_submit_pending(void);

#endif /* TRANSMIT_TO_DAC_H_ */
