/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef TUSB_CONFIG_H_
#define TUSB_CONFIG_H_

// CFG_TUSB_MCU、CFG_TUSB_OS、CFG_TUSB_DEBUGは、TinyUSBのCMakeのターゲットで定義される

#define CFG_TUD_ENABLED 1
#define CFG_TUD_MAX_SPEED OPT_MODE_FULL_SPEED
#define CFG_TUD_ENDPOINT0_SIZE 64

// 使っているインターフェース(0~1)とエンドポイント(0~2)に合わせる
#define CFG_TUD_INTERFACE_MAX 2
#define CFG_TUD_ENDPPOINT_MAX 3 // 綴りはTinyUSBに合わせている

// USB Audio Classはusb_device_control.cで実装するので、TinyUSBのクラスドライバは使わない
#define CFG_TUD_AUDIO 0

#endif /* TUSB_CONFIG_H_ */
