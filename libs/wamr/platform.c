// SPDX-License-Identifier: LGPL-3.0-or-later
#include "platform_api_vmcore.h"

int bh_platform_init(void) { return 0; }
void bh_platform_destroy(void) { }
void *os_malloc(unsigned int size) { (void)size; return NULL; }
void *os_realloc(void *p, unsigned int size) { (void)p; (void)size; return NULL; }
void os_free(void *p) { (void)p; }
int os_vprintf(const char *fmt, va_list ap) { return vfprintf(stderr, fmt, ap); }
int os_printf(const char *fmt, ...)
{
	va_list ap;
	int ret;

	va_start(ap, fmt);
	ret = os_vprintf(fmt, ap);
	va_end(ap);
	return ret;
}
static uint64 clock_us(clockid_t id)
{
	struct timespec ts;

	if (clock_gettime(id, &ts))
		return 0;
	return (uint64)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
uint64 os_time_get_boot_us(void) { return clock_us(CLOCK_MONOTONIC); }
uint64 os_time_thread_cputime_us(void) { return clock_us(CLOCK_THREAD_CPUTIME_ID); }
uint64 bh_get_tick_ms(void) { return os_time_get_boot_us() / 1000; }
int os_dumps_proc_mem_info(char *out, unsigned int size)
{
	(void)out; (void)size;
	return -1;
}
korp_tid os_self_thread(void) { return pthread_self(); }
/* No imports or native recursion; guest frames use the bounded WASM stack. */
uint8 *os_thread_get_stack_boundary(void) { return NULL; }
int os_mutex_init(korp_mutex *m) { return pthread_mutex_init(m, NULL); }
int os_mutex_destroy(korp_mutex *m) { return pthread_mutex_destroy(m); }
int os_mutex_lock(korp_mutex *m) { return pthread_mutex_lock(m); }
int os_mutex_unlock(korp_mutex *m) { return pthread_mutex_unlock(m); }
int os_cond_init(korp_cond *c) { return pthread_cond_init(c, NULL); }
int os_cond_destroy(korp_cond *c) { return pthread_cond_destroy(c); }
int os_cond_wait(korp_cond *c, korp_mutex *m) { return pthread_cond_wait(c, m); }
int os_cond_reltimedwait(korp_cond *c, korp_mutex *m, uint64 usec)
{
	struct timespec ts;
	uint64 sec = usec / 1000000;
	long nsec = (long)(usec % 1000000) * 1000;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += sec;
	ts.tv_nsec += nsec;
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000L;
	}
	return pthread_cond_timedwait(c, m, &ts);
}
int os_cond_signal(korp_cond *c) { return pthread_cond_signal(c); }
int os_cond_broadcast(korp_cond *c) { return pthread_cond_broadcast(c); }
int os_thread_create(korp_tid *tid, thread_start_routine_t start, void *arg,
		     unsigned int stack_size)
{
	pthread_attr_t attr;
	int ret;

	if (pthread_attr_init(&attr) || pthread_attr_setstacksize(&attr, stack_size)) {
		pthread_attr_destroy(&attr);
		return BHT_ERROR;
	}
	ret = pthread_create(tid, &attr, start, arg);
	pthread_attr_destroy(&attr);
	return ret ? BHT_ERROR : BHT_OK;
}
int os_thread_join(korp_tid tid, void **retval) { return pthread_join(tid, retval); }
int os_thread_detach(korp_tid tid) { return pthread_detach(tid); }
void os_thread_exit(void *retval) { pthread_exit(retval); }
size_t os_getpagesize(void) { return 4096; }
/* Usage-aware allocation handles linear memory; executable mappings fail. */
void *os_mmap(void *hint, size_t size, int prot, int flags, os_file_handle file)
{
	(void)hint; (void)size; (void)prot; (void)flags; (void)file;
	return NULL;
}
void *os_mremap(void *p, size_t old_size, size_t new_size)
{
	(void)p; (void)old_size; (void)new_size;
	return NULL;
}
void os_munmap(void *p, size_t size) { (void)p; (void)size; }
int os_mprotect(void *p, size_t size, int prot)
{
	(void)p; (void)size; (void)prot;
	return -1;
}

void *wamr_bsearch(const void *key, const void *base, size_t count, size_t width,
		   int (*compare)(const void *, const void *))
{
	const unsigned char *p = base;

	if (!width || count > SIZE_MAX / width)
		return NULL;
	while (count) {
		size_t mid = count / 2;
		const void *item = p + mid * width;
		int order = compare(key, item);

		if (!order)
			return (void *)item;
		if (order < 0) {
			count = mid;
		} else {
			p += (mid + 1) * width;
			count -= mid + 1;
		}
	}
	return NULL;
}
