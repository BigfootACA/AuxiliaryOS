/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The RTC reference for a read-only RTC counter: auxos,rtc-reference =
 * <counter utc> on the RTC's own node, the counter Android's rtc0 reports
 * (since_epoch, the raw count where no offset is applied) and UTC
 * (CLOCK_REALTIME) read together. AuxOS's PM8xxx driver takes utc - counter
 * as its offset. No reference is better than a wrong one: each refusal is
 * printed with its reason and the tree is left as it is.
 */
#ifndef AUXKEXEC_RTC_H
#define AUXKEXEC_RTC_H
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <libfdt.h>

/*
 * A clock before 1 January of the build year (UTC) has not been set yet;
 * build.sh passes the year it builds in.
 */
#ifndef AUXKEXEC_TIME_FLOOR
#define AUXKEXEC_TIME_FLOOR 1767225600LL	/* 2026-01-01 */
#endif
#define AUXKEXEC_RTC_WINDOW_NS 100000000LL	/* one read of rtc0, at most */
#define AUXKEXEC_RTC_TRIES 3
#define AUXKEXEC_RTC_PROP "auxos,rtc-reference"

static int64_t rtc_clock_shift;	/* test only: -C */

static int64_t rtc_realtime_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec + rtc_clock_shift;
}

/*
 * rtc0's counter and UTC at the middle of its read: open first, then
 * CLOCK_REALTIME, read, CLOCK_REALTIME. A read wider than the window (a
 * preemption, a clock step) is tried again.
 */
static int rtc_sample(const char *dir, uint32_t *count, int64_t *utc, int64_t *width,
		      char *why, size_t size)
{
	char path[PATH_MAX], buf[32], *end;
	unsigned long long v;
	int64_t t0 = 0, t1 = 0;
	ssize_t n;

	snprintf(path, sizeof(path), "%s/since_epoch", dir);
	for (int i = 0; i < AUXKEXEC_RTC_TRIES; i++) {
		int fd = open(path, O_RDONLY);

		if (fd < 0) {
			snprintf(why, size, "cannot read %s: %s", path, strerror(errno));
			return -1;
		}
		t0 = rtc_realtime_ns();
		n = read(fd, buf, sizeof(buf) - 1);
		t1 = rtc_realtime_ns();
		close(fd);
		if (n <= 0) {
			snprintf(why, size, "cannot read %s: %s", path, n ? strerror(errno) : "empty");
			return -1;
		}
		buf[n] = 0;
		errno = 0;
		v = strtoull(buf, &end, 10);
		if (end == buf || buf[0] < '0' || buf[0] > '9' || errno ||
		    (*end && strcmp(end, "\n")) || v > UINT32_MAX) {
			snprintf(why, size, "cannot read %s: not a 32-bit counter", path);
			return -1;
		}
		if (t1 >= t0 && t1 - t0 <= AUXKEXEC_RTC_WINDOW_NS)
			break;
		if (i == AUXKEXEC_RTC_TRIES - 1) {
			snprintf(why, size, "rtc0 read took %" PRId64 " ms", (t1 - t0) / 1000000);
			return -1;
		}
	}
	*count = (uint32_t)v;
	*width = t1 - t0;
	t0 += (t1 - t0) / 2;
	*utc = t0 >= 0 ? t0 / 1000000000LL : -1;
	if (*utc < AUXKEXEC_TIME_FLOOR) {
		snprintf(why, size, "CLOCK_REALTIME %" PRId64 " is before %lld: Android has not set its clock",
			 *utc, (long long)AUXKEXEC_TIME_FLOOR);
		return -1;
	}
	if (*utc > UINT32_MAX) {
		snprintf(why, size, "CLOCK_REALTIME %" PRId64 " does not fit the 32-bit reference", *utc);
		return -1;
	}
	if (*count > *utc) {
		snprintf(why, size, "rtc0 counter %" PRIu32 " is past UTC %" PRId64 ": not a raw counter",
			 *count, *utc);
		return -1;
	}
	return 0;
}

/* rtc0's node in the tree, by its of_node link into /sys/firmware/devicetree/base. */
static int rtc_node(const void *fdt, const char *dir, char *node_path, size_t node_size,
		    char *why, size_t size)
{
	char link[PATH_MAX], real[PATH_MAX];
	const char *p;
	int node;

	snprintf(link, sizeof(link), "%s/device/of_node", dir);
	if (!realpath(link, real) || !(p = strstr(real, "/devicetree/base/"))) {
		snprintf(why, size, "rtc0 has no device tree node");
		return -1;
	}
	snprintf(node_path, node_size, "%s", p + strlen("/devicetree/base"));
	node = fdt_path_offset(fdt, node_path);
	if (node < 0) {
		snprintf(why, size, "rtc0's node %s is not in the tree", node_path);
		return -1;
	}
	/* Android's rtc0 adds that offset; AuxOS reads it itself */
	if (fdt_getprop(fdt, node, "qcom,uefi-rtc-info", NULL) ||
	    fdt_stringlist_search(fdt, node, "nvmem-cell-names", "offset") >= 0) {
		snprintf(why, size, "%s has its own offset", node_path);
		return -1;
	}
	return node;
}

/*
 * Put this boot's reference on rtc0's node, replacing any other. DIR is
 * rtc0's sysfs directory ("none" skips); CLOCK >= 0 fixes CLOCK_REALTIME
 * at CLOCK seconds, for tests.
 */
static void rtc_reference(void *fdt, const char *dir, long long clock)
{
	char why[PATH_MAX + 64], node_path[PATH_MAX];
	int64_t utc, width;
	uint32_t count;
	fdt32_t pair[2];
	int node;

	if (!strcmp(dir, "none"))
		return;
	if (clock >= 0) {
		rtc_clock_shift = 0;
		rtc_clock_shift = clock * 1000000000LL - rtc_realtime_ns();
	}
	if (rtc_sample(dir, &count, &utc, &width, why, sizeof(why)) ||
	    (node = rtc_node(fdt, dir, node_path, sizeof(node_path), why, sizeof(why))) < 0)
		goto skip;
	pair[0] = cpu_to_fdt32(count);
	pair[1] = cpu_to_fdt32((uint32_t)utc);
	if (fdt_setprop(fdt, node, AUXKEXEC_RTC_PROP, pair, sizeof(pair))) {
		snprintf(why, sizeof(why), "no room for it in the tree");
		goto skip;
	}
	printf("rtc       reference %" PRIu32 ",%" PRId64 " on %s (offset %" PRId64 ", read in %" PRId64 " us)\n",
	       count, utc, node_path, utc - count, width / 1000);
	return;
skip:
	printf("rtc       no reference: %s\n", why);
}
#endif
