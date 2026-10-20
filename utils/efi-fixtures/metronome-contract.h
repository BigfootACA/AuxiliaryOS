/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_METRONOME_FIXTURE_CONTRACT_H
#define EFI_METRONOME_FIXTURE_CONTRACT_H

#include<efi/efi_spec.h>
#include<efi/protocols/metronome_arch.h>

#define METRONOME_CONTROL_GUID {0x94b5fe91,0x2b12,0x4477,{0xa3,0x88,0x61,0x09,0x5d,0xd2,0x50,0x4d}}

typedef struct metronome_control{
	volatile uint32_t phase;
	uint64_t stall_average_us;
}metronome_control;

#endif
