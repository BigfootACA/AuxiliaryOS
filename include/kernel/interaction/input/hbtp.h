/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_INPUT_HBTP_H
#define _KERNEL_INPUT_HBTP_H

#include <kernel/task/sync.h>
#include <kernel/interaction/input/input.h>
#include <kernel/uapi/hbtp.h>

#define HBTP_ABS_MT_FIRST ABS_MT_TOUCH_MAJOR
#define HBTP_ABS_MT_LAST ABS_MT_TOOL_Y
#define HBTP_ABS_MT_COUNT (HBTP_ABS_MT_LAST - HBTP_ABS_MT_FIRST + 1U)

typedef struct hbtp_device {
	input_dev input;
	mutex lock;
	bool touch_status[HBTP_MAX_FINGER];
	uint32_t touch_flag;
	unsigned int open_count;
	bool input_registered;
	bool powered;
} hbtp_device;

void hbtp_device_init(hbtp_device *hbtp);
int hbtp_create_input(hbtp_device *hbtp,
		      const struct hbtp_input_absinfo *params, size_t count);
void hbtp_destroy_input(hbtp_device *hbtp);
int hbtp_report_touch(hbtp_device *hbtp, const struct hbtp_input_mt *frame,
		      uint32_t flag);
int hbtp_report_key(hbtp_device *hbtp, const struct hbtp_input_key *key);

#endif
