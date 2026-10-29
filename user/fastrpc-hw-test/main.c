// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <kernel/uapi/fastrpc.h>

#define DSP_UTILITIES_HANDLE 2U
#define SCALARS(method, in, out) (((method) << 24) | ((in) << 16) | ((out) << 8))

static void report(const char *format, ...)
{
	va_list args;

	fputs("FASTRPC-HW ", stdout);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	fputs("\n", stdout);
	fflush(stdout);
}

static int run_invoke(int fd, uint32_t handle, uint32_t sc,
		      struct fastrpc_invoke_args *args)
{
	struct fastrpc_invoke request = {
		.handle = handle,
		.sc = sc,
		.args = (uintptr_t)args,
	};
	int r;

	errno = 0;
	r = ioctl(fd, FASTRPC_IOCTL_INVOKE, &request);
	if (r < 0)
		report("invoke handle=%u sc=%#x failed: %s", handle, sc,
		       strerror(errno));
	else
		report("invoke handle=%u sc=%#x passed", handle, sc);
	return r;
}

int main(void)
{
	static const char *const devices[] = {
		"/dev/fastrpc-sdsp",
		"/dev/fastrpc-sdsp-secure",
	};
	uint32_t value_length = 0;
	uint32_t value = 0;
	struct fastrpc_invoke_args info_args[2] = {
		{ .ptr = (uintptr_t)&value_length,
		  .length = sizeof(value_length), .fd = -1 },
		{ .ptr = (uintptr_t)&value,
		  .length = sizeof(value), .fd = -1 },
	};
	const char *device = devices[0];
	int fd = -1;
	int failed = 0;

	for (unsigned int i = 0; i < 180; i++) {
		for (const char *const *candidate = devices;
		     candidate != devices + 2; candidate++) {
			fd = open(*candidate, O_RDWR);
			if (fd < 0)
				continue;
			device = *candidate;
			break;
		}
		if (fd >= 0)
			break;
		if (errno != ENOENT && errno != ENODEV) {
			report("open %s failed: %s", device, strerror(errno));
			return 2;
		}
		sleep(1);
	}
	if (fd < 0)
		report("open %s or secure node failed: %s",
		       devices[0], strerror(errno));
	else
		report("SDSP channel node %s opened", device);

	if (fd < 0) {
		report("SDSP attach skipped: channel unavailable");
		failed = 1;
	} else {
		errno = 0;
		if (ioctl(fd, FASTRPC_IOCTL_INIT_ATTACH_SNS) < 0) {
			report("SDSP attach failed: %s", strerror(errno));
			failed = 1;
		} else {
			report("SDSP attach passed");
		}
	}

	if (fd >= 0 && run_invoke(fd, DSP_UTILITIES_HANDLE, SCALARS(2, 0, 0),
				  NULL) < 0)
		failed = 1;
	if (fd >= 0 && run_invoke(fd, DSP_UTILITIES_HANDLE, SCALARS(3, 0, 0),
				  NULL) < 0)
		failed = 1;

	if (fd >= 0 && run_invoke(fd, DSP_UTILITIES_HANDLE, SCALARS(0, 1, 1),
				  info_args) < 0)
		failed = 1;
	else if (fd >= 0)
		report("DSP info length=%u value=%#x", value_length, value);

	if (fd >= 0)
		close(fd);
	report("RESULT %s", failed ? "FAIL" : "PASS");
	return failed ? 1 : 0;
}
