/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TASK_EVENTFD_H
#define KERNEL_TASK_EVENTFD_H
#include<stdint.h>
#include<stdbool.h>
struct file;
typedef struct eventfd_listener{
	struct eventfd_listener*next;
	void(*notify)(void*data);
	void*data;
	unsigned users;
	bool attached;
}eventfd_listener;

/* Listeners run outside the counter lock and may only post a non-blocking
 * wakeup. Unsubscribe waits for callbacks already in flight. */
extern int eventfd_subscribe(struct file*file,eventfd_listener*listener);
extern void eventfd_unsubscribe(struct file*file,eventfd_listener*listener);
extern int eventfd_take(struct file*file,uint64_t*value);
extern int eventfd_signal(struct file*file,uint64_t value);
extern bool eventfd_is_file(const struct file*file);
extern struct file*eventfd_file_new(uint64_t initial);
#endif
