/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_HANDOFF_H
#define KERNEL_UEFI_PROVIDER_HANDOFF_H

#include"provider-private.h"

#define EFI_PROVIDER_HANDOFF_TIMEOUT_MS 1000U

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
/* Zero keeps the unbounded wait for callers outside the boot-exit path. */
extern int efi_providers_handoff_prepare_timeout(
	efi_domain*domain,uint64_t timeout_ms,efi_provider_handoff**out
);
extern int efi_providers_handoff_drain(efi_provider_handoff*handoff);
extern int efi_providers_handoff_drain_timeout(
	efi_provider_handoff*handoff,uint64_t timeout_ms
);
extern int efi_providers_handoff_rollback(efi_provider_handoff*handoff);
extern int efi_providers_handoff_release(efi_provider_handoff*handoff);
extern int efi_providers_handoff_commit(efi_provider_handoff*handoff);

#endif
