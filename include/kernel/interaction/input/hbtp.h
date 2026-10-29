/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_INPUT_HBTP_H
#define _KERNEL_INPUT_HBTP_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <kernel/task/sync.h>
#include <kernel/interaction/input/input.h>

#define HBTP_MAX_FINGER 20U
#define HBTP_ABS_MT_FIRST ABS_MT_TOUCH_MAJOR
#define HBTP_ABS_MT_LAST ABS_MT_TOOL_Y
#define HBTP_ABS_MT_COUNT (HBTP_ABS_MT_LAST - HBTP_ABS_MT_FIRST + 1U)
#define HBTP_FLAG_ACTIVE_BLOB 0x01U
#define HBTP_MSC_ACTIVE_BLOB 0x05U
#define HBTP_MAX_ROI_SIZE 144U
#define HBTP_MAX_ACCEL_SIZE 128U

struct hbtp_input_touch {
	bool active;
	int32_t tool;
	int32_t x;
	int32_t y;
	int32_t pressure;
	int32_t major;
	int32_t minor;
	int32_t orientation;
};

struct hbtp_input_mt {
	int32_t num_touches;
	struct hbtp_input_touch touches[HBTP_MAX_FINGER];
	struct timeval time_val;
};

struct hbtp_input_mt_ext {
	int32_t num_touches;
	struct hbtp_input_touch touches[HBTP_MAX_FINGER];
	struct timeval time_val;
	uint32_t flag;
};

struct hbtp_input_absinfo {
	bool active;
	uint16_t code;
	int32_t minimum;
	int32_t maximum;
};

enum hbtp_afe_power_cmd {
	HBTP_AFE_POWER_ON,
	HBTP_AFE_POWER_OFF,
};

struct hbtp_input_key {
	uint32_t code;
	int32_t value;
};

struct hbtp_sensor_data {
	int16_t accel[HBTP_MAX_ACCEL_SIZE];
	int16_t roi[HBTP_MAX_ROI_SIZE];
};

enum hbtp_afe_signal {
	HBTP_AFE_SIGNAL_ON_RESUME,
	HBTP_AFE_SIGNAL_ON_SUSPEND,
};

enum hbtp_afe_power_ctrl {
	HBTP_AFE_POWER_ENABLE_SYNC,
	HBTP_AFE_POWER_ENABLE_SYNC_SIGNAL,
};

#define HBTP_INPUT_IOCTL_BASE 'T'
#define HBTP_SET_ABSPARAM \
	_IOW(HBTP_INPUT_IOCTL_BASE, 201, struct hbtp_input_absinfo *)
#define HBTP_SET_TOUCHDATA \
	_IOW(HBTP_INPUT_IOCTL_BASE, 202, struct hbtp_input_mt)
#define HBTP_SET_POWERSTATE \
	_IOW(HBTP_INPUT_IOCTL_BASE, 203, enum hbtp_afe_power_cmd)
#define HBTP_SET_KEYDATA \
	_IOW(HBTP_INPUT_IOCTL_BASE, 204, struct hbtp_input_key)
#define HBTP_SET_SYNCSIGNAL \
	_IOW(HBTP_INPUT_IOCTL_BASE, 205, enum hbtp_afe_signal)
#define HBTP_SET_POWER_CTRL \
	_IOW(HBTP_INPUT_IOCTL_BASE, 206, enum hbtp_afe_power_ctrl)
#define HBTP_SET_SENSORDATA \
	_IOW(HBTP_INPUT_IOCTL_BASE, 207, struct hbtp_sensor_data)
#define HBTP_SET_TOUCHDATA_EXT \
	_IOW(HBTP_INPUT_IOCTL_BASE, 208, struct hbtp_input_mt_ext)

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
