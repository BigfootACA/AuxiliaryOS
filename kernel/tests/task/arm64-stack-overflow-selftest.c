/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "stack-overflow"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/fault.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<probe-access.h>
#include<errno.h>
#include<limits.h>
#include<string.h>

static unsigned stack_depth(unsigned left){
	volatile uint8_t frame[1024];
	frame[0]=(uint8_t)left;
	frame[sizeof(frame)-1]=1;
	return left?stack_depth(left-1)+frame[sizeof(frame)-1]:frame[0];
}

static int overflow_worker(void*arg){
	(void)arg;
	return (int)stack_depth(UINT_MAX);
}

/* A boot of its own (run-tests stack-overflow), which ends in the panic this asks for. */
static int stack_overflow_test(void){
	int code=0;
	task*t=task_create_kernel_ex("stack-overflow",overflow_worker,NULL,TASK_PRIORITY_DEFAULT,false);
	if(!t)return ENOMEM;
	/* Below this one is nothing mapped, and nobody else's memory. */
	uint8_t*stack=vzalloc(t->stack_len);
	if(!stack){
		task_free(t);
		return ENOMEM;
	}
	*(uint64_t*)stack=TASK_STACK_MAGIC;
	t->ctx.arm64.sp+=(uintn_t)stack-(uintn_t)t->stack;
	t->stack=stack;
	if(!task_start(t))task_join(t,&code);
	log_error("a thread went on with its stack used up");
	return EIO;
}

#define ENTRY_FAULTS 65536U

/* What an exception from the kernel costs, there and back. */
static int exception_cost_test(void){
	const uint64_t*nowhere=(const uint64_t*)(VIRT_VMALLOC_END-PAGE_SIZE);
	uint64_t value,best=UINT64_MAX;
	for(unsigned round=0;round<8;round++){
		unsigned faults=0;
		uint64_t started=timer_read_tick();
		for(unsigned i=0;i<ENTRY_FAULTS/8;i++)faults+=(unsigned)arm64_probe_read64(nowhere,&value);
		best=MIN(best,timer_read_tick()-started);
		if(faults!=ENTRY_FAULTS/8){
			log_error("an address without memory was read");
			return EIO;
		}
	}
	log_info("exception from the kernel: %"FMT_64" ns there and back",
		best*1000000000U/timer_read_freq()/(ENTRY_FAULTS/8));
	return 0;
}

REGISTER_DRIVER_SELFTEST(stack_overflow,"stack-overflow","kernel stack overflow",stack_overflow_test,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(exception_cost,"exception-cost","cost of an exception from the kernel",
	exception_cost_test,SELFTEST_DEFAULT);
