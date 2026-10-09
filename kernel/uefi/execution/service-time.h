/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_SERVICE_TIME_H
#define KERNEL_UEFI_SERVICE_TIME_H

#include<efi/efi_spec.h>
#include<time.h>
#include"service-id.h"

struct efi_execution;

extern bool efi_time_to_timespec(const efi_time*value,timespec*result);
extern bool efi_time_from_timespec(const timespec*time,int16_t timezone,uint8_t daylight,efi_time*result);
extern efi_status efi_service_time(struct efi_execution*image,efi_service_id service,const uint64_t*args);

#endif
