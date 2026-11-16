/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_RNG_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_RNG_PRIVATE_H

#include"../provider-private.h"
#include<efi/protocols/rng.h>

typedef enum efi_rng_method{
	EFI_RNG_GET_INFO,
	EFI_RNG_GET_RNG,
	EFI_RNG_METHOD_COUNT,
}efi_rng_method;

typedef struct efi_rng_state{
	uintn_t stubs;
	uintn_t backing;
	uintn_t handle;
	void *drbg;
	bool raw;
	bool ctr;
	bool rndr;
	bool configured;
	bool published;
}efi_rng_state;

extern int efi_rng_drbg_generate(void **state, void *buffer, size_t length);
extern void efi_rng_drbg_free(void *state);
extern bool efi_rng_rndr_available(void);
extern int efi_rng_rndr_read(void *buffer, size_t length);
#ifdef CONFIG_FULL_SELFTEST
extern bool efi_rng_drbg_known_answer(void);
#endif

#endif
