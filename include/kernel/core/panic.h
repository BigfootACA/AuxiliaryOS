/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_PANIC_H
#define _KERNEL_PANIC_H

#include<stdbool.h>
#include<stdint.h>

#define KERN_PANIC_EVENT_PANICKED     (1U<<0)
#define KERN_PANIC_EVENT_CRASH_LOADED (1U<<1)

typedef void(*kern_panic_notify)(void*data,unsigned event);

extern int kern_panic_notify_register(kern_panic_notify func,void*data);
extern int kern_panic_notify_unregister(kern_panic_notify func,void*data);
extern void kern_panic_notify_all(unsigned event);
/* True from the moment any CPU enters panic; it never clears. */
extern bool kern_panic_in_progress(void);
extern void kern_panic_stop_peer(void);
#ifdef CONFIG_FULL_SELFTEST
extern void kern_panic_test_force(bool active);
extern void kern_panic_test_print(const char*reason);
#endif

/* Raw counter fallback for a panic before any clocksource is registered. */
extern bool arch_panic_counter_get(uint64_t*frequency);
extern uint64_t arch_panic_counter_read(void);

#endif
