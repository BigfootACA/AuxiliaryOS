/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_ATTACHMENT_H
#define KERNEL_UEFI_DOMAIN_ATTACHMENT_H

#include<kernel/firmware/efi-domain.h>
#include<list.h>

typedef enum efi_memory_change{
	/* New physical ownership has no older aliases to retire. */
	EFI_MEMORY_MAPPING_ADDED,
	/* Allocation/protection changed inside retained physical ownership. */
	EFI_MEMORY_MAPPING_UPDATED,
	/* Physical ownership is leaving the Runtime; release derived pins too. */
	EFI_MEMORY_MAPPING_REVOKED,
}efi_memory_change;

typedef struct efi_domain_attachment{
	list node;
	const void*key;
	void(*release)(struct efi_domain_attachment*attachment);
	/* domain->lock is held; do not acquire lifecycle_lock or mutate attachments. */
	void(*memory_changed)(struct efi_domain_attachment*attachment,efi_memory_change change);
	/* As above; these pages were handed out again and get new contents
	 * without passing through the guest. */
	void(*memory_reused)(struct efi_domain_attachment*attachment,uintn_t physical,size_t pages);
	unsigned pins;
}efi_domain_attachment;

/* The caller holds lifecycle_lock while looking up, installing, or using an
 * attachment. The domain owns its lifetime; release precedes region teardown. */
extern efi_domain_attachment*efi_domain_attachment_find(efi_domain*domain,const void*key);
extern efi_status efi_domain_attachment_install(efi_domain*domain,efi_domain_attachment*attachment);
extern efi_status efi_domain_attachment_pin(efi_domain*domain,efi_domain_attachment*attachment);
extern void efi_domain_attachment_unpin(efi_domain*domain,efi_domain_attachment*attachment);
extern void efi_domain_attachments_clear(efi_domain*domain);

#endif
