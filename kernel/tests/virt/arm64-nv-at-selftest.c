/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-nv-at-test"
#include<arch/arm64/native-virt.h>
#include<kernel/virt/vm.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define AT_RAM UINT64_C(0x10000000)
#define AT_ALIAS UINT64_C(0x30000000)
#define AT_SCTLR UINT64_C(0x30d01805)
#define AT_PAGE UINT64_C(0x703)
#define AT_AF (UINT64_C(1)<<10)
#define AT_READONLY (UINT64_C(1)<<7)
#define AT_USER (UINT64_C(1)<<6)
#define AT_PA_MASK UINT64_C(0x0000fffffffff000)
#define AT_PAR_SEED UINT64_C(0xff00000012345000)
#define AT_REGISTER_SEED UINT64_C(0x123456789abcdef0)
#define AT_POLICY (VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_AT)

typedef enum at_fixture_constant{
	AT_ORDER=3,
	AT_PAGES=1U<<AT_ORDER,
	AT_READONLY_PAGE=2,
	AT_WRITABLE_PAGE=3,
	AT_ROOT_PAGE=5,
	AT_MIDDLE_PAGE=6,
	AT_LEAF_PAGE=7,
	AT_BUDGET_US=10000,
}at_fixture_constant;

typedef struct at_fixture{
	virt_vm*vm;
	virt_vcpu*vcpu;
	mm_pinned_region*ram;
	arm64_native_state initial;
	arm64_native_state actual;
}at_fixture;

extern char native_nv_at_start[],native_nv_at_end[],native_nv_at_read[],native_nv_at_write[];
extern char native_nv_at_zero[],native_nv_at_lower[],native_nv_at_loop[];
static unsigned passed,failed;

static bool check(bool success,const char*message){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",message);
	return success;
}

static uint64_t address(const char*entry){
	return AT_RAM+(entry-native_nv_at_start);
}

static int setup(at_fixture*f){
	f->ram=mm_pinned_alloc(AT_ORDER);
	f->vm=virt_vm_create(VIRT_ENGINE_ARM64_NVHE,32);
	if(!f->ram||!f->vm)return errno?:ENOMEM;
	if(!(f->vcpu=virt_vcpu_create(f->vm,0)))return errno?:ENOMEM;
	void*data=mm_pinned_data(f->ram);
	size_t length=native_nv_at_end-native_nv_at_start;
	if(length>PAGE_SIZE)return E2BIG;
	memcpy(data,native_nv_at_start,length);
	uint64_t*root=data+AT_ROOT_PAGE*PAGE_SIZE,*middle=data+AT_MIDDLE_PAGE*PAGE_SIZE,*leaf=data+AT_LEAF_PAGE*PAGE_SIZE;
	root[0]=(AT_RAM+AT_MIDDLE_PAGE*PAGE_SIZE)|3;
	middle[0]=middle[(AT_RAM>>21)&511]=middle[(AT_ALIAS>>21)&511]=(AT_RAM+AT_LEAF_PAGE*PAGE_SIZE)|3;
	for(unsigned i=0;i<=AT_PAGES;i++)leaf[i]=(AT_RAM+i*PAGE_SIZE)|AT_PAGE;
	const unsigned first[]={0,AT_READONLY_PAGE,AT_WRITABLE_PAGE};
	const unsigned pages[]={AT_READONLY_PAGE,1,AT_PAGES-AT_WRITABLE_PAGE};
	for(unsigned i=0;i<ARRAY_SIZE(first);i++){
		virt_memory_slot slot={
			.address=AT_RAM+first[i]*PAGE_SIZE,
			.size=pages[i]*PAGE_SIZE,
			.offset=first[i]*PAGE_SIZE,
			.access=i==1?VIRT_MEMORY_READ:VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,
			.backing=f->ram,
		};
		int error=virt_vm_update_slot(f->vm,i,&slot);
		if(error)return error;
	}
	f->initial.sp_el1=AT_RAM+AT_ROOT_PAGE*PAGE_SIZE;
	f->initial.pstate=ARM64_NATIVE_PSTATE_EL1H|UINT64_C(0x3c0);
	f->initial.sys[NATIVE_SCTLR]=AT_SCTLR;
	f->initial.sys[NATIVE_TCR]=32|(UINT64_C(1)<<23);
	f->initial.sys[NATIVE_TTBR0]=AT_RAM+AT_ROOT_PAGE*PAGE_SIZE;
	f->initial.sys[NATIVE_MAIR]=0xff;
	f->initial.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	f->initial.sys[NATIVE_PAR]=AT_PAR_SEED;
	f->initial.x[0]=AT_ALIAS+AT_WRITABLE_PAGE*PAGE_SIZE+37;
	f->initial.x[10]=AT_REGISTER_SEED;
	return 0;
}

