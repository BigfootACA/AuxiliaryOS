/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_SERVICE_DELAY_H
#define KERNEL_UEFI_SERVICE_DELAY_H

#include<kernel/firmware/efi-domain.h>
#include<kernel/task/task.h>

/* Called without EFI/provider/device mutexes; waits include handoff boundaries. */
extern efi_status efi_service_stall(efi_domain*domain,task*owner,uint64_t microseconds);

struct efi_execution;
extern efi_status efi_service_delay_begin(struct efi_execution*image,task*owner,uint64_t microseconds);
extern bool efi_service_delay_continue(struct efi_execution*image,efi_status*status);

#endif
