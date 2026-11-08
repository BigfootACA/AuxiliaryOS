/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_KERNEL_PANIC_PRIVATE_H
#define KERNEL_KERNEL_PANIC_PRIVATE_H
#include<stdint.h>
#include<stdbool.h>

typedef uint64_t(*panic_counter_read)(void);

extern uintn_t panic_cpu;
extern void kernel_panic_stop_peers(void);
extern void kernel_panic_stop_this_cpu(void);
extern bool kernel_panic_reboot_requested(int seconds);
extern bool kernel_panic_delay_requested(int seconds);
extern bool kernel_panic_reboot_reset_needed(int error);
extern uint64_t kernel_panic_wait_cycles(unsigned seconds,uint64_t frequency);
extern bool kernel_panic_wait_counter(
	panic_counter_read read,uint64_t frequency,uint64_t cycles
);

#endif
