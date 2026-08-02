#ifndef _TIME_H
#define _TIME_H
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
#define CLOCK_BOOTTIME  7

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
};

#ifdef USER
extern int clock_gettime(clockid_t id,struct timespec*ts);
extern int nanosleep(const struct timespec*request,struct timespec*remaining);
extern time_t time(time_t*result);
extern double difftime(time_t end,time_t begin);
extern struct tm*gmtime_r(const time_t*time,struct tm*result);
extern struct tm*localtime_r(const time_t*time,struct tm*result);
extern struct tm*gmtime(const time_t*time);
extern struct tm*localtime(const time_t*time);
extern char*asctime_r(const struct tm*time,char*buffer);
extern char*asctime(const struct tm*time);
extern char*ctime_r(const time_t*time,char*buffer);
extern char*ctime(const time_t*time);
#endif
#ifdef __cplusplus
}
#endif
#endif
