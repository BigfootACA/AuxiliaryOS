/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_TIMER_ARCH_H
#define EFI_PROTOCOL_TIMER_ARCH_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_TIMER_ARCH_PROTOCOL_GUID {0x26baccb3,0x6f42,0x11d4,{0xbc,0xe7,0x00,0x80,0xc7,0x3c,0x88,0x81}}

typedef struct efi_timer_arch_protocol efi_timer_arch_protocol;
typedef void(efiapi*efi_timer_arch_notify)(uint64_t elapsed);
typedef efi_status(efiapi*efi_timer_arch_register_handler)(efi_timer_arch_protocol*protocol,efi_timer_arch_notify handler);
typedef efi_status(efiapi*efi_timer_arch_set_period)(efi_timer_arch_protocol*protocol,uint64_t period);
typedef efi_status(efiapi*efi_timer_arch_get_period)(efi_timer_arch_protocol*protocol,uint64_t*period);
typedef efi_status(efiapi*efi_timer_arch_soft_interrupt)(efi_timer_arch_protocol*protocol);

struct efi_timer_arch_protocol{
	efi_timer_arch_register_handler register_handler;
	efi_timer_arch_set_period set_timer_period;
	efi_timer_arch_get_period get_timer_period;
	efi_timer_arch_soft_interrupt generate_soft_interrupt;
};

static_assert(sizeof(efi_timer_arch_protocol)==4*sizeof(void*),"PI Timer architectural ABI");
extern const efi_guid gEfiTimerArchProtocolGuid;

#endif
