/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef USB_DEVICE_CONTROL_H_
#define USB_DEVICE_CONTROL_H_

void usb_sound_card_init(void);

// ホストからの要求を処理する Core0のメインループから繰り返し呼ぶ
void usb_sound_card_task(void);

#endif /* USB_DEVICE_CONTROL_H_ */
