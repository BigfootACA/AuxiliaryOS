// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <kernel/uapi/hbtp.h>
#include <linux/input.h>

#define HBTP_ABS_MT_FIRST ABS_MT_TOUCH_MAJOR
#define HBTP_ABS_MT_LAST ABS_MT_TOOL_Y
#define HBTP_ABS_MT_COUNT (HBTP_ABS_MT_LAST - HBTP_ABS_MT_FIRST + 1U)

static int find_event(char *path, size_t length)
{
	char name[64];

	for (unsigned int index = 0; index < 64; index++) {
		int fd;

		snprintf(path, length, "/dev/input/event%u", index);
		fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		memset(name, 0, sizeof(name));
		if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1U), name) >= 0 &&
		    !strcmp(name, "hbtp_input"))
			return fd;
		close(fd);
	}
	return -1;
}

static size_t capture(int fd, struct input_event *events, size_t capacity)
{
	size_t count = 0;
	bool synced = false;

	for (unsigned int retry = 0; retry < 50; retry++) {
		ssize_t r;

		if (count == capacity)
			break;
		r = read(fd, events + count,
			 (capacity - count) * sizeof(*events));
		if (r > 0) {
			size_t added = (size_t)r / sizeof(*events);

			for (size_t i = count; i < count + added; i++)
				if (events[i].type == EV_SYN &&
				    events[i].code == SYN_REPORT)
					synced = true;
			count += added;
			continue;
		}
		if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
		    errno != EINTR)
			break;
		if (synced)
			break;
		usleep(5000);
	}
	return count;
}

static bool has_event(const struct input_event *events, size_t count,
		      uint16_t type, uint16_t code, int32_t value)
{
	for (size_t i = 0; i < count; i++)
		if (events[i].type == type && events[i].code == code &&
		    events[i].value == value)
			return true;
	return false;
}

static void dump_events(const char *label, const struct input_event *events,
			size_t count)
{
	printf("HBTP-HW %s events %zu\n", label, count);
	for (size_t i = 0; i < count; i++)
		printf("HBTP-HW event %zu type %u code %u value %d\n", i,
		       events[i].type, events[i].code, events[i].value);
}

