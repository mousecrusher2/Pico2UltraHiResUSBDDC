/*
 * Copyright (c) 2025 ArqAlice
 *
 * Released under the MIT license
 * https://opensource.org/licenses/mit-license.php
 */

#ifndef USB_AUDIO_PACKET_H_
#define USB_AUDIO_PACKET_H_

#include <stdint.h>

// 受信した音声データをbuffer_epに書き込む USBの割り込みから呼ぶ
void process_usb_audio_packet(const uint16_t *data, uint32_t byte_length);

#endif /* USB_AUDIO_PACKET_H_ */
