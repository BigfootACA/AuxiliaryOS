// SPDX-License-Identifier: LGPL-3.0-or-later
#define _GNU_SOURCE
#include <dlfcn.h>
#include <sys/time.h>
#include <time.h>

#define FIXED_EPOCH 1577836800

time_t time(time_t *value)
{
	if (value)
		*value = FIXED_EPOCH;
	return FIXED_EPOCH;
}

int gettimeofday(struct timeval *value, void *zone)
{
	(void)zone;
	value->tv_sec = FIXED_EPOCH;
	value->tv_usec = 0;
	return 0;
}

int clock_gettime(clockid_t id, struct timespec *value)
{
	static int (*real)(clockid_t, struct timespec *);

	if (id == CLOCK_REALTIME || id == CLOCK_REALTIME_COARSE) {
		value->tv_sec = FIXED_EPOCH;
		value->tv_nsec = 0;
		return 0;
	}
	if (!real)
		real = dlsym(RTLD_NEXT, "clock_gettime");
	return real(id, value);
}