int main(void)
{
	struct hbtp_input_absinfo params[HBTP_ABS_MT_COUNT];
	static struct input_event events[512];
	struct hbtp_input_mt_ext frame = {0};
	char path[64];
	int failures = 0;
	int hbtp = -1;
	int event = -1;
	size_t count;

	setvbuf(stdout, NULL, _IONBF, 0);
	hbtp = open("/dev/hbtp_input", O_RDWR);
	if (hbtp < 0) {
		printf("HBTP-HW open /dev/hbtp_input failed: %s\n",
		       strerror(errno));
		return 1;
	}
	for (unsigned int i = 0; i < HBTP_ABS_MT_COUNT; i++)
		params[i] = (struct hbtp_input_absinfo){
			.active = true,
			.code = HBTP_ABS_MT_FIRST + i,
			.minimum = 0,
			.maximum = 4095,
		};
	if (ioctl(hbtp, HBTP_SET_ABSPARAM, params) < 0) {
		printf("HBTP-HW set parameters failed: %s\n", strerror(errno));
		goto fail;
	}
	event = find_event(path, sizeof(path));
	if (event < 0) {
		printf("HBTP-HW hbtp_input evdev node not found\n");
		goto fail;
	}
	printf("HBTP-HW input device %s\n", path);
	frame.num_touches = 2;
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
	frame.flag = HBTP_FLAG_ACTIVE_BLOB;
	if (ioctl(hbtp, HBTP_SET_TOUCHDATA_EXT, &frame) < 0) {
		printf("HBTP-HW touch frame failed: %s\n", strerror(errno));
		goto fail;
	}
	count = capture(event, events, 512);
	dump_events("touch", events, count);
	if (!has_event(events, count, EV_ABS, ABS_MT_SLOT, 0) ||
	    !has_event(events, count, EV_ABS, ABS_MT_SLOT, 1) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_X, 100) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_Y, 200) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_X, 400) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_Y, 500) ||
	    !has_event(events, count, EV_ABS, ABS_MT_PRESSURE, 50) ||
	    !has_event(events, count, EV_ABS, ABS_MT_PRESSURE, 60) ||
	    !has_event(events, count, EV_ABS, ABS_MT_TOOL_TYPE,
		       MT_TOOL_FINGER) ||
	    !has_event(events, count, EV_ABS, ABS_MT_TOOL_TYPE,
		       MT_TOOL_PALM) ||
	    !has_event(events, count, EV_KEY, BTN_TOUCH, 1) ||
	    !has_event(events, count, EV_MSC, HBTP_MSC_ACTIVE_BLOB, 1) ||
	    !has_event(events, count, EV_SYN, SYN_REPORT, 0)) {
		printf("HBTP-HW touch assertions failed\n");
		failures++;
	}
	memset(&frame, 0, sizeof(frame));
	frame.flag = HBTP_FLAG_ACTIVE_BLOB;
	if (ioctl(hbtp, HBTP_SET_TOUCHDATA_EXT, &frame) < 0) {
		printf("HBTP-HW release frame failed: %s\n", strerror(errno));
		failures++;
	}
	count = capture(event, events, 512);
	dump_events("release", events, count);
	if (!has_event(events, count, EV_KEY, BTN_TOUCH, 0) ||
	    !has_event(events, count, EV_ABS, ABS_MT_TRACKING_ID, -1)) {
		printf("HBTP-HW release assertions failed\n");
		failures++;
	}
	memset(&frame, 0, sizeof(frame));
	frame.num_touches = 2;
	frame.touches[0] = (struct hbtp_input_touch){
		.active = true,
		.tool = MT_TOOL_FINGER,
		.x = 150,
		.y = 250,
		.pressure = 55,
	};
	frame.touches[1] = (struct hbtp_input_touch){
		.active = true,
		.tool = MT_TOOL_FINGER,
		.x = 450,
		.y = 550,
		.pressure = 65,
	};
	if (ioctl(hbtp, HBTP_SET_TOUCHDATA_EXT, &frame) < 0) {
		printf("HBTP-HW move frame failed: %s\n", strerror(errno));
		failures++;
	}
	count = capture(event, events, 512);
	dump_events("move", events, count);
	if (!has_event(events, count, EV_ABS, ABS_MT_POSITION_X, 150) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_Y, 250) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_X, 450) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_Y, 550) ||
	    !has_event(events, count, EV_KEY, BTN_TOUCH, 1)) {
		printf("HBTP-HW move assertions failed\n");
		failures++;
	}
	frame.num_touches = 1;
	frame.touches[0].active = false;
	if (ioctl(hbtp, HBTP_SET_TOUCHDATA_EXT, &frame) < 0) {
		printf("HBTP-HW single release frame failed: %s\n",
		       strerror(errno));
		failures++;
	}
	count = capture(event, events, 512);
	dump_events("release-one", events, count);
	if (!has_event(events, count, EV_ABS, ABS_MT_TRACKING_ID, -1) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_X, 450) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_Y, 550) ||
	    !has_event(events, count, EV_KEY, BTN_TOUCH, 1)) {
		printf("HBTP-HW single release assertions failed\n");
		failures++;
	}
	memset(&frame, 0, sizeof(frame));
	frame.num_touches = 1;
	frame.touches[0] = (struct hbtp_input_touch){
		.active = true,
		.tool = MT_TOOL_FINGER,
		.x = 600,
		.y = 700,
		.pressure = 30,
	};
	if (ioctl(hbtp, HBTP_SET_TOUCHDATA_EXT, &frame) < 0) {
		printf("HBTP-HW slot reuse frame failed: %s\n", strerror(errno));
		failures++;
	}
	count = capture(event, events, 512);
	dump_events("reuse", events, count);
	if (!has_event(events, count, EV_ABS, ABS_MT_SLOT, 0) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_X, 600) ||
	    !has_event(events, count, EV_ABS, ABS_MT_POSITION_Y, 700) ||
	    !has_event(events, count, EV_KEY, BTN_TOUCH, 1) ||
	    !has_event(events, count, EV_SYN, SYN_REPORT, 0)) {
		printf("HBTP-HW slot reuse assertions failed\n");
		failures++;
	}
	memset(&frame, 0, sizeof(frame));
	if (ioctl(hbtp, HBTP_SET_TOUCHDATA_EXT, &frame) < 0) {
		printf("HBTP-HW final release frame failed: %s\n",
		       strerror(errno));
		failures++;
	}
	count = capture(event, events, 512);
	dump_events("release-all", events, count);
	if (!has_event(events, count, EV_ABS, ABS_MT_TRACKING_ID, -1) ||
	    !has_event(events, count, EV_KEY, BTN_TOUCH, 0)) {
		printf("HBTP-HW final release assertions failed\n");
		failures++;
	}
	close(event);
	close(hbtp);
	printf("HBTP-HW RESULT %s\n", failures ? "FAIL" : "PASS");
	return failures ? 1 : 0;

fail:
	if (event >= 0)
		close(event);
	if (hbtp >= 0)
		close(hbtp);
	return 1;
}
