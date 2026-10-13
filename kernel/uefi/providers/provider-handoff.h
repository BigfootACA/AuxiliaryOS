/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_HANDOFF_H
#define KERNEL_UEFI_PROVIDER_HANDOFF_H

#include"provider-private.h"

typedef struct efi_provider_handoff efi_provider_handoff;

typedef struct efi_provider_handoff_ops{
	int(*prepare)(efi_domain*domain,void*state,void**prepared);
	int(*drain)(efi_domain*domain,void*state,void*prepared);
	int(*rollback)(efi_domain*domain,void*state,void*prepared);
	int(*release)(efi_domain*domain,void*state,void*prepared);
	/* Only immutable prepared state is used after all ordinary tasks retire. */
	int(*commit)(efi_domain*domain,void*state,void*prepared);
}efi_provider_handoff_ops;

extern int efi_providers_handoff_prepare(efi_domain*domain,efi_provider_handoff**out);
extern int efi_providers_handoff_drain(efi_provider_handoff*handoff);
extern int efi_providers_handoff_rollback(efi_provider_handoff*handoff);
extern int efi_providers_handoff_release(efi_provider_handoff*handoff);
extern int efi_providers_handoff_commit(efi_provider_handoff*handoff);

#endif
