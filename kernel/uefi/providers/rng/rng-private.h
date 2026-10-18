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
	bool published;
}efi_rng_state;

#endif
