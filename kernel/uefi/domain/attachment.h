/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_ATTACHMENT_H
#define KERNEL_UEFI_DOMAIN_ATTACHMENT_H

#include<kernel/firmware/efi-domain.h>
#include<list.h>

typedef struct efi_domain_attachment{
	list node;
	const void*key;
	void(*release)(struct efi_domain_attachment*attachment);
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
