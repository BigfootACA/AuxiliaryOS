/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"
#include<platform.h>

#ifdef ARCH_VMAP_SHARED
extern bool mm_stack_test_pages;
#define STACK_THREADS 256U

static unsigned stack_depth(unsigned left){
	volatile uint8_t frame[1024];
	frame[0]=(uint8_t)left;
	frame[sizeof(frame)-1]=1;
	return left?stack_depth(left-1)+frame[sizeof(frame)-1]:frame[0];
}

static int stack_worker(void*arg){
	uintn_t at=(uintn_t)__builtin_frame_address(0);
	*(bool*)arg=at>=VIRT_VMALLOC_START&&at<VIRT_VMALLOC_END;
	task_msleep(1);
	return stack_depth(32)==32?0:EIO;
}

static int empty_worker(void*arg){
	(void)arg;
	return 0;
}

static uint64_t stack_time(void){
	uint64_t started=timer_read_tick();
	for(unsigned i=0;i<STACK_THREADS;i++){
		int code=0;
		task*t=task_create_kernel_ex("stack-time",empty_worker,NULL,TASK_PRIORITY_DEFAULT,false);
		if(!t)return UINT64_MAX;
		if(task_start(t)){
			task_free(t);
			return UINT64_MAX;
		}
		if(task_join(t,&code))return UINT64_MAX;
	}
	return (timer_read_tick()-started)*1000000U/timer_read_freq();
}
#endif

void test_stack_pages(void){
#ifdef ARCH_VMAP_SHARED
	bool before=mm_stack_test_pages,paged=false;
	int code=EIO;
	mm_stack_test_pages=true;
	size_t populated=vmalloc_populated();
	task*t=task_create_kernel_ex("stack-pages",stack_worker,&paged,TASK_PRIORITY_DEFAULT,false);
	check(t&&vmalloc_populated()>=populated+KERNEL_STACK_SIZE,"a stack of single pages is there before its thread runs");
	bool started=t&&!task_start(t);
	if(t&&!started)task_free(t);
	check(started&&!task_join(t,&code)&&!code&&paged,"a thread sleeps and goes 32 KiB deep on a stack of single pages");
	uint64_t apart=stack_time();
	mm_stack_test_pages=false;
	uint64_t together=stack_time();
	mm_stack_test_pages=before;
	check(apart!=UINT64_MAX&&together!=UINT64_MAX,"threads come and go on either kind of stack");
	log_info("%u threads: %"FMT_64" us with stacks in one run, %"FMT_64" us with stacks of single pages",
		STACK_THREADS,together,apart);
#endif
}
