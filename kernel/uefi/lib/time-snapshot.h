/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_TIME_SNAPSHOT_H
#define KERNEL_UEFI_TIME_SNAPSHOT_H

#include<efi/efi_spec.h>
#include<time.h>
#include"time-counter.h"

typedef struct efi_clock_snapshot{
	timespec utc;
	uint64_t counter;
	uint64_t counter_mask;
	uint32_t frequency;
	efi_clock_counter counter_source;
	int16_t timezone;
	uint8_t daylight;
	bool valid;
	efi_status status;
	efi_time_capabilities capabilities;
	efi_time alarm;
	bool alarm_valid;
	bool alarm_enabled;
	bool alarm_pending;
}efi_clock_snapshot;

#endif
