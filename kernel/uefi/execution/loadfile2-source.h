/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_EXECUTION_LOADFILE2_SOURCE_H
#define KERNEL_UEFI_EXECUTION_LOADFILE2_SOURCE_H

#include"execution-private.h"

typedef struct efi_initrd_source{
	list node;
	task*owner;
	void**chunks;
	size_t count;
	size_t size;
	bool attached;
}efi_initrd_source;

extern int efi_initrd_prepare(efi_initrd_source*source,struct file*file);
extern void efi_initrd_attach(efi_domain*domain,efi_initrd_source*source,task*owner);
extern void efi_initrd_release(efi_domain*domain,efi_initrd_source*source);
extern uintn_t efi_initrd_excluded_handle(efi_domain*domain,task*owner);
extern efi_status efi_initrd_read(efi_domain*domain,task*owner,uintn_t size,uintn_t buffer);

#endif
