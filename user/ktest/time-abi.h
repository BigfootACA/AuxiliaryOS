/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KTEST_TIME_ABI_H
#define KTEST_TIME_ABI_H
static intn_t ktest_nanosleep(const void*req,void*rem){
#if defined(__arm__)
	return syscall(SYS_clock_nanosleep_time64,CLOCK_MONOTONIC,0,
		(uintn_t)req,(uintn_t)rem,0,0);
#else
	return syscall(SYS_nanosleep,(uintn_t)req,(uintn_t)rem,0,0,0,0);
#endif
}
#endif
