// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host-based touch processing input sink using the vendor ioctl ABI.
 */

#define TAG "qcom-hbtp"
#include <defines.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <kernel/core/initdata.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/devtmpfs.h>
#include <kernel/interaction/input/hbtp.h>
#include <kernel/interaction/input/input.h>
#include <kernel/mm/vma.h>
#include <kernel/task/fd.h>
#include <kernel/task/sync.h>
#include <kernel/video/kiosk-guard.h>

#define HBTP_CHAR_MAJOR 247U
#define HBTP_INPUT_NAME "hbtp_input"

static hbtp_device hbtp_input;

void hbtp_device_init(hbtp_device *hbtp)
{
	if (!hbtp)
		return;
	memzero(hbtp, sizeof(*hbtp));
	mutex_init(&hbtp->lock, "qcom-hbtp");
}

static void hbtp_reset_input(hbtp_device *hbtp)
{
	memzero(&hbtp->input, sizeof(hbtp->input));
	memzero(hbtp->touch_status, sizeof(hbtp->touch_status));
	hbtp->touch_flag = 0;
	hbtp->input_registered = false;
}

static bool hbtp_core_abs(unsigned int code)
{
	return code == ABS_MT_SLOT || code == ABS_MT_TOOL_TYPE ||
	       code == ABS_MT_TRACKING_ID;
}

int hbtp_create_input(hbtp_device *hbtp,
		      const struct hbtp_input_absinfo *params, size_t count)
{
	int r;

	if (!hbtp || !params || count != HBTP_ABS_MT_COUNT)
		return EINVAL;
	for (size_t i = 0; i < count; i++)
		if (params[i].active &&
		    (params[i].code > ABS_MAX || params[i].minimum >
						      params[i].maximum))
			return EINVAL;
	r = mutex_lock_uninterruptible(&hbtp->lock);
	if (r)
		return r;
	if (hbtp->input_registered) {
		mutex_unlock(&hbtp->lock);
		return 0;
	}
	hbtp_reset_input(hbtp);
	hbtp->input.name = HBTP_INPUT_NAME;
	hbtp->input.phys = "input/hbtp";
	hbtp->input.kind = INPUT_DEVICE_TOUCHSCREEN;
	hbtp->input.id.bustype = BUS_VIRTUAL;
	r = input_set_capability(&hbtp->input, EV_KEY, BTN_TOUCH);
	if (r)
		goto fail;
	r = input_set_capability(&hbtp->input, EV_MSC, HBTP_MSC_ACTIVE_BLOB);
	if (r)
		goto fail;
	for (unsigned int code = KEY_HOME; code <= KEY_MICMUTE; code++) {
		r = input_set_capability(&hbtp->input, EV_KEY, code);
		if (r)
			goto fail;
	}
	r = input_mt_init_slots(&hbtp->input, HBTP_MAX_FINGER, INPUT_MT_DIRECT);
	if (r)
		goto fail;
	for (size_t i = 0; i < count; i++) {
		if (!params[i].active || hbtp_core_abs(params[i].code))
			continue;
		r = input_set_abs_params(&hbtp->input, params[i].code,
					 params[i].minimum, params[i].maximum,
					 0, 0, 0);
		if (r)
			goto fail;
	}
	r = input_register_device(&hbtp->input);
	if (r)
		goto fail;
	hbtp->input_registered = true;
	mutex_unlock(&hbtp->lock);
	return 0;
fail:
	hbtp_reset_input(hbtp);
	mutex_unlock(&hbtp->lock);
	return r;
}

void hbtp_destroy_input(hbtp_device *hbtp)
{
	if (!hbtp)
		return;
	if (mutex_lock_uninterruptible(&hbtp->lock))
		return;
	if (hbtp->input_registered) {
		(void)input_unregister_device(&hbtp->input);
		hbtp_reset_input(hbtp);
	}
	mutex_unlock(&hbtp->lock);
}

