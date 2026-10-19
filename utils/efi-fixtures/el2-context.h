/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef UTILS_EFI_EL2_CONTEXT_H
#define UTILS_EFI_EL2_CONTEXT_H

#define EL2_CONTEXT_HVC_STEP 0x27
#define EL2_CONTEXT_HVC_FINISH 0x28
#define EL2_CONTEXT_HVC_EC 0x16
#define EL2_CONTEXT_MODE_EL1H 5
#define EL2_CONTEXT_MODE_EL2H 9
#define EL2_CONTEXT_CALLS 16
#define EL2_CONTEXT_COUNT_OFFSET 0
#define EL2_CONTEXT_LEVEL_OFFSET 8
#define EL2_CONTEXT_TPIDR_OFFSET 16
#define EL2_CONTEXT_FAILED_OFFSET 24
#define EL2_CONTEXT_RETURN_OFFSET 32
#define EL2_CONTEXT_DFR0_LOW_OFFSET 40
#define EL2_CONTEXT_DFR0_HIGH_OFFSET 48
#define EL2_CONTEXT_VECTOR_HANDLER_OFFSET 16

#ifndef _ASM_FILE
#include<stdint.h>
#include<stddef.h>

typedef enum el2_context_level{
	EL2_CONTEXT_LEVEL_EL1=4,
	EL2_CONTEXT_LEVEL_EL2=8,
}el2_context_level;

typedef struct el2_context_observation{
	uint64_t count;
	uint64_t level;
	uint64_t tpidr;
	uint64_t failed;
	uint64_t return_address;
	uint64_t dfr0_low;
	uint64_t dfr0_high;
}el2_context_observation;

static_assert(offsetof(el2_context_observation,count)==EL2_CONTEXT_COUNT_OFFSET,"EL2 context count ABI");
static_assert(offsetof(el2_context_observation,return_address)==EL2_CONTEXT_RETURN_OFFSET,"EL2 context return ABI");
static_assert(offsetof(el2_context_observation,dfr0_low)==EL2_CONTEXT_DFR0_LOW_OFFSET,"EL1 debug identity ABI");
static_assert(offsetof(el2_context_observation,dfr0_high)==EL2_CONTEXT_DFR0_HIGH_OFFSET,"EL2 debug identity ABI");
extern el2_context_observation efi_el2_observation;
extern void efi_el2_context_enter(void);
extern const uint8_t efi_el2_vector_template[],efi_el2_vector_template_end[];
extern void efi_el2_context_handler(void);
extern void efi_el2_context_service(void);
#endif
#endif
