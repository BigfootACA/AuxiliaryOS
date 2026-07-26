#ifndef _TIME_H
#define _TIME_H
#ifdef __cplusplus
extern "C"{
#endif
typedef struct timespec timespec;
#if defined(HAVE_time_t)&&defined(HAVE_uint64_t)
struct timespec{
	time_t sec;
	uint64_t usec;
};
#define HAVE_timespec
#endif
#ifdef __cplusplus
}
#endif
#endif
