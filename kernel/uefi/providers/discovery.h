/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_DISCOVERY_H
#define KERNEL_UEFI_PROVIDER_DISCOVERY_H

#include<stdbool.h>
#include<kernel/firmware/efi-domain.h>

extern void efi_provider_discovery_init(efi_domain*domain);
extern int efi_provider_discovery_start(efi_domain*domain);
/* Scheduling and stop requests do not allocate, acquire provider mutexes or perform I/O. */
extern void efi_provider_discovery_schedule(efi_domain*domain);
extern void efi_provider_discovery_request_stop(efi_domain*domain);
extern void efi_provider_discovery_changed(void);
/* As above, for every Runtime but self: what self released is news to others. */
extern void efi_provider_discovery_changed_except(efi_domain*self);
extern bool efi_provider_discovery_current(efi_domain*domain);
/* The caller must leave dispatcher/provider/domain mutexes before waiting for this drain. */
extern void efi_provider_discovery_stop(efi_domain*domain);
#ifdef CONFIG_FULL_SELFTEST
/* What a finished round asks for next, on a domain no worker is running. */
extern bool efi_provider_discovery_test_retry(efi_domain*domain,int error);
#endif

#endif
