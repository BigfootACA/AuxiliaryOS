// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <kernel/uapi/fastrpc.h>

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

int main(void)
{
	static const char *const devices[] = {
		"/dev/fastrpc-sdsp",
		"/dev/fastrpc-sdsp-secure",
	};
	struct fastrpc_ioctl_capability capability = { .attribute_id = 1 };
	bool unsupported = false;
	const char *device = devices[0];
	int fd = -1;
	int failed = 0;
	int attached = 0;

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

	if (fd >= 0) {
		errno = 0;
		if (ioctl(fd, FASTRPC_IOCTL_GET_DSP_INFO, &capability) < 0) {
			if (errno == EOPNOTSUPP) {
				report("DSP capability query unsupported by DSP");
				unsupported = true;
			} else {
				report("DSP capability attribute %u failed: %s",
				       capability.attribute_id, strerror(errno));
				failed = 1;
			}
		} else {
			report("DSP capability attribute %u passed: %#x",
			       capability.attribute_id, capability.capability);
		}
		if (!failed && !unsupported)
			report("kernel DSP info request passed");
	}

	if (fd >= 0 && !failed) {
		errno = 0;
		if (ioctl(fd, FASTRPC_IOCTL_INIT_ATTACH_SNS) < 0) {
			report("SDSP attach failed: %s", strerror(errno));
			failed = 1;
		} else {
			report("SDSP attach passed");
			attached = 1;
		}
	}

	if (fd < 0) {
		report("SDSP query and attach skipped: channel unavailable");
		failed = 1;
	} else if (!attached && !failed) {
		report("SDSP attach skipped");
		failed = 1;
	}

	if (fd >= 0)
		close(fd);
	report("RESULT %s", failed ? "FAIL" : "PASS");
	return failed ? 1 : 0;
}
