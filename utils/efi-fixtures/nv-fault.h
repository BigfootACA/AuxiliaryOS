/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef EFI_FIXTURE_NV_FAULT_H
#define EFI_FIXTURE_NV_FAULT_H

#define NV_FAULT_COUNT 0
#define NV_FAULT_ESR 8
#define NV_FAULT_FAR 24
#define NV_FAULT_SPSR 40
#define NV_FAULT_ELR 56
#define NV_FAULT_STACK 72
#define NV_FAULT_LEVEL 8

#ifndef _ASM_FILE
#include<stdint.h>
#include<stddef.h>
typedef struct nv_fault_observation{
	uint64_t count,esr[2],far[2],spsr[2],elr[2],stack[2];
}nv_fault_observation;
static_assert(offsetof(nv_fault_observation,stack)==NV_FAULT_STACK,"NV fault stack layout");
static_assert(offsetof(nv_fault_observation,elr)==NV_FAULT_ELR,"NV fault return layout");
extern nv_fault_observation nv_observation;
extern void efi_nv_fault_roundtrip(uint64_t stack);
extern char efi_nv_vectors[],efi_nv_fault_h[],efi_nv_fault_t[];
#endif
#endif
