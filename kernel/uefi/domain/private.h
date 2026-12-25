/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_DOMAIN_PRIVATE_RUNTIME_H
#define KERNEL_UEFI_DOMAIN_PRIVATE_RUNTIME_H

#include"domain-private.h"

// private Runtimes at once, of everybody and of one user
#define EFI_PRIVATE_DOMAINS 16U
#define EFI_PRIVATE_DOMAINS_USER 4U
// the memory one may have, unless a sixteenth of the machine's is less
#define EFI_PRIVATE_PAGES (SIZE_64MB/PAGE_SIZE)

/* Whether images that run with cred go into the system's Runtime. */
extern bool efi_domain_shared(const perm_cred*cred);
/* Makes the Runtime a private one of cred, unless there are too many. */
extern int efi_private_open(efi_domain*domain,const perm_cred*cred);
/* Whether that was this cred. */
extern bool efi_private_for(const efi_domain*domain,const perm_cred*cred);
extern void efi_private_close(efi_domain*domain);
/* Memory of a private Runtime counts as its creator's; nothing for any other. Under domain->lock once published. */
extern int efi_private_charge(efi_domain*domain,mm_pinned_region*memory);
extern void efi_private_uncharge(efi_domain*domain,mm_pinned_region*memory);
extern size_t efi_private_count(void);

#endif
