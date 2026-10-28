#ifndef _KERNEL_CLOCKEVENT_H
#define _KERNEL_CLOCKEVENT_H

#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/irq.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct clockevent_device clockevent_device;
typedef void(*clockevent_handler)(clockevent_device*event);

/* A per-CPU one-shot clockevent, modelled after Linux clock_event_device. */
struct clockevent_device{
	const char*name;
	unsigned irq;
	unsigned rating;
	uint64_t frequency;
	uint64_t tick_cycles;
	uint64_t min_delta;
	uint64_t max_delta;
	int(*set_next_event)(uint64_t cycles,clockevent_device*event);
	void(*shutdown)(clockevent_device*event);
	clockevent_handler event_handler;
	/* Each CPU has its own timer, counting the clocksource's cycles. */
	bool per_cpu;
	bool registered;
	bool started;
};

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
