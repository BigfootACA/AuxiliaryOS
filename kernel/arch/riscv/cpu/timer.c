#include<kernel/core/log.h>
#include<stdarg.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/time/clockevent.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>
#include<call.h>
#include<platform.h>

#ifndef TIMER_HZ
#define TIMER_HZ 100
#endif

static clocksource riscv_clocksource;
static clockevent_device riscv_clockevent;

static uint64_t riscv_clocksource_read(clocksource*source){
	(void)source;
	uint64_t value;
	asm volatile("csrr %0,time":"=r"(value));
	return value;
}

static int riscv_clockevent_set_next_event(
	uint64_t cycles,clockevent_device*event
){
	riscv_sbi_call call={
		.eid=RISCV_SBI_EXT_TIMER,
		.fid=RISCV_SBI_TIMER_SET,
		.a0=clocksource_read()+cycles,
	};
	(void)event;
	call=arch_sbi_call(call);
	return call.error==RISCV_SBI_SUCCESS?0:(int)call.error;
}

static void riscv_clockevent_shutdown(clockevent_device*event){
	(void)event;
	riscv_clockevent_set_next_event(UINT64_MAX,event);
}

void arch_timer_irq_init(void){
	if(!clocksource_is_initialized()){
		riscv_clocksource=(clocksource){
			.name="riscv_time",
			.read=riscv_clocksource_read,
			.frequency=1000000000,
			.rating=400,
			.mask_bits=64,
		};
		if(clocksource_register(&riscv_clocksource)!=0)
			log_print(LOG_WARNING,"register RISC-V time failed");
	}
	if(!clockevent_is_initialized()){
		riscv_clockevent=(clockevent_device){
			.name="riscv_sbi_timer",
			.rating=450,
			.frequency=clocksource_frequency(),
			.tick_cycles=MAX(clocksource_frequency()/TIMER_HZ,1),
			.min_delta=1,
			.max_delta=UINT64_MAX,
			.set_next_event=riscv_clockevent_set_next_event,
			.shutdown=riscv_clockevent_shutdown,
			.per_cpu=true,
		};
		if(clockevent_register(&riscv_clockevent)!=0)
			log_print(LOG_WARNING,"register RISC-V timer event failed");
	}
	clockevent_start_current_cpu();
}
