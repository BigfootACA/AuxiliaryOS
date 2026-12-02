// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-hbtp-test"
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/interaction/input/hbtp.h>
#include <kernel/interaction/input/input.h>
#include <kernel/tests/selftest.h>

static bool hbtp_has_event(const input_event_data *events, size_t count,
			   unsigned int type, unsigned int code, int value)
{
	for (size_t i = 0; i < count; i++)
		if (events[i].type == type && events[i].code == code &&
		    events[i].value == value)
			return true;
	return false;
}

static const input_event_data *hbtp_find_event(const input_event_data *events,
					       size_t count, unsigned type,
					       unsigned code)
{
	for (size_t i = 0; i < count; i++)
		if (events[i].type == type && events[i].code == code)
			return &events[i];
	return NULL;
}

static int qcom_hbtp_selftest(void)
{
	struct hbtp_input_absinfo params[HBTP_ABS_MT_COUNT];
	static input_event_data events[INPUT_EVENT_QUEUE_LEN];
	struct hbtp_input_mt frame = {0};
	struct hbtp_input_key key = {0};
	hbtp_device *hbtp = zalloc(sizeof(*hbtp));
	unsigned int passed = 0, failed = 0;
	size_t count;
	int first_tracking = -1;
	int r = 0;
#define check(_condition, _message)                                            \
	do {                                                                   \
		if (_condition)                                                \
			passed++;                                              \
		else {                                                         \
			failed++;                                              \
			log_error("FAIL: %s", _message);                       \
		}                                                              \
	} while (0)
	if (!hbtp)
		return ENOMEM;
	hbtp_device_init(hbtp);
	for (unsigned int i = 0; i < ARRAY_SIZE(params); i++)
		params[i] = (struct hbtp_input_absinfo){
		    .active = true,
		    .code = HBTP_ABS_MT_FIRST + i,
		    .minimum = 0,
		    .maximum = 4095,
		};
	check(hbtp_create_input(hbtp, params, ARRAY_SIZE(params)) == 0,
	      "create the HBTP input device from absolute parameters");
	check(hbtp->input_registered && hbtp->input.mt_slot_count == 20 &&
		      input_test_capability(&hbtp->input, EV_KEY, BTN_TOUCH) &&
		      input_test_capability(&hbtp->input, EV_KEY, KEY_HOME) &&
		      input_test_capability(&hbtp->input, EV_ABS,
					    ABS_MT_POSITION_X),
	      "declare multitouch, button and key capabilities");
	check(hbtp_create_input(hbtp, params, ARRAY_SIZE(params)) == 0,
	      "accept repeated absolute parameter setup");
	frame.num_touches = 1;
	frame.touches[0] = (struct hbtp_input_touch){
	    .active = true,
	    .tool = MT_TOOL_FINGER,
	    .x = 100,
	    .y = 200,
	    .pressure = 50,
	    .major = 8,
	    .minor = 4,
	    .orientation = 15,
	};
	check(hbtp_report_touch(hbtp, &frame, 0) == 0,
	      "report the first press frame");
	count = input_fetch_events(&hbtp->input, events, ARRAY_SIZE(events));
	{
		const input_event_data *tracking =
		    hbtp_find_event(events, count, EV_ABS, ABS_MT_TRACKING_ID);

		if (tracking)
			first_tracking = tracking->value;

		check(count > 0 && events[count - 1].type == EV_SYN &&
			      events[count - 1].code == SYN_REPORT &&
			      hbtp_has_event(events, count, EV_ABS,
					     ABS_MT_SLOT, 0) &&
			      first_tracking >= 0 &&
			      hbtp_has_event(events, count, EV_ABS,
					     ABS_MT_POSITION_X, 100) &&
			      hbtp_has_event(events, count, EV_ABS,
					     ABS_MT_POSITION_Y, 200) &&
			      hbtp_has_event(events, count, EV_KEY, BTN_TOUCH,
					     1),
		      "a press reports slot zero, a tracking id, position, and touch");
		frame.touches[0].x = 150;
		frame.touches[0].y = 250;
		check(hbtp_report_touch(hbtp, &frame, 0) == 0,
		      "report a one-finger move frame");
		count =
		    input_fetch_events(&hbtp->input, events, ARRAY_SIZE(events));
		check(count > 0 && events[count - 1].type == EV_SYN &&
			      hbtp_has_event(events, count, EV_ABS,
					     ABS_MT_POSITION_X, 150) &&
			      hbtp_has_event(events, count, EV_ABS,
					     ABS_MT_POSITION_Y, 250) &&
			      !hbtp_find_event(events, count, EV_ABS,
					       ABS_MT_TRACKING_ID),
		      "a move updates the position without a new tracking id");
	}
	frame.num_touches = 2;
	frame.touches[1] = (struct hbtp_input_touch){
	    .active = true,
	    .tool = MT_TOOL_PALM,
	    .x = 400,
	    .y = 500,
	    .pressure = 60,
	    .major = 9,
	    .minor = 5,
	    .orientation = 20,
	};
	check(hbtp_report_touch(hbtp, &frame, 0) == 0,
	      "report a second-finger press frame");
	check((hbtp->input.mt_active & 0x3U) == 0x3U &&
		      hbtp->input.mt_values[0][ABS_MT_POSITION_X -
					       INPUT_MT_VALUE_MIN] == 150 &&
		      hbtp->input.mt_values[0][ABS_MT_POSITION_Y -
					       INPUT_MT_VALUE_MIN] == 250 &&
		      hbtp->input.mt_values[1][ABS_MT_POSITION_X -
					       INPUT_MT_VALUE_MIN] == 400 &&
		      hbtp->input.mt_values[1][ABS_MT_POSITION_Y -
					       INPUT_MT_VALUE_MIN] == 500 &&
		      input_test_capability(&hbtp->input, EV_KEY, BTN_TOUCH) &&
		      (hbtp->input.keystate[BTN_TOUCH / 64U] &
		       BIT(BTN_TOUCH % 64U)),
	      "track both slots and their coordinates");
	count = input_fetch_events(&hbtp->input, events, ARRAY_SIZE(events));
	{
		const input_event_data *tracking =
		    hbtp_find_event(events, count, EV_ABS, ABS_MT_TRACKING_ID);

		check(count > 0 && events[count - 1].type == EV_SYN &&
			      events[count - 1].code == SYN_REPORT &&
			      hbtp_has_event(events, count, EV_ABS,
					     ABS_MT_SLOT, 1) &&
			      tracking && tracking->value >= 0,
		      "a second finger reports slot one with its own tracking id");
	}
	frame.num_touches = 1;
	frame.touches[0].active = false;
	check(hbtp_report_touch(hbtp, &frame, 0) == 0 &&
		      (hbtp->input.mt_active & 0x3U) == 0x2U &&
		      (hbtp->input.keystate[BTN_TOUCH / 64U] &
		       BIT(BTN_TOUCH % 64U)),
	      "release one finger while the other stays down");
	count = input_fetch_events(&hbtp->input, events, ARRAY_SIZE(events));
	check(hbtp_has_event(events, count, EV_ABS, ABS_MT_TRACKING_ID, -1) &&
		      hbtp_has_event(events, count, EV_KEY, BTN_TOUCH, 1),
	      "the released slot clears its tracking id but BTN_TOUCH remains");
	frame.num_touches = 0;
	frame.touches[1].active = false;
	check(hbtp_report_touch(hbtp, &frame, HBTP_FLAG_ACTIVE_BLOB) == 0 &&
		      !hbtp->input.mt_active &&
		      !(hbtp->input.keystate[BTN_TOUCH / 64U] &
			BIT(BTN_TOUCH % 64U)),
	      "release every tracked slot and BTN_TOUCH");
	count = input_fetch_events(&hbtp->input, events, ARRAY_SIZE(events));
	check(hbtp_has_event(events, count, EV_MSC, HBTP_MSC_ACTIVE_BLOB, 1) &&
		      hbtp_has_event(events, count, EV_ABS, ABS_MT_TRACKING_ID,
				     -1) &&
		      events[count - 1].type == EV_SYN,
	      "publish the active-blob state and release tracking ids");
	frame.num_touches = 1;
	frame.touches[0] = (struct hbtp_input_touch){
	    .active = true,
	    .tool = MT_TOOL_FINGER,
	    .x = 2000,
	    .y = 3000,
	    .pressure = 10,
	};
	check(hbtp_report_touch(hbtp, &frame, 0) == 0,
	      "reuse slot zero after its release");
	count = input_fetch_events(&hbtp->input, events, ARRAY_SIZE(events));
	{
		const input_event_data *tracking =
		    hbtp_find_event(events, count, EV_ABS, ABS_MT_TRACKING_ID);
		const input_event_data *first =
		    hbtp_find_event(events, count, EV_ABS, ABS_MT_SLOT);

		check(first && first->value == 0 && tracking &&
			      tracking->value != first_tracking &&
			      hbtp_has_event(events, count, EV_ABS,
					     ABS_MT_POSITION_X, 2000) &&
			      hbtp_has_event(events, count, EV_ABS,
					     ABS_MT_POSITION_Y, 3000) &&
			      hbtp_has_event(events, count, EV_KEY, BTN_TOUCH,
					     1),
		      "a reused slot starts a new contact with a fresh tracking id");
	}
	frame.num_touches = 0;
	frame.touches[0].active = false;
	check(hbtp_report_touch(hbtp, &frame, 0) == 0,
	      "release the reused slot");
	(void)input_fetch_events(&hbtp->input, events, ARRAY_SIZE(events));
	memzero(&frame, sizeof(frame));
	frame.num_touches = 1;
	frame.touches[2] = (struct hbtp_input_touch){
	    .active = true,
	    .x = 10000,
	    .y = -20,
	    .pressure = 1,
	};
	check(hbtp_report_touch(hbtp, &frame, 0) == 0 &&
		      hbtp->input.mt_values[2][ABS_MT_POSITION_X -
					       INPUT_MT_VALUE_MIN] == 4095 &&
		      hbtp->input.mt_values[2][ABS_MT_POSITION_Y -
					       INPUT_MT_VALUE_MIN] == 0,
	      "clamp touch coordinates to the declared absolute ranges");
	frame.num_touches = (int32_t)HBTP_MAX_FINGER + 1;
	check(hbtp_report_touch(hbtp, &frame, 0) == EINVAL,
	      "reject a frame with more than twenty touches");
	key = (struct hbtp_input_key){.code = KEY_HOME, .value = 1};
	check(hbtp_report_key(hbtp, &key) == 0 &&
		      (hbtp->input.keystate[KEY_HOME / 64U] &
		       BIT(KEY_HOME % 64U)),
	      "report a host key through the same input device");
	key.value = 0;
	check(hbtp_report_key(hbtp, &key) == 0 &&
		      !(hbtp->input.keystate[KEY_HOME / 64U] &
			BIT(KEY_HOME % 64U)),
	      "release the host key");
	key.code = KEY_A;
	check(hbtp_report_key(hbtp, &key) == EINVAL,
	      "reject a key outside the HBTP key range");
	params[0].code = ABS_MAX + 1U;
	check(hbtp_create_input(hbtp, params, ARRAY_SIZE(params)) == EINVAL,
	      "reject an absolute parameter outside the ABS namespace");
	frame.num_touches = 0;
	hbtp_destroy_input(hbtp);
	check(!hbtp->input_registered &&
		      hbtp_report_touch(hbtp, &frame, 0) == EPERM,
	      "unregister the input device and stop reporting");
	r = failed ? EIO : 0;
#undef check
	log_info("QCOM HBTP self test: %u passed, %u failed", passed, failed);
	free(hbtp);
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_hbtp, "qcom-hbtp",
			 "Qualcomm host-based touch input bridge",
			 qcom_hbtp_selftest, SELFTEST_DEFAULT);
