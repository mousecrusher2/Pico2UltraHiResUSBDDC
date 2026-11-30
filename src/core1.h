/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef CORE1_H_
#define CORE1_H_

_Noreturn void core1_main(void);

// Core0から、Core1の処理を止める・再開する
// 止めている間は、Core1が使うデータとクロックをCore0が書き換えてよい
// Core0のメインループからだけ呼ぶ(Core1の応答を待つため、割り込みからは呼べない)
void core1_pause(void);
void core1_resume(void);

#endif /* CORE1_H_ */
