/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DXE_FIRMWARE_PRIVATE_H
#define KERNEL_UEFI_DXE_FIRMWARE_PRIVATE_H

#include<efi/pi_firmware.h>
#include<efi/efi_status.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<kernel/mm/fault.h>

#define EFI_FV_BYTES_LIMIT (64U*1024U*1024U)
#define EFI_FV_FILE_LIMIT 4096U
#define EFI_FV_SECTION_DEPTH 16U
#define EFI_FV_SECTION_LIMIT 65536U
#define EFI_DEP_BYTES_LIMIT (64U*1024U)
#define EFI_DEP_STACK_LIMIT 4096U

typedef struct efi_fv_file{
	efi_guid name;
	size_t offset;
	size_t size;
	uint32_t attributes;
	uint8_t type;
	efi_ffs_file_state state;
	bool updated;
}efi_fv_file;

typedef struct efi_fv_view{
	uint8_t*bytes;
	size_t size;
	size_t files_offset;
	uint32_t attributes;
	efi_guid name;
	bool named;
	bool ffs3;
	efi_fv_file*files;
	size_t count;
}efi_fv_view;

typedef struct efi_fv_section{
	void*data;
	size_t size;
	uint32_t authentication;
}efi_fv_section;

/* Outputs default to malloc ownership. A release callback can instead retain
 * immutable extraction-cache bytes across a suspended/replayed section walk. */
typedef struct efi_fv_extract_ops{
	efi_status(*decompress)(void*context,const void*data,size_t size,size_t expected,void**out,size_t*length);
	efi_status(*guided)(void*context,const efi_guid*guid,const void*section,size_t size,void**out,size_t*length,uint32_t*authentication);
	void(*release)(void*context,void*data);
}efi_fv_extract_ops;

typedef enum efi_dependency_kind{
	EFI_DEPENDENCY_BOOLEAN,
	EFI_DEPENDENCY_BEFORE,
	EFI_DEPENDENCY_AFTER,
}efi_dependency_kind;

typedef struct efi_dxe_dependency{
	uint8_t*bytes;
	size_t size;
	size_t stack;
	efi_dependency_kind kind;
	efi_guid target;
	bool requested;
}efi_dxe_dependency;

typedef efi_status(*efi_dependency_lookup)(void*context,const efi_guid*guid,bool*present);

extern efi_status efi_fv_view_create(const void*bytes,size_t size,efi_fv_view*view);
extern void efi_fv_view_free(efi_fv_view*view);
extern const efi_fv_file*efi_fv_file_find(const efi_fv_view*view,const efi_guid*name);
extern efi_status efi_fv_section_find(
	const efi_fv_view*view,const efi_fv_file*file,efi_section_type type,size_t instance,
	const efi_fv_extract_ops*ops,void*context,efi_fv_section*section
);
extern void efi_fv_section_free(efi_fv_section*section);
extern efi_status efi_dxe_dependency_create(const void*bytes,size_t size,efi_dxe_dependency*dependency);
extern void efi_dxe_dependency_free(efi_dxe_dependency*dependency);
extern efi_status efi_dxe_dependency_evaluate(
	const efi_dxe_dependency*dependency,efi_dependency_lookup lookup,void*context,bool scheduled,bool*ready
);

static inline size_t efi_fv_size24(const uint8_t*bytes){
	return (size_t)bytes[0]|(size_t)bytes[1]<<8|(size_t)bytes[2]<<16;
}

#endif
