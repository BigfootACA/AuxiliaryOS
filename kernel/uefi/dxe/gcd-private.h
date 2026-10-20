/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DXE_GCD_PRIVATE_H
#define KERNEL_UEFI_DXE_GCD_PRIVATE_H

#include<efi/dxe_services.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>

#define EFI_GCD_RANGE_LIMIT 2048U

typedef struct efi_gcd_range{
	uint64_t base;
	uint64_t length;
	uint64_t capabilities;
	uint64_t attributes;
	unsigned type;
	uintn_t image;
	uintn_t device;
	bool firmware;
}efi_gcd_range;

typedef struct efi_gcd_map{
	efi_gcd_range*ranges;
	size_t count;
	uint64_t limit;
	bool io;
}efi_gcd_map;

typedef enum efi_gcd_change{
	EFI_GCD_ADD,
	EFI_GCD_ALLOCATE,
	EFI_GCD_FREE,
	EFI_GCD_REMOVE,
	EFI_GCD_ATTRIBUTES,
	EFI_GCD_CAPABILITIES,
}efi_gcd_change;

typedef efi_status(*efi_gcd_apply_attributes)(void*context,uint64_t base,uint64_t length,uint64_t attributes);

extern efi_status efi_gcd_map_create(efi_gcd_map*map,uint64_t limit,bool io);
extern void efi_gcd_map_free(efi_gcd_map*map);
extern const efi_gcd_range*efi_gcd_map_find(const efi_gcd_map*map,uint64_t address);
extern efi_status efi_gcd_map_change(
	efi_gcd_map*map,uint64_t base,uint64_t length,efi_gcd_change change,const efi_gcd_range*value,
	efi_gcd_apply_attributes apply,void*context
);
extern efi_status efi_gcd_map_allocate(
	efi_gcd_map*map,efi_gcd_alloc_type allocation,unsigned type,unsigned alignment,uint64_t length,
	uint64_t*address,uintn_t image,uintn_t device
);

#endif
