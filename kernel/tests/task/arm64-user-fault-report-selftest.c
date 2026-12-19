/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "arm64-user-fault-report-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/core/debugging.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/vma.h>
#include<kernel/task/signal.h>
#include<reference/esr.h>
#include<string.h>

typedef struct fault_report_capture{
	bool fault,syndrome,registers,x0,x20,sp,far,iss;
}fault_report_capture;

static bool capture_report(log_level level,const char*str,size_t len,void*data){
	fault_report_capture*capture=data;
	(void)level;
	(void)len;
	if(strstr(str,"faulted at"))capture->fault=true;
	if(strstr(str,"user fault ESR="))capture->syndrome=true;
	if(strstr(str,"CPU General Registers"))capture->registers=true;
	if(strstr(str,"X0:")&&strstr(str,"1122334455667788"))capture->x0=true;
	if(strstr(str,"X20:")&&strstr(str,"7ffffffff47f"))capture->x20=true;
	if(strstr(str,"SP:"))capture->sp=true;
	if(strstr(str,"FAR:"))capture->far=true;
	if(strstr(str,"Abort:"))capture->iss=true;
	return true;
}

static int selftest(void){
	mm_struct*mm=mm_new(),*saved_mm;
	task*current=task_current();
	signal_state*saved_signals,*signals;
	fault_report_capture capture={0};
	cpu_context ctx={.arch=ARCH_ARM64};
	log_backend*backend;
	uintn_t address=VIRT_USER_MMAP_BASE;
	uint32_t instruction=0x4e083fe9;
	int r=EIO;
	bool reported=false;

	if(!mm)return ENOMEM;
	if(!current||mm_map_area(mm,address,PAGE_SIZE,VM_READ|VM_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)||
		mm_write_user(mm,address,&instruction,sizeof(instruction)))goto out;
	if(!(signals=signal_state_new())){r=ENOMEM;goto out;}
	saved_mm=current->mm;
	saved_signals=current->signals;
	current->mm=mm;
	current->signals=signals;
	signals->handlers->action[SIGSEGV-1].handler=0x400000;
	signals->blocked|=sigmask(SIGSEGV);
	ctx.arm64.elr=address;
	ctx.arm64.far=address+PAGE_SIZE;
	ctx.arm64.sp=0x7ffffffff3e0ULL;
	ctx.arm64.lr=0x400000024400ULL;
	ctx.arm64.x0=0x1122334455667788ULL;
	ctx.arm64.x20=0x7ffffffff47fULL;
	ctx.arm64.esr=((uint64_t)ESR_EC_LOW_EL_DATA_ABRT<<26)|
		(UINT64_C(1)<<25)|ESR_ISS_FSC_TRANSLATE_L3;
	backend=log_register_flush_cb_no_replay("arm64-fault-report",LOG_ALL,
		capture_report,&capture);
	if(backend){
		reported=arm64_report_user_fault(&ctx);
		log_flush_sync();
		if(log_unregister_flush_cb(backend))capture.fault=false;
	}
	if(reported&&(signals->pending&sigmask(SIGSEGV))&&
		signals->info[SIGSEGV-1].si_signo==SIGSEGV&&
		signals->info[SIGSEGV-1].si_code==SEGV_MAPERR&&
		capture.fault&&capture.syndrome&&capture.registers&&capture.x0&&
		capture.x20&&capture.sp&&capture.far&&capture.iss)r=0;
	else log_error("fault report: delivered=%d header=%d registers=%d x0=%d x20=%d",
		reported,capture.fault,capture.registers,capture.x0,capture.x20);
	current->signals=saved_signals;
	current->mm=saved_mm;
	signal_state_free(signals);
out:
	mm_unref(mm);
	return r;
}

REGISTER_DRIVER_SELFTEST(arm64_user_fault_report,"arm64-user-fault-report",
	"Arm64 unresolved user fault register report",selftest,SELFTEST_DEFAULT);