static bool rearm(at_fixture*f){
	virt_memory_view*view=virt_vm_memory(f->vm);
	int error=virt_vm_rearm_memory(f->vm,view);
	virt_memory_view_unref(view);
	return check(!error,"publish changed guest descriptors before the next native entry");
}

static int execute(at_fixture*f,const char*entry,unsigned policy,virt_exit_reason expected,virt_exit*exit){
	f->initial.pc=address(entry);
	int error=virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial));
	if(error)return error;
	for(unsigned attempt=0;attempt<64;attempt++){
		error=virt_vcpu_run_flags(f->vcpu,AT_BUDGET_US,policy,exit);
		if(error)return error;
		if(exit->reason==VIRT_EXIT_INTERRUPT)continue;
		if(exit->reason==VIRT_EXIT_TIMESLICE&&expected!=VIRT_EXIT_TIMESLICE)continue;
		return virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
	}
	return ETIMEDOUT;
}

static void completed(at_fixture*f,const char*entry,uint64_t physical,const char*message){
	virt_exit exit={0};
	int error=execute(f,entry,AT_POLICY,VIRT_EXIT_HVC,&exit);
	bool valid=!error&&exit.reason==VIRT_EXIT_HVC&&!(f->actual.x[10]&1)&&
		(f->actual.x[10]&AT_PA_MASK)==physical&&f->actual.sys[NATIVE_PAR]==f->actual.x[10]&&f->actual.x[0]==f->initial.x[0];
	if(!check(valid,message))log_error("AT completion errno %d exit %u PAR 0x%llx",error,exit.reason,(unsigned long long)f->actual.x[10]);
}

static void unhandled(at_fixture*f,const char*entry,unsigned policy,const char*message){
	virt_exit exit={0};
	int error=execute(f,entry,policy,VIRT_EXIT_SYSREG,&exit);
	bool valid=!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(entry)&&
		f->actual.x[0]==f->initial.x[0]&&f->actual.x[10]==AT_REGISTER_SEED&&f->actual.sys[NATIVE_PAR]==AT_PAR_SEED;
	if(!check(valid,message)){
		log_error(
			"AT fallback errno %d exit %u PC 0x%llx PAR 0x%llx",error,exit.reason,
			(unsigned long long)f->actual.pc,(unsigned long long)f->actual.sys[NATIVE_PAR]
		);
	}
}

