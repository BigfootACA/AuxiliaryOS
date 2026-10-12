/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef EFI_FIXTURE_EXCEPTION_OBSERVATION_H
#define EFI_FIXTURE_EXCEPTION_OBSERVATION_H

#define EXCEPTION_OBS_ESR 0
#define EXCEPTION_OBS_FAR 8
#define EXCEPTION_OBS_ELR 16
#define EXCEPTION_OBS_COUNT 24
#define EXCEPTION_VECTOR_HANDLER 16
#define EXCEPTION_VECTOR_BYTES 24

#ifndef _ASM_FILE
#include<stdint.h>
#include<stddef.h>

typedef struct exception_observation{
	uint64_t syndrome;
	uint64_t address;
	uint64_t pc;
	uint64_t count;
}exception_observation;

_Static_assert(offsetof(exception_observation,syndrome)==EXCEPTION_OBS_ESR,"exception ESR offset");
_Static_assert(offsetof(exception_observation,address)==EXCEPTION_OBS_FAR,"exception FAR offset");
_Static_assert(offsetof(exception_observation,pc)==EXCEPTION_OBS_ELR,"exception ELR offset");
_Static_assert(offsetof(exception_observation,count)==EXCEPTION_OBS_COUNT,"exception count offset");
extern volatile exception_observation efi_exception_observation;
extern void efi_exception_handler(void);
extern const uint8_t efi_exception_vector_template[EXCEPTION_VECTOR_BYTES];
#endif

#endif
