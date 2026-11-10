/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<time.h>
extern int logd_test_clock_gettime(clockid_t clock,struct timespec*value);
#define clock_gettime logd_test_clock_gettime
#include"../store.c"
