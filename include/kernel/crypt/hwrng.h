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
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct hwrng_device hwrng_device;
typedef struct hwrng_ops hwrng_ops;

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
extern bool hwrng_random_ready(void);

#endif
