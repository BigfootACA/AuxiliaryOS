/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "backtrace-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/task/task.h>
#include<kernel/core/debugging.h>
#include<mmu.h>
#include<errno.h>
#include<string.h>

static unsigned passed,failed;

#if defined(__clang__)
#define BACKTRACE_TEST_NOINLINE __attribute__((noinline))
#else
#define BACKTRACE_TEST_NOINLINE __attribute__((noinline,noipa))
#endif

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static BACKTRACE_TEST_NOINLINE void backtrace_test_fault(uintn_t addr){
	asm volatile("ldr xzr, [%0]"::"r"(addr):"memory");
}

static BACKTRACE_TEST_NOINLINE void backtrace_test_middle(uintn_t addr){
	backtrace_test_fault(addr);
	asm volatile("":::"memory");
}

static BACKTRACE_TEST_NOINLINE void backtrace_test_outer(uintn_t addr){
	backtrace_test_middle(addr);
	asm volatile("":::"memory");
}

static BACKTRACE_TEST_NOINLINE int backtrace_test_capture(uintn_t*bt,size_t size){
	int cnt=stack_backtrace(0,bt,size);
	asm volatile("":::"memory");
	return cnt;
}

static bool backtrace_test_symbol_matches(const char*name){
	static const char symbol[]="backtrace_test_capture";
	static const char lto_suffix[]=".lto_priv.";
	size_t len=sizeof(symbol)-1;
	if(strncmp(name,symbol,len))return false;
	return !name[len]||!strncmp(name+len,lto_suffix,sizeof(lto_suffix)-1);
}

static int selftest(void){
	stack_frame frames[STACK_BACKTRACE_MAX+4] __attribute__((aligned(16)));
	uintn_t bt[STACK_BACKTRACE_MAX],sp;
	cpu_context ctx={.arch=ARCH_ARM64};
	kern_symbol sym;
	passed=failed=0;
	int cnt=backtrace_test_capture(bt,sizeof(bt));
	check(cnt>0&&lookup_symbol_mem(bt[0],&sym)&&backtrace_test_symbol_matches(sym.name),
		"ordinary backtrace starts at its caller");
	asm volatile("mov %0, sp":"=r"(sp));
	ctx.arm64.sp=sp;
	ctx.arm64.elr=(uintn_t)backtrace_test_fault;
	ctx.arm64.lr=(uintn_t)backtrace_test_middle+4;
	ctx.arm64.fp=(uintn_t)frames;
	for(size_t i=0;i<ARRAY_SIZE(frames);i++){
		frames[i].next.val=i+1<ARRAY_SIZE(frames)?(uintn_t)&frames[i+1]:0;
		frames[i].addr.val=(uintn_t)backtrace_test_outer+4;
	}
	uint8_t level=0;
	table_desc*desc=mmu_lookup_map(ctx.arm64.fp,&level);
	check(task_current()&&task_current()->stack,"runs on a task stack");
	check(desc&&platform_valid_address(ctx.arm64.fp,sizeof(*frames),S_IROTH),
		"read frame within a mapped block");
	log_debug("task stack mapping level: %u",level);
	check(!platform_valid_address(UINTN_MAX-7,16,S_IROTH),"reject wrapped range");
	check(stack_backtrace_context(&ctx,0,bt,sizeof(bt))==STACK_BACKTRACE_MAX,
		"bound a long frame chain");
	arm64_exception_backtrace(LOG_EMERG,&ctx);
	frames[0].next.val=0;
	check(stack_backtrace_context(&ctx,0,bt,sizeof(bt))==2&&
		bt[0]==ctx.arm64.lr-4&&bt[1]==frames[0].addr.val-4,"preserve LR and first frame");
	check(stack_backtrace_context(&ctx,1,bt,sizeof(bt))==1&&
		bt[0]==frames[0].addr.val-4,"skip exactly one frame");
	check(stack_backtrace_context(&ctx,0,NULL,0)==2,"count frames without storage");
	struct{uintn_t bt[1],guard;}short_bt={.guard=123};
	check(stack_backtrace_context(&ctx,0,short_bt.bt,sizeof(short_bt.bt))==1&&
		short_bt.guard==123,"respect output capacity");
	frames[0].addr.val=ctx.arm64.lr;
	check(stack_backtrace_context(&ctx,0,bt,sizeof(bt))==1,"skip duplicate saved LR");
	frames[0].next.val=(uintn_t)frames;
	arm64_exception_backtrace(LOG_EMERG,&ctx);
	check(stack_backtrace_context(&ctx,0,bt,sizeof(bt))==1,"stop a cyclic frame chain");
	ctx.arm64.fp=(uintn_t)frames+1;
	arm64_exception_backtrace(LOG_EMERG,&ctx);
	check(stack_backtrace_context(&ctx,0,bt,sizeof(bt))==1,"keep LR with unaligned FP");
	ctx.arm64.fp=UINTN_MAX-15;
	arm64_exception_backtrace(LOG_EMERG,&ctx);
	check(stack_backtrace_context(&ctx,0,bt,sizeof(bt))==1,
		"reject frame outside the current stack");
	ctx.arm64.fp=0;
	check(stack_backtrace_context(&ctx,0,bt,sizeof(bt))==1,
		"keep LR with a missing frame chain");
	ctx.arm64.sp=0;
	arm64_exception_backtrace(LOG_EMERG,&ctx);
	check(stack_backtrace_context(&ctx,0,bt,sizeof(bt))==1,"keep LR without known stack bounds");
	log_info("backtrace self test done: %u passed, %u failed",passed,failed);
	if(failed)return EIO;
	if(cmdline_lookup("exception_backtrace_test")>=0)backtrace_test_outer(0);
	return 0;
}

REGISTER_DRIVER_SELFTEST(
	backtrace,"backtrace","arm64 backtrace self test",selftest,SELFTEST_DEFAULT
);
