/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_KEXEC_DEVICES_HANDOFF_PRIVATE_H
#define KERNEL_KEXEC_DEVICES_HANDOFF_PRIVATE_H

#include<kernel/core/device-handoff.h>
#include<kernel/task/sync.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<limits.h>

#define DEVICE_HANDOFF_PARTICIPANT_LIMIT 256U
#define DEVICE_HANDOFF_SUPPLIER_LIMIT 16U

typedef struct device_handoff_record{
	device_handoff_participant*participant;
	void*prepared;
	bool preparation_started;
	bool drain_started;
}device_handoff_record;

struct device_handoff_plan{
	mutex lock;
	device_handoff_state state;
	bool operating;
	bool claimed;
	size_t count;
	const char*stop_failed;
	int stop_error;
	device_handoff_record records[DEVICE_HANDOFF_PARTICIPANT_LIMIT];
};

extern int device_handoff_capture(device_handoff_plan*plan);
extern void device_handoff_unclaim(device_handoff_plan*plan);
extern bool device_handoff_reservation_held(void);

#endif
