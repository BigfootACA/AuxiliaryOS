/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"kexec-private.h"
#include<reference/arm64-image.h>

#define ARM64_PHYSICAL_LIMIT (UINT64_C(1)<<48)

int kexec_arm64_image_target(const void*bytes,size_t file_size,uint64_t address,uint64_t dtb,kexec_target*target,size_t*size){
	if(!bytes||file_size<sizeof(arm64_image_header)||!target||!size)return EINVAL;
	arm64_image_header header;
	memcpy(&header,bytes,sizeof(header));
	if(header.magic!=ARM64_IMAGE_MAGIC)return ENOEXEC;
	if(header.flags&ARM64_IMAGE_BIG_ENDIAN)return ENOTSUP;
	if(header.flags&~(uint64_t)(ARM64_IMAGE_BIG_ENDIAN|ARM64_IMAGE_PAGE_SIZE|ARM64_IMAGE_ANY_PHYSICAL_BASE))return ENOEXEC;
	for(size_t i=0;i<ARRAY_SIZE(header.reserved);i++)if(header.reserved[i])return ENOEXEC;
	/* Legacy size-zero images do not provide a provable retained BSS extent. */
	if(!header.image_size)return ENOTSUP;
	if(header.image_size<file_size||header.image_size>SIZE_MAX||!kexec_range_valid(address,header.image_size))return ENOEXEC;
	if(address<header.text_offset||(address-header.text_offset)%ARM64_IMAGE_PLACEMENT)return EINVAL;
	if(address>=ARM64_PHYSICAL_LIMIT||header.image_size>ARM64_PHYSICAL_LIMIT-address)return EINVAL;
	if(!dtb||dtb%8||!kexec_range_valid(dtb,40))return EINVAL;
	kexec_target result={.kind=KEXEC_ENTRY_ARM64_IMAGE,.level=KEXEC_LEVEL_EL1,.pc=address};
	result.registers[0]=dtb;
	*target=result;
	*size=header.image_size;
	return 0;
}
