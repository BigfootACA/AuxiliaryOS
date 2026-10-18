/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_SERVICE_TIME_H
#define KERNEL_UEFI_SERVICE_TIME_H

#include<efi/efi_spec.h>
#include"../lib/time-conversion.h"
#include"../lib/time-snapshot.h"
#include"service-id.h"

struct efi_execution;

extern efi_status efi_service_time(struct efi_execution*image,efi_service_id service,const uint64_t*args);
extern void efi_service_time_snapshot(efi_clock_snapshot*snapshot,efi_clock_counter source);

#endif
