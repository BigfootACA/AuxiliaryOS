#ifndef _KERNEL_CLOCKEVENT_H
#define _KERNEL_CLOCKEVENT_H

#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/irq.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct clockevent_device clockevent_device;
typedef struct clockevent_cpu clockevent_cpu;
typedef void(*clockevent_handler)(clockevent_device*event);

struct clockevent_cpu{
	uint64_t tick_at;
	uint64_t armed_at;
};

/* A per-CPU one-shot clockevent, modelled after Linux clock_event_device. */
struct clockevent_device{
	const char*name;
	unsigned irq;
	unsigned rating;
	uint64_t frequency;
	uint64_t tick_cycles;
	uint64_t min_delta;
	uint64_t max_delta;
	uint64_t tick_ns;
	uint64_t arm_mult;
	uint64_t arm_max_delta;
	unsigned arm_shift;
	int(*set_next_event)(uint64_t cycles,clockevent_device*event);
	void(*shutdown)(clockevent_device*event);
	clockevent_handler event_handler;
	/* Each CPU programs its own timer in cycles at frequency. */
	bool per_cpu;
	bool registered;
	bool started;
};

extern void clockevent_configure(clockevent_device*event);
extern uint64_t clockevent_deadline_cycles(const clockevent_device*event,
	uint64_t now_ns,uint64_t at_ns);
extern int clockevent_arm(clockevent_device*event,clockevent_cpu*state,
	uint64_t now,uint64_t at);
extern int clockevent_register(clockevent_device*event);
extern int clockevent_start(clockevent_device*event);
extern int clockevent_start_current_cpu(void);
extern bool clockevent_handle_irq(void);
extern void clockevent_set_deadline(uint64_t ms);
extern clockevent_device*clockevent_get_current(void);
extern bool clockevent_is_initialized(void);

#ifdef __cplusplus
}
#endif
#endif
