#ifndef INCLUDE_KERNEL_TIME_TIMER_H
#define INCLUDE_KERNEL_TIME_TIMER_H

#include<stdint.h>
#include<stdbool.h>
#include<time.h>

#ifdef __cplusplus
extern "C"{
#endif

extern uint64_t timer_read_freq(void);
extern uint64_t timer_read_tick(void);
extern uint64_t timer_read_milliseconds(void);
extern time_t timer_read_second(void);
extern bool timer_read_timespec(timespec*ts);
extern bool timer_is_initialized(void);
extern int kernel_clock_gettime(clockid_t clock,timespec*result);

/*
 * Start the scheduling tick on the calling cpu. Needs an interrupt
 * controller, so it runs after one has been probed, and again on every
 * secondary because the comparator and its interrupt are per cpu.
 */
extern void arch_timer_irq_init(void);
#ifdef __cplusplus
}
#endif
#endif
