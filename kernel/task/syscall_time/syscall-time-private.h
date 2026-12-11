/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_TASK_SYSCALL_TIME_PRIVATE_H
#define _KERNEL_TASK_SYSCALL_TIME_PRIVATE_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<time.h>
#include<sys/time.h>

#define SYSCALL_TIME_USEC_PER_SEC UINT64_C(1000000)
#define SYSCALL_TIME_NSEC_PER_USEC UINT64_C(1000)
#define SYSCALL_TIME_MAX_FREQ_SCALED INT64_C(32768000)
/*
 * Linux limits settimeofday() so a reasonable uptime still fits:
 * include/linux/time64.h TIME_SETTOD_SEC_MAX.
 */
#define SYSCALL_TIME_UPTIME_SEC_MAX \
	(INT64_C(30)*INT64_C(365)*INT64_C(24)*INT64_C(3600))
#define SYSCALL_TIME_SETTOD_SEC_MAX \
	(INT64_MAX/INT64_C(1000000000)-SYSCALL_TIME_UPTIME_SEC_MAX)

typedef struct kernel_timespec32{
	int32_t tv_sec;
	int32_t tv_nsec;
}kernel_timespec32;

typedef struct kernel_timeval32{
	int32_t tv_sec;
	int32_t tv_usec;
}kernel_timeval32;

typedef struct kernel_timeval64{
	int64_t tv_sec;
	int64_t tv_usec;
}kernel_timeval64;

typedef struct kernel_timex32{
	uint32_t modes;
	int32_t offset;
	int32_t freq;
	int32_t maxerror;
	int32_t esterror;
	int32_t status;
	int32_t constant;
	int32_t precision;
	int32_t tolerance;
	kernel_timeval32 time;
	int32_t tick;
	int32_t ppsfreq;
	int32_t jitter;
	int32_t shift;
	int32_t stabil;
	int32_t jitcnt;
	int32_t calcnt;
	int32_t errcnt;
	int32_t stbcnt;
	int32_t tai;
	int32_t padding[11];
}kernel_timex32;

typedef struct kernel_timex64{
	uint32_t modes;
	int32_t pad_modes;
	int64_t offset;
	int64_t freq;
	int64_t maxerror;
	int64_t esterror;
	int32_t status;
	int32_t pad_status;
	int64_t constant;
	int64_t precision;
	int64_t tolerance;
	int64_t time_sec;
	int64_t time_usec;
	int64_t tick;
	int64_t ppsfreq;
	int64_t jitter;
	int32_t shift;
	int32_t pad_shift;
	int64_t stabil;
	int64_t jitcnt;
	int64_t calcnt;
	int64_t errcnt;
	int64_t stbcnt;
	int32_t tai;
	int32_t padding[11];
}kernel_timex64;

static_assert(sizeof(kernel_timex32)==128,"Linux time32 timex ABI mismatch");
static_assert(sizeof(kernel_timex64)==208,"Linux time64 timex ABI mismatch");

typedef struct time_discipline_request{
	uint32_t modes;
	int64_t offset;
	int64_t freq;
	int64_t maxerror;
	int64_t esterror;
	int32_t status;
	int64_t constant;
	int64_t time_sec;
	int64_t time_subsec;
	int64_t tick;
	int32_t tai;
}time_discipline_request;

extern int syscall_time_read(timespec*result);
extern int syscall_time_set(const timespec*value);
extern bool realtime_time_valid(const timespec*time);
extern void syscall_time_resync(const timespec*value,uint64_t tick);
extern bool syscall_time_rtc_owns_clock(void);
#ifdef CONFIG_FULL_SELFTEST
extern void syscall_time_test_state_save(void);
extern void syscall_time_test_state_restore(void);
extern void syscall_time_test_clear_state(void);
extern void syscall_time_test_set_ensure_hook(void(*hook)(void*),void*arg);
extern void syscall_time_test_set_read_hook(void(*hook)(void*),void*arg);
extern void rtc_test_set_register_resync_hook(void(*hook)(void*),void*arg);
extern void rtc_test_set_time_publish_hook(
	void(*hook)(const timespec*,void*),void*arg
);
#endif
extern int syscall_time_resolution(clockid_t clock,timespec*result);
extern int syscall_time_adjust(time_discipline_request*request);
extern void syscall_time_get_timezone(struct timezone*zone);
extern void syscall_time_set_timezone(const struct timezone*zone);
extern int64_t syscall_time_precision(void);
extern int32_t syscall_time_tai(void);

#endif
