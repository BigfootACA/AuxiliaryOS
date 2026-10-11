/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_TIME_CONVERSION_H
#define KERNEL_UEFI_TIME_CONVERSION_H

#include<efi/efi_spec.h>
#include<time.h>

extern bool efi_time_to_timespec(const efi_time*value,timespec*result);
extern bool efi_time_from_timespec(const timespec*time,int16_t timezone,uint8_t daylight,efi_time*result);

#endif
