/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_HWRNG_H
#define _KERNEL_HWRNG_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct hwrng_device hwrng_device;
typedef struct hwrng_ops hwrng_ops;

#define HWRNG_QUALITY_FULL 1024U

struct hwrng_ops{
	int(*read)(hwrng_device*rng,void*buffer,size_t maximum,size_t*actual);
	int(*read_nonblock)(hwrng_device*rng,void*buffer,size_t maximum,size_t*actual);
};

struct hwrng_device{
	const char*name;
	device*dev;
	const hwrng_ops*ops;
	void*private;
	unsigned quality;
	mutex lock;
	wait_queue idle;
	hwrng_device*next;
	unsigned readers;
	bool registered;
};

extern int hwrng_register(hwrng_device*rng);
extern int hwrng_unregister(hwrng_device*rng);
extern hwrng_device*hwrng_get(const char*name);
extern int hwrng_read(hwrng_device*rng,void*buffer,size_t length);
extern int hwrng_read_random(void*buffer,size_t length,bool nonblock);
/* Whether hardware entropy went into hwrng_read_random() already; for whether there is a device, see hwrng_raw_quality_ready(). */
extern bool hwrng_random_ready(void);
#ifdef CONFIG_FULL_SELFTEST
extern void crng_selftest_generate(uint32_t domain,const void*data,size_t length,uint8_t output[64]);
#endif
/* Exact entropy-source bytes, without the kernel DRBG. Pins the selected
 * device until IO completes; no source returns EAGAIN instead of waiting for
 * registration. Nonblocking IO never waits for the device mutex or invokes
 * a blocking-only backend; short source output is reported as EAGAIN. */
extern int hwrng_read_raw(void*buffer,size_t length,bool nonblock);
extern bool hwrng_raw_quality_ready(unsigned int minimum_quality);
extern int hwrng_read_raw_quality(void *buffer, size_t length, bool nonblock,
	unsigned int minimum_quality);

typedef void(*hwrng_observer)(void);
/* Task-context notification after inventory publication and outside locks. */
#define REGISTER_HWRNG_OBSERVER(_name,_callback) \
	INITDATA(hwrng_observer_##_name,INITDATA_HWRNG_OBSERVER,_callback)

#endif
