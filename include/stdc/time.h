#ifndef _TIME_H
#define _TIME_H
#include<stdint.h>
#include<sys/types.h>
#ifdef __cplusplus
extern "C"{
#endif
typedef struct timespec timespec;
#if defined(HAVE_time_t)&&defined(HAVE_int64_t)
struct timespec{
	time_t tv_sec;
	int64_t tv_nsec;
};
#if defined(static_assert)
static_assert(sizeof(struct timespec)==16,"timespec ABI size mismatch");
#endif
#define HAVE_timespec
#endif

typedef int clockid_t;
#define HAVE_clockid_t

#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_MONOTONIC_COARSE   6
#define CLOCK_BOOTTIME  7
// timerfd: the realtime and boot clocks, with no suspend to wake from here
#define CLOCK_REALTIME_ALARM 8
#define CLOCK_BOOTTIME_ALARM 9

/* clock_nanosleep: the request is a deadline, not a duration. */
#define TIMER_ABSTIME 1

/* POSIX specifies one million clock ticks per second. */
#define CLOCKS_PER_SEC ((clock_t)1000000)

struct tm{
	int tm_sec;
	int tm_min;
	int tm_hour;
	int tm_mday;
	int tm_mon;
	int tm_year;
	int tm_wday;
	int tm_yday;
	int tm_isdst;
	/* Seconds east of UTC and the zone abbreviation, as BSD and glibc have them. */
	long tm_gmtoff;
	const char*tm_zone;
};

#ifdef USER
extern int clock_gettime(clockid_t id,struct timespec*ts);
extern int clock_settime(clockid_t id,const struct timespec*ts);
extern int clock_getres(clockid_t id,struct timespec*resolution);
extern int nanosleep(const struct timespec*request,struct timespec*remaining);
extern clock_t clock(void);
extern time_t time(time_t*result);
extern double difftime(time_t end,time_t begin);
extern struct tm*gmtime_r(const time_t*time,struct tm*result);
extern struct tm*localtime_r(const time_t*time,struct tm*result);
extern struct tm*gmtime(const time_t*time);
extern struct tm*localtime(const time_t*time);
/* The local zone is TZ, else /etc/TZ, else /etc/localtime, else UTC.
 * Privileged processes ignore TZ and only use system configuration. */
extern char*tzname[2];
extern void tzset(void);
extern time_t mktime(struct tm*time);
extern time_t timegm(struct tm*time);
extern char*asctime_r(const struct tm*time,char*buffer);
extern char*asctime(const struct tm*time);
extern char*ctime_r(const time_t*time,char*buffer);
extern char*ctime(const time_t*time);
extern size_t strftime(
	char*restrict buffer,size_t length,const char*restrict format,
	const struct tm*restrict time
);
#endif
#ifdef __cplusplus
}
#endif
#endif