int hbtp_report_touch(hbtp_device *hbtp, const struct hbtp_input_mt *frame,
		      uint32_t flag)
{
	int r;

	if (!hbtp || !frame || frame->num_touches < 0 ||
	    frame->num_touches > (int32_t)HBTP_MAX_FINGER)
		return EINVAL;
	if (kiosk_guard_input_check(true))
		return EPERM;
	r = mutex_lock_uninterruptible(&hbtp->lock);
	if (r)
		return r;
	if (!hbtp->input_registered) {
		mutex_unlock(&hbtp->lock);
		return EPERM;
	}
	for (unsigned int i = 0; i < HBTP_MAX_FINGER; i++) {
		const struct hbtp_input_touch *touch = &frame->touches[i];
		unsigned int tool = MT_TOOL_FINGER;

		if (!touch->active && !hbtp->touch_status[i])
			continue;
		input_mt_slot(&hbtp->input, i);
		input_mt_report_slot_state(&hbtp->input, MT_TOOL_FINGER,
					   touch->active);
		if (touch->active) {
			if (touch->tool >= MT_TOOL_FINGER &&
			    touch->tool <= MT_TOOL_MAX)
				tool = (unsigned int)touch->tool;
			input_report_abs(&hbtp->input, ABS_MT_TOOL_TYPE,
					 (int)tool);
			input_report_abs(&hbtp->input, ABS_MT_TOUCH_MAJOR,
					 touch->major);
			input_report_abs(&hbtp->input, ABS_MT_TOUCH_MINOR,
					 touch->minor);
			input_report_abs(&hbtp->input, ABS_MT_ORIENTATION,
					 touch->orientation);
			input_report_abs(&hbtp->input, ABS_MT_PRESSURE,
					 touch->pressure);
			input_report_abs(&hbtp->input, ABS_MT_POSITION_X,
					 touch->x);
			input_report_abs(&hbtp->input, ABS_MT_POSITION_Y,
					 touch->y);
		}
		hbtp->touch_status[i] = touch->active;
	}
	if ((hbtp->touch_flag ^ flag) & HBTP_FLAG_ACTIVE_BLOB)
		input_report_msc(&hbtp->input, HBTP_MSC_ACTIVE_BLOB,
				 !!(flag & HBTP_FLAG_ACTIVE_BLOB));
	input_report_key(&hbtp->input, BTN_TOUCH, frame->num_touches > 0);
	input_sync(&hbtp->input);
	hbtp->touch_flag = flag;
	mutex_unlock(&hbtp->lock);
	return 0;
}

int hbtp_report_key(hbtp_device *hbtp, const struct hbtp_input_key *key)
{
	int r;

	if (!hbtp || !key || key->code > KEY_MAX ||
	    !input_test_capability(&hbtp->input, EV_KEY, key->code))
		return EINVAL;
	if (kiosk_guard_input_check(true))
		return EPERM;
	r = mutex_lock_uninterruptible(&hbtp->lock);
	if (r)
		return r;
	if (!hbtp->input_registered) {
		mutex_unlock(&hbtp->lock);
		return EPERM;
	}
	input_report_key(&hbtp->input, key->code, key->value != 0);
	input_sync(&hbtp->input);
	mutex_unlock(&hbtp->lock);
	return 0;
}

static int hbtp_input_open(file *fo, void *data)
{
	hbtp_device *hbtp = data;
	int r;

	if (!fo || hbtp != &hbtp_input)
		return EINVAL;
	if (kiosk_guard_input_check(false))
		return EPERM;
	r = mutex_lock_uninterruptible(&hbtp->lock);
	if (r)
		return r;
	if (hbtp->open_count)
		r = EBUSY;
	else {
		hbtp->open_count++;
		fo->private = hbtp;
	}
	mutex_unlock(&hbtp->lock);
	return r;
}

