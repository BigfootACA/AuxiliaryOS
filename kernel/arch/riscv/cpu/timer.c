#include<defines.h>
#include<kernel/core/log.h>
#include<stdarg.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/time/clockevent.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/timer.h>
#include<call.h>
#include<platform.h>
#include<libfdt.h>
#include<kernel/core/sections.h>
#include<kernel/core/of.h>

#ifndef TIMER_HZ
#define TIMER_HZ 100
#endif

static clocksource riscv_clocksource;
static clockevent_device riscv_clockevent;

#if defined(CONFIG_SELFTEST)
static uint32_t (*riscv_time_test_reader)(bool high);
#endif

static uint64_t riscv_timebase(void){
	of_node cpus;
	uint32_t frequency=0;
	cpus.fdt=&fdt_address;
	cpus.node=fdt_address?fdt_path_offset(fdt_address,"/cpus"):-1;
	if(cpus.node>=0&&of_read_u32(&cpus,"timebase-frequency",&frequency)==0&&
		frequency)return frequency;
	return 1000000000;
}

uint64_t arch_read_cntfrq(void){return riscv_timebase();}
uint64_t arm_read_cntfrq(void){return riscv_timebase();}

#if defined(__riscv_xlen) && __riscv_xlen == 32
static uint32_t riscv_time_read_word(bool high){
#if defined(CONFIG_SELFTEST)
	if(riscv_time_test_reader)return riscv_time_test_reader(high);
#endif
	uint32_t value;
	asm volatile("csrr %0,%1":"=r"(value):"i"(high?0xc81:0xc01));
	return value;
}
#endif

static uint64_t riscv_time_read(void){
#if defined(__riscv_xlen) && __riscv_xlen == 32
	uint32_t high,low,after;
	do{
		high=riscv_time_read_word(true);
		low=riscv_time_read_word(false);
		after=riscv_time_read_word(true);
	}while(high!=after);
	return ((uint64_t)high<<32)|low;
#else
	uint64_t value;
#if defined(CONFIG_SELFTEST)
	if(riscv_time_test_reader)return riscv_time_test_reader(false);
#endif
	asm volatile("csrr %0,time":"=r"(value));
	return value;
#endif
}

static uint64_t riscv_clocksource_read(clocksource*source){
	(void)source;
	return riscv_time_read();
}

static riscv_sbi_call riscv_timer_set_call(uint64_t deadline){
	riscv_sbi_call call={
		.eid=RISCV_SBI_EXT_TIMER,
		.fid=RISCV_SBI_TIMER_SET,
	};
#if defined(__riscv_xlen) && __riscv_xlen == 32
	call.a0=(uint32_t)deadline;
	call.a1=(uint32_t)(deadline>>32);
#else
	call.a0=deadline;
#endif
	return call;
}

static int riscv_clockevent_set_next_event(
	uint64_t cycles,clockevent_device*event
){
	riscv_sbi_call call=riscv_timer_set_call(clocksource_read()+cycles);
	(void)event;
	call=arch_sbi_call(call);
	return call.error==RISCV_SBI_SUCCESS?0:(int)call.error;
}

#if defined(CONFIG_SELFTEST)
void riscv_timer_test_set_reader(uint32_t (*reader)(bool high)){
	riscv_time_test_reader=reader;
}

uint64_t riscv_timer_test_read_time(void){return riscv_time_read();}
riscv_sbi_call riscv_timer_test_set_call(uint64_t deadline){
	return riscv_timer_set_call(deadline);
}
#endif

static void riscv_clockevent_shutdown(clockevent_device*event){
	(void)event;
	riscv_sbi_call call={
		.eid=RISCV_SBI_EXT_TIMER,
		.fid=RISCV_SBI_TIMER_SET,
#if defined(__riscv_xlen) && __riscv_xlen == 32
		.a0 = UINT32_MAX,
		.a1 = UINT32_MAX,
#else
		.a0 = UINT64_MAX,
#endif
	};
	arch_sbi_call(call);
}

void arch_timer_irq_init(void){
	int r;
	if(!clocksource_is_initialized()){
		riscv_clocksource=(clocksource){
			.name="riscv_time",
			.read=riscv_clocksource_read,
			.frequency=riscv_timebase(),
			.rating=400,
			.mask_bits=64,
			.raw_counter=true,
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
		if((r=clockevent_register(&riscv_clockevent))!=0){
			log_printf(LOG_WARNING,"register RISC-V timer event failed: %s",strerror(r));
			return;
		}
	}
	/* SBI timer interrupts use scause 5 instead of a PLIC line. */
	riscv_clockevent.started=true;
	asm volatile("csrs sie,%0"::"r"((uintn_t)RISCV_SIE_STIE));
	clockevent_start_current_cpu();
}
