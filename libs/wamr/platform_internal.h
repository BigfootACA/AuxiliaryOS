/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUX_WAMR_PLATFORM_H
#define AUX_WAMR_PLATFORM_H
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<inttypes.h>
#include<assert.h>
#include<limits.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<stdarg.h>
#include<math.h>
#include<ctype.h>
#include<errno.h>
#include<time.h>
#include<pthread.h>
#include<poll.h>
#define BH_PLATFORM_AUXILIARYOS 1
#define BH_HAS_DLFCN 0
#define BH_APPLET_PRESERVED_STACK_SIZE (32*1024)
#define BH_THREAD_DEFAULT_PRIORITY 0
#define OS_THREAD_MUTEX_INITIALIZER PTHREAD_MUTEX_INITIALIZER
/* The slice has one runtime owner on one thread and ld.so has no TLS. */
#define os_thread_local_attribute
typedef pthread_t korp_tid;
typedef pthread_t korp_thread;
typedef pthread_mutex_t korp_mutex;
typedef pthread_cond_t korp_cond;
typedef int korp_sem;
typedef pthread_mutex_t korp_rwlock;
typedef int os_file_handle;
typedef int os_raw_file_handle;
typedef void*os_dir_stream;
typedef struct pollfd os_poll_file_handle;
typedef nfds_t os_nfds_t;
typedef struct timespec os_timespec;
static inline os_file_handle os_get_invalid_handle(void){ return -1; }
size_t os_getpagesize(void);
void*wamr_bsearch(const void*key,const void*base,size_t count,size_t width,
	int(*compare)(const void*,const void*));
#define bsearch wamr_bsearch
extern double trunc(double x);
extern double rint(double x);
static inline float wamr_truncf(float x){ return (float)trunc((double)x); }
static inline float wamr_rintf(float x){ return (float)rint((double)x); }
#define truncf wamr_truncf
#define rintf wamr_rintf
#endif
