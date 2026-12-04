/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef TRANSMIT_TO_DAC_H_
#define TRANSMIT_TO_DAC_H_

#include <stdatomic.h>
#include <stdint.h>

// 以下の関数は、Core1からだけ呼ぶ
// 出力中は、init_i2s_interfaceを呼んだCore1のタイマー割り込みが、届いたデータをDMAに渡す
void init_i2s_interface(void);

// データが溜まっていれば、出力を始める 出力中は何もしない
// 出力は、届いたデータをすべて送り終えると止まる
// データが届くまで、次に呼ばなくてよい
void transmit_to_dac_task(void);

// 出力をすぐに止める 次にデータが溜まると、出力を再開する
void stop_output(void);

// 出力中かどうか Core1だけが書き換える
extern atomic_bool enable_output;

// 出力開始時間 enable_outputがtrueになる前に書き込まれる
// 64bitのアトミック変数はロックフリーではないので、32bitで持つ
extern _Atomic uint32_t time_start_output_us;

#endif /* TRANSMIT_TO_DAC_H_ */
