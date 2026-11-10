/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_MMU_CLOCK_H
#define EFI_FIXTURE_MMU_CLOCK_H

#include<efi/efi_spec.h>

typedef struct efi_handoff_clock_probe{
	efi_time before;
	uint64_t physical_before;
	uint64_t physical_counter;
	uint64_t frequency;
}efi_handoff_clock_probe;

/* Start at physicalEL2 and verify atEL1 immediately before guest shutdown.
 * The new OS owner deliberately retains its changed virtual-counter offset. */
extern bool efi_handoff_clock_start(efi_runtime_services*services,efi_handoff_clock_probe*probe);
extern bool efi_handoff_clock_verify(efi_runtime_services*services,const efi_handoff_clock_probe*probe);

#endif
