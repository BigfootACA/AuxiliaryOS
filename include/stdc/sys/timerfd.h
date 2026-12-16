/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _SYS_TIMERFD_H
#define _SYS_TIMERFD_H
#include<time.h>
#include<fcntl.h>

#define TFD_NONBLOCK O_NONBLOCK
#define TFD_CLOEXEC  O_CLOEXEC

// timerfd_settime: the value is a time on the timer's clock rather than from now
#define TFD_TIMER_ABSTIME       1
// an absolute realtime timer is canceled and reads ECANCELED if the clock is set
#define TFD_TIMER_CANCEL_ON_SET 2

#ifndef HAVE_itimerspec
struct itimerspec{
	struct timespec it_interval;
	struct timespec it_value;
};
#define HAVE_itimerspec
#endif

#ifdef USER
extern int timerfd_create(clockid_t clock,int flags);
extern int timerfd_settime(int fd,int flags,const struct itimerspec*value,struct itimerspec*old);
extern int timerfd_gettime(int fd,struct itimerspec*value);
#endif

#endif
