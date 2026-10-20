/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_PROTOCOL_METRONOME_ARCH_H
#define EFI_PROTOCOL_METRONOME_ARCH_H

#include<efi/efi_types.h>
#include<efi/efi_status.h>

#define EFI_METRONOME_ARCH_PROTOCOL_GUID {0x26baccb2,0x6f42,0x11d4,{0xbc,0xe7,0x00,0x80,0xc7,0x3c,0x88,0x81}}

typedef struct efi_metronome_arch_protocol efi_metronome_arch_protocol;
typedef efi_status(efiapi*efi_metronome_wait_for_tick)(efi_metronome_arch_protocol*protocol,uint32_t ticks);

struct efi_metronome_arch_protocol{
	efi_metronome_wait_for_tick wait_for_tick;
	uint32_t tick_period;
};

static_assert(offsetof(efi_metronome_arch_protocol,tick_period)==sizeof(void*),"PI Metronome period ABI");
extern const efi_guid gEfiMetronomeArchProtocolGuid;

#endif
