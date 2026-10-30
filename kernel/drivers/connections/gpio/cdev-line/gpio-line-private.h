/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_CONNECTIONS_GPIO_CDEV_LINE_PRIVATE_H
#define KERNEL_DRIVERS_CONNECTIONS_GPIO_CDEV_LINE_PRIVATE_H

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<fcntl.h>
#include<list.h>
#include<libfdt.h>
#include<linux/gpio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/task/poll.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/time/rtc.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/connections/gpio.h>
#include"../gpio-internal.h"
#include"../gpio-cdev.h"

#define GPIO_V2_VALID_FLAGS ((1ULL<<13)-1)
#define GPIO_V1_VALID_FLAGS ((1U<<8)-1)
#define GPIO_EVENT_BUFFER_MAX (GPIO_V2_LINES_MAX*16)

enum gpio_request_kind{
	GPIO_REQUEST_V2,
	GPIO_REQUEST_V1_HANDLE,
	GPIO_REQUEST_V1_EVENT,
};

struct gpio_request_line{
	gpio_desc*desc;
	uint64_t flags;
	uint32_t debounce_us;
	uint32_t seqno;
	uint64_t last_event_ns;
	bool last;
	bool output;
};

struct gpio_request{
	mutex io_lock;
	spinlock event_lock;
	wait_queue wait;
	gpio_chip*chip;
	task*worker;
	struct gpio_v2_line_event*events;
	unsigned count;
	unsigned event_capacity;
	unsigned event_head;
	unsigned event_used;
	uint32_t seqno;
	struct gpio_request_line lines[GPIO_V2_LINES_MAX];
	enum gpio_request_kind kind;
	bool stopping;
};

extern unsigned gpio_flags_to_internal(uint64_t flags);
extern bool gpio_values_all_zero(const uint32_t*values,size_t count);
extern int gpio_expand_config(const struct gpio_v2_line_config*cfg,unsigned count,uint64_t*flags,uint64_t*values,uint32_t*debounce,uint64_t*debounced);
extern void gpio_request_release(struct gpio_request*request);
extern int gpio_line_close(file*fo);
extern int gpio_line_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result);
extern int gpio_event_worker(void*data);
extern int gpio_line_read(
	file*fo,void*buf,size_t len,size_t*done,off_t*pos
);
extern int gpio_line_read_user(file*fo,mm_struct*mm,uintn_t buf,size_t len,size_t*done);
extern uint64_t gpio_v1_flags(uint32_t flags);

#endif