static void cases(at_fixture*f){
	virt_exit exit={0};
	check(virt_vcpu_run_flags(f->vcpu,AT_BUDGET_US,VIRT_RUN_ARM64_NV_AT,&exit)==EINVAL,"AT completion requires explicit NV execution");
	unhandled(f,native_nv_at_read,VIRT_RUN_ARM64_NV_EL2,"without opt-in the original S1E2 read remains a client exit");
	completed(f,native_nv_at_read,AT_RAM+AT_WRITABLE_PAGE*PAGE_SIZE,"owned alias read reports its S1 IPA rather than nonidentity host backing");
	completed(f,native_nv_at_write,AT_RAM+AT_WRITABLE_PAGE*PAGE_SIZE,"owned alias write completes with the S1 result and original source register");
	uint64_t*leaf=mm_pinned_data(f->ram)+AT_LEAF_PAGE*PAGE_SIZE;
	leaf[AT_WRITABLE_PAGE]|=AT_USER;
	if(rearm(f))completed(f,native_nv_at_read,AT_RAM+AT_WRITABLE_PAGE*PAGE_SIZE,"NV retains its privileged interpretation of AP bit6");
	leaf[AT_WRITABLE_PAGE]=(AT_RAM+AT_WRITABLE_PAGE*PAGE_SIZE)|AT_PAGE|AT_READONLY;
	if(rearm(f)){
		unhandled(f,native_nv_at_write,AT_POLICY,"S1 write denial restores PAR and leaves the original instruction unconsumed");
		completed(f,native_nv_at_read,AT_RAM+AT_WRITABLE_PAGE*PAGE_SIZE,"S1 readonly data still permits translation for a read");
	}
	leaf[AT_WRITABLE_PAGE]=(AT_RAM+AT_WRITABLE_PAGE*PAGE_SIZE)|(AT_PAGE&~AT_AF);
	if(rearm(f))unhandled(f,native_nv_at_read,AT_POLICY,"S1 access-flag failure remains a client exit with no register mutation");
	leaf[AT_WRITABLE_PAGE]=(AT_RAM+AT_WRITABLE_PAGE*PAGE_SIZE)|AT_PAGE;
	if(!rearm(f))return;
	f->initial.x[0]=AT_ALIAS+AT_READONLY_PAGE*PAGE_SIZE;
	unhandled(f,native_nv_at_write,AT_POLICY,"successful S1 cannot bypass readonly S2 backing for a write");
	completed(f,native_nv_at_read,AT_RAM+AT_READONLY_PAGE*PAGE_SIZE,"readonly S2 backing permits a read without leaking its host PA");
	f->initial.x[0]=AT_ALIAS+AT_PAGES*PAGE_SIZE;
	unhandled(f,native_nv_at_read,AT_POLICY,"successful S1 cannot consume a translation to unowned S2 backing");
	f->initial.x[0]=AT_ALIAS+(AT_PAGES+1)*PAGE_SIZE;
	unhandled(f,native_nv_at_read,AT_POLICY,"an unmapped S1 operand preserves the original client-visible fault path");
	f->initial.x[0]=AT_REGISTER_SEED;
	completed(f,native_nv_at_zero,AT_RAM,"XZR uses address zero and never reads a saved stack slot as its operand");
	f->initial.x[0]=AT_ALIAS+AT_WRITABLE_PAGE*PAGE_SIZE;
	unhandled(f,native_nv_at_lower,AT_POLICY,"named lower-bank S1E1 translation is always returned to the client");
	uint64_t*middle=mm_pinned_data(f->ram)+AT_MIDDLE_PAGE*PAGE_SIZE;
	middle[(AT_ALIAS>>21)&511]=(AT_RAM+AT_PAGES*PAGE_SIZE)|3;
	if(rearm(f))unhandled(f,native_nv_at_read,AT_POLICY,"an unowned S1 table cannot be accessed by the EL2 helper");
	middle[(AT_ALIAS>>21)&511]=(AT_RAM+AT_LEAF_PAGE*PAGE_SIZE)|3;
	if(!rearm(f))return;
	f->initial.sys[NATIVE_SCTLR]=AT_SCTLR&~UINT64_C(4);
	unhandled(f,native_nv_at_read,AT_POLICY,"uncached execution retains full host retirement and client emulation");
	f->initial.sys[NATIVE_SCTLR]=AT_SCTLR&~UINT64_C(1);
	unhandled(f,native_nv_at_read,AT_POLICY,"MMU-off execution never uses the cached AT shortcut");
	f->initial.sys[NATIVE_SCTLR]=AT_SCTLR;
	uint64_t start=timer_read_milliseconds();
	int error=execute(f,native_nv_at_loop,AT_POLICY,VIRT_EXIT_TIMESLICE,&exit);
	uint64_t elapsed=timer_read_milliseconds()-start;
	bool bounded=!error&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0&&elapsed<1000;
	if(!check(bounded,"a continuous internally completed AT loop remains preemptible with every guest DAIF mask set")){
		log_error(
			"AT deadline errno %d exit %u PC 0x%llx iterations %llu elapsed %llu ms",error,exit.reason,
			(unsigned long long)f->actual.pc,(unsigned long long)f->actual.x[20],(unsigned long long)elapsed
		);
	}
}

static int selftest(void){
	virt_engine_info info;
	int error=virt_engine_query(VIRT_ENGINE_ARM64_NVHE,&info);
	if(error)return error==ENOTSUP?ENODEV:error;
	if(!(info.features&VIRT_ENGINE_ARM64_NV_AT))return ENODEV;
	passed=failed=0;
	at_fixture*f=zalloc(sizeof(*f));
	if(!check(f!=NULL,"allocate owned NV address-translation fixture"))return ENOMEM;
	if(check(!setup(f),"create nonidentity S2 backing and independent S1 aliases"))cases(f);
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_pinned_unref(f->ram);
	free(f);
	log_info("ARM64 NV address translation self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_nv_at,"virt-nv-at","authorized native virtual EL2 address translation",selftest,SELFTEST_ALLOW_ENODEV);
