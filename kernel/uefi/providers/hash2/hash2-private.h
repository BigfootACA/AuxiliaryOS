/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_HASH2_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_HASH2_PRIVATE_H

#include"../provider-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/crypt/hash.h>
#include<efi/protocols/hash2.h>

typedef enum efi_hash2_method{
	EFI_HASH2_CREATE_CHILD,
	EFI_HASH2_DESTROY_CHILD,
	EFI_HASH2_GET_SIZE,
	EFI_HASH2_HASH,
	EFI_HASH2_INIT,
	EFI_HASH2_UPDATE,
	EFI_HASH2_FINAL,
	EFI_HASH2_METHOD_COUNT,
}efi_hash2_method;

typedef enum efi_hash2_phase{
	EFI_HASH2_IDLE,
	EFI_HASH2_INITIALIZED,
	EFI_HASH2_UPDATED,
}efi_hash2_phase;

typedef struct efi_hash2_child{
	list node;
	uintn_t backing;
	uintn_t handle;
	crypto_hash*hash;
	crypto_algorithm algorithm;
	efi_hash2_phase phase;
}efi_hash2_child;

typedef struct efi_hash2_state{
	uintn_t stubs;
	uintn_t backing;
	uintn_t handle;
	list*children;
}efi_hash2_state;

extern efi_status efi_hash2_create_child(efi_domain*domain,efi_hash2_state*state,uint64_t address);
extern efi_status efi_hash2_destroy_child(efi_domain*domain,efi_hash2_state*state,uint64_t handle);
extern void efi_hash2_clear_children(
	efi_domain*domain,efi_hash2_state*state,uintn_t*guards,size_t guard_limit,
	size_t*guard_count,bool*guard_overflow
);
extern efi_status efi_hash2_service(efi_domain*domain,efi_hash2_child*child,efi_hash2_method method,const uint64_t*args);

#endif
