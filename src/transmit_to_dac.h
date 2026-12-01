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

// 出力の開始と停止を判断し、最大で1ブロックをアップサンプリングしてDMAに渡す
// 続けて呼ぶ必要があるときはtrueを返す
// falseを返したときは、データが届くかDMAの割り込みが起きるまで呼ばなくてよい
bool transmit_to_dac_task(void);

// 出力をすぐに止める 次にデータが溜まると、出力を再開する
void stop_output(void);

// 出力中かどうか Core1だけが書き換える
extern atomic_bool enable_output;

// 出力開始時間 enable_outputがtrueになる前に書き込まれる
// 64bitのアトミック変数はロックフリーではないので、32bitで持つ
extern _Atomic uint32_t time_start_output_us;

#endif /* TRANSMIT_TO_DAC_H_ */
