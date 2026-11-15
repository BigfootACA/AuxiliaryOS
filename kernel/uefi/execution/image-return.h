/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_IMAGE_RETURN_H
#define KERNEL_UEFI_IMAGE_RETURN_H

#include<stdbool.h>
#include<stdint.h>

typedef struct efi_image_return{
	uint64_t handle;
	uint64_t status;
	uint64_t size;
	uint64_t data;
}efi_image_return;

static inline efi_image_return efi_image_return_decode(const uint64_t*registers,bool explicit_exit){
	if(!explicit_exit)return (efi_image_return){.status=registers[0]};
	return (efi_image_return){
		.handle=registers[0],
		.status=registers[1],
		.size=registers[2],
		.data=registers[3],
	};
}

#endif