static int hbtp_input_close(file *fo)
{
	hbtp_device *hbtp = fo ? fo->private : NULL;
	int r;

	if (!hbtp)
		return 0;
	r = mutex_lock_uninterruptible(&hbtp->lock);
	if (r)
		return r;
	if (hbtp->open_count)
		hbtp->open_count--;
	fo->private = NULL;
	mutex_unlock(&hbtp->lock);
	return 0;
}

static int hbtp_input_ioctl(file *fo, uint64_t command, uint64_t value,
			    mm_struct *mm, intn_t *result)
{
	hbtp_device *hbtp = fo ? fo->private : NULL;
	struct hbtp_input_absinfo params[HBTP_ABS_MT_COUNT];
	struct hbtp_input_mt_ext frame_ext;
	struct hbtp_input_key key;
	struct hbtp_sensor_data sensor;
	enum hbtp_afe_power_cmd power;
	int r;

	if (!hbtp || !result)
		return EINVAL;
	if (kiosk_guard_input_check(true))
		return EPERM;
	*result = 0;
	switch (command) {
	case HBTP_SET_ABSPARAM:
		if (!mm || mm_copy_from_user(mm, params, (uintn_t)value,
					     sizeof(params)))
			return EFAULT;
		return hbtp_create_input(hbtp, params, ARRAY_SIZE(params));
	case HBTP_SET_TOUCHDATA:
		memzero(&frame_ext, sizeof(frame_ext));
		if (!mm || mm_copy_from_user(mm, &frame_ext, (uintn_t)value,
					     sizeof(struct hbtp_input_mt)))
			return EFAULT;
		return hbtp_report_touch(
		    hbtp, (const struct hbtp_input_mt *)&frame_ext, 0);
	case HBTP_SET_TOUCHDATA_EXT:
		if (!mm || mm_copy_from_user(mm, &frame_ext, (uintn_t)value,
					     sizeof(frame_ext)))
			return EFAULT;
		return hbtp_report_touch(
		    hbtp, (const struct hbtp_input_mt *)&frame_ext,
		    frame_ext.flag);
	case HBTP_SET_KEYDATA:
		if (!mm || mm_copy_from_user(mm, &key, (uintn_t)value,
					     sizeof(key)))
			return EFAULT;
		return hbtp_report_key(hbtp, &key);
	case HBTP_SET_POWERSTATE:
		if (!mm || mm_copy_from_user(mm, &power, (uintn_t)value,
					     sizeof(power)))
			return EFAULT;
		if (power != HBTP_AFE_POWER_ON && power != HBTP_AFE_POWER_OFF)
			return EINVAL;
		r = mutex_lock_uninterruptible(&hbtp->lock);
		if (r)
			return r;
		hbtp->powered = power == HBTP_AFE_POWER_ON;
		mutex_unlock(&hbtp->lock);
		return 0;
	case HBTP_SET_SENSORDATA:
		if (!mm || mm_copy_from_user(mm, &sensor, (uintn_t)value,
					     sizeof(sensor)))
			return EFAULT;
		return ENOTSUP;
	case HBTP_SET_SYNCSIGNAL:
	case HBTP_SET_POWER_CTRL:
		return ENOTSUP;
	default:
		return ENOTTY;
	}
}

static const file_operations hbtp_input_ops = {
	.open = hbtp_input_open,
	.close = hbtp_input_close,
	.ioctl = hbtp_input_ioctl,
};

static void hbtp_input_init(void)
{
	hbtp_device_init(&hbtp_input);
	int r = devfs_register(HBTP_INPUT_NAME, FILE_CHAR,
		       makedev(HBTP_CHAR_MAJOR, 0), 0600,
			       &hbtp_input_ops, &hbtp_input);

	if (r)
		log_warn("cannot register /dev/%s: %s", HBTP_INPUT_NAME,
			 strerror(r));
}

REGISTER_TASK_INIT(hbtp_input_init);
