/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_PRIVATE_H

#include"../domain/domain-private.h"
#include<kernel/core/initdata.h>

typedef enum efi_provider_type{
	EFI_PROVIDER_FILESYSTEM,
	EFI_PROVIDER_COUNT,
}efi_provider_type;

struct file;

typedef struct efi_provider_ops{
	efi_provider_type type;
	int(*create)(efi_domain*domain,void**state);
	int(*refresh)(efi_domain*domain,void*state);
	void(*destroy)(efi_domain*domain,void*state);
	efi_status(*invoke)(efi_domain*domain,void*state,unsigned method,const uint64_t*args);
	efi_status(*image_source)(
		efi_domain*domain,void*state,const void*path,size_t size,bool read,void**data,size_t*length,uintn_t*device,size_t*matched
	);
	efi_status(*file_path)(efi_domain*domain,void*state,struct file*f,void**path,size_t*size,uintn_t*device,size_t*matched);
}efi_provider_ops;

#define REGISTER_EFI_PROVIDER(_provider) INITDATA(efi_provider_##_provider,INITDATA_EFI_PROVIDER,&(_provider))
#define EFI_PROVIDER_STUB_SIZE 32U

extern int efi_providers_refresh(efi_domain*domain);
extern void efi_providers_clear(efi_domain*domain);
extern efi_status efi_provider_invoke(efi_domain*domain,uint64_t type,uint64_t method,const uint64_t*args);
extern efi_status efi_provider_stubs_create(efi_domain*domain,efi_provider_type type,unsigned methods,uintn_t*address);
extern void*efi_provider_state(efi_domain*domain,efi_provider_type type);
extern efi_status efi_provider_image_source(
	efi_domain*domain,const void*path,size_t size,bool read,void**data,size_t*length,uintn_t*device,size_t*matched
);
extern efi_status efi_provider_file_path(efi_domain*domain,struct file*f,void**path,size_t*size,uintn_t*device,size_t*matched);

#endif
