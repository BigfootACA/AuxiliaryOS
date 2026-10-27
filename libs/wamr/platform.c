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
