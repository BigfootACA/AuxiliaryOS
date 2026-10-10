/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_UART_DEVICE_PATH_H
#define EFI_PROTOCOL_UART_DEVICE_PATH_H

#include<efi/protocols/device_path.h>

#define MESSAGING_DEVICE_PATH 0x03
#define MSG_UART_DP 0x0e

typedef struct cdecl_attr(packed) uart_device_path{
	efi_device_path_protocol header;
	uint32_t reserved;
	uint64_t baud_rate;
	uint8_t data_bits;
	uint8_t parity;
	uint8_t stop_bits;
}uart_device_path;

_Static_assert(sizeof(uart_device_path)==19,"UEFI UART device path ABI");

#endif
