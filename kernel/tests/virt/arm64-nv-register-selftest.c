/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "virt-nv-register-test"
#include<arch/arm64/native-virt.h>
#include<arch/arm64/hyp.h>
#include<kernel/mm/arm64-stage1.h>
#include<kernel/mm/memory.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/virt/vm.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define REGISTER_RAM UINT64_C(0x18000000)
#define REGISTER_SEED UINT64_C(0x123456789abcdef0)
#define REGISTER_TPIDR UINT64_C(0xfedcba9876543210)
#define REGISTER_LOWER UINT64_C(0x2143658701234567)
#define REGISTER_POLICY (VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_REGISTERS)
#define SCTLR_WRITE_POLICY (REGISTER_POLICY|VIRT_RUN_ARM64_NV_SCTLR_WRITES)

typedef enum register_fixture_constant{
	REGISTER_ORDER=3,
	REGISTER_PAGES=1U<<REGISTER_ORDER,
	REGISTER_ROOT=5,
	REGISTER_MIDDLE=6,
	REGISTER_LEAF=7,
	REGISTER_BUDGET_US=10000,
}register_fixture_constant;

typedef struct register_fixture{
	virt_vm*vm;
	virt_vcpu*vcpu;
	mm_pinned_region*ram;
	arm64_native_state initial;
	arm64_native_state actual;
}register_fixture;

extern char native_nv_register_start[],native_nv_register_end[];
extern char native_nv_read_sctlr[],native_nv_write_sctlr[],native_nv_read_vbar[],native_nv_write_vbar[];
extern char native_nv_read_tpidr[],native_nv_write_tpidr[],native_nv_read_tpidr_x0[];
extern char native_nv_read_tpidr_xzr[],native_nv_write_tpidr_xzr[],native_nv_read_vbar_xzr[],native_nv_write_vbar_xzr[];
extern char native_nv_read_sctlr_xzr[],native_nv_read_lower_tpidr[],native_nv_read_lower_vbar[],native_nv_register_loop[];
extern char native_nv_write_sctlr_xzr[],native_nv_sctlr_write_loop[],native_nv_write_lower_sctlr[];
extern char native_nv_zero_vbar_loop[],native_nv_write_lower_vbar[];
extern char native_nv_restore_vbar[],native_nv_restore_vbar_loop[];
static unsigned passed,failed;

static bool check(bool success,const char*message){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",message);
	return success;
}

static uint64_t address(const char*entry){
	return REGISTER_RAM+(entry-native_nv_register_start);
}

static int controls(register_fixture*f,uint64_t value){
	arm64_stage1_state logical={.regime=ARM64_STAGE1_REGIME_EL2};
	logical.registers[ARM64_STAGE1_SCTLR]=value;
	logical.registers[ARM64_STAGE1_TCR]=ARM64_STAGE1_TCR_EL2_RES1|32;
	logical.registers[ARM64_STAGE1_TTBR0]=REGISTER_RAM+REGISTER_ROOT*PAGE_SIZE;
	logical.registers[ARM64_STAGE1_MAIR]=0xff;
	arm64_stage1_nv_registers effective;
	int error=arm64_stage1_export_nv(&logical,&effective);
	if(error)return error;
	f->initial.sys[NATIVE_SCTLR]=effective.sctlr;
	f->initial.sys[NATIVE_TCR]=effective.tcr;
	f->initial.sys[NATIVE_TTBR0]=effective.ttbr0;
	f->initial.sys[NATIVE_TTBR1]=effective.ttbr1;
	f->initial.sys[NATIVE_MAIR]=effective.mair;
	return 0;
}

static int setup(register_fixture*f){
	f->ram=mm_pinned_alloc(REGISTER_ORDER);
	f->vm=virt_vm_create(VIRT_ENGINE_ARM64_NVHE,32);
	if(!f->ram||!f->vm)return errno?:ENOMEM;
	if(!(f->vcpu=virt_vcpu_create(f->vm,0)))return errno?:ENOMEM;
	void*data=mm_pinned_data(f->ram);
	size_t length=native_nv_register_end-native_nv_register_start;
	if(length>PAGE_SIZE)return E2BIG;
	memcpy(data,native_nv_register_start,length);
	uint64_t*root=data+REGISTER_ROOT*PAGE_SIZE,*middle=data+REGISTER_MIDDLE*PAGE_SIZE,*leaf=data+REGISTER_LEAF*PAGE_SIZE;
	root[0]=(REGISTER_RAM+REGISTER_MIDDLE*PAGE_SIZE)|3;
	middle[(REGISTER_RAM>>21)&511]=(REGISTER_RAM+REGISTER_LEAF*PAGE_SIZE)|3;
	for(unsigned i=0;i<REGISTER_PAGES;i++)leaf[i]=(REGISTER_RAM+i*PAGE_SIZE)|UINT64_C(0x703);
	leaf[0]|=UINT64_C(1)<<7; /* WXN tests execute genuinely readonly code. */
	virt_memory_slot slot={
		.address=REGISTER_RAM,
		.size=REGISTER_PAGES*PAGE_SIZE,
		.access=VIRT_MEMORY_READ|VIRT_MEMORY_WRITE|VIRT_MEMORY_EXECUTE,
		.backing=f->ram,
	};
	int error=virt_vm_update_slot(f->vm,0,&slot);
	if(error)return error;
	f->initial.pstate=ARM64_NATIVE_PSTATE_EL1H|UINT64_C(0x3c0);
	f->initial.sp_el1=REGISTER_RAM+REGISTER_ROOT*PAGE_SIZE;
	f->initial.sys[NATIVE_VBAR]=REGISTER_RAM+PAGE_SIZE;
	f->initial.sys[NATIVE_CPACR]=UINT64_C(3)<<20;
	f->initial.sys[NATIVE_TPIDR1]=REGISTER_LOWER;
	f->initial.tpidr_el2=REGISTER_TPIDR;
	f->initial.x[0]=REGISTER_SEED;
	f->initial.x[10]=REGISTER_SEED;
	return controls(f,ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I);
}

static int execute(register_fixture*f,const char*entry,unsigned policy,virt_exit_reason expected,virt_exit*exit){
	f->initial.pc=address(entry);
	int error=virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial));
	if(error)return error;
	for(unsigned attempt=0;attempt<64;attempt++){
		error=virt_vcpu_run_flags(f->vcpu,REGISTER_BUDGET_US,policy,exit);
		if(error)return error;
		bool preempted=exit->reason==VIRT_EXIT_INTERRUPT||
			(exit->reason==VIRT_EXIT_TIMESLICE&&expected!=VIRT_EXIT_TIMESLICE);
		if(preempted){
			/* Entry-vector grants expire on every exit. Retry these short
			 * isolated cases from their authorized initial state, rather
			 * than accidentally testing a new entry whose VBAR is zero. */
			if(entry==native_nv_restore_vbar||entry==native_nv_restore_vbar_loop){
				error=virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial));
				if(error)return error;
			}
			continue;
		}
		return virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
	}
	return ETIMEDOUT;
}

static bool completed_policy(register_fixture*f,const char*entry,unsigned policy){
	virt_exit exit={0};
	int error=execute(f,entry,policy,VIRT_EXIT_HVC,&exit);
	bool valid=!error&&exit.reason==VIRT_EXIT_HVC;
	if(!check(valid,"opted-in register execution reaches its real HVC continuation")){
		log_error(
			"NV register errno %d exit %u PC 0x%llx ESR 0x%llx",error,exit.reason,
			(unsigned long long)f->actual.pc,(unsigned long long)exit.arm64.esr
		);
	}
	return valid;
}

static bool completed(register_fixture*f,const char*entry){
	return completed_policy(f,entry,REGISTER_POLICY);
}

static void unhandled(register_fixture*f,const char*entry,unsigned policy){
	virt_exit exit={0};
	int error=execute(f,entry,policy,VIRT_EXIT_SYSREG,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(entry)&&f->actual.x[0]==f->initial.x[0]&&
		f->actual.x[10]==REGISTER_SEED&&f->actual.tpidr_el2==f->initial.tpidr_el2&&
		f->actual.sys[NATIVE_VBAR]==f->initial.sys[NATIVE_VBAR],
		"legacy, changed and lower-bank control exits preserve their original PC, operands and banks"
	);
}

static void sctlr_write_cases(register_fixture*f){
	virt_exit exit={0};
	uint64_t original=f->initial.sys[NATIVE_SCTLR];
	uint64_t canonical=ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I;
	check(
		virt_vcpu_run_flags(f->vcpu,REGISTER_BUDGET_US,VIRT_RUN_ARM64_NV_SCTLR_WRITES,&exit)==EINVAL,
		"unchanged SCTLR writes require virtual EL2"
	);
	f->initial.x[0]=canonical;
	unhandled(f,native_nv_write_sctlr,REGISTER_POLICY);
	unsigned writes_only=VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_SCTLR_WRITES;
	if(completed_policy(f,native_nv_write_sctlr,writes_only))
		check(f->actual.sys[NATIVE_SCTLR]==original&&f->actual.x[0]==canonical,"write assistance does not require read assistance");
	unhandled(f,native_nv_read_sctlr,writes_only);
	unhandled(f,native_nv_write_tpidr,writes_only);
	unhandled(f,native_nv_write_lower_sctlr,SCTLR_WRITE_POLICY);
	if(completed_policy(f,native_nv_write_sctlr,SCTLR_WRITE_POLICY))
		check(f->actual.sys[NATIVE_SCTLR]==original&&f->actual.x[0]==canonical,
			"separate opt-in executes a canonical same-value SCTLR write and preserves its operand");
	f->initial.x[0]=canonical^ARM64_STAGE1_SCTLR_C;
	unhandled(f,native_nv_write_sctlr,SCTLR_WRITE_POLICY);
	f->initial.x[0]=canonical|(UINT64_C(1)<<27);
	unhandled(f,native_nv_write_sctlr,SCTLR_WRITE_POLICY);
	f->initial.x[0]=canonical;
	unhandled(f,native_nv_write_sctlr_xzr,SCTLR_WRITE_POLICY);
	check(f->actual.sys[NATIVE_SCTLR]==original,"XZR zero write remains an architectural change and exits");
	f->initial.sys[NATIVE_SCTLR]|=UINT64_C(1)<<14;
	f->initial.x[0]=canonical;
	unhandled(f,native_nv_write_sctlr,SCTLR_WRITE_POLICY);
	f->initial.sys[NATIVE_SCTLR]=original;
	check(!controls(f,ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I),
		"restore canonical SCTLR before the masked deadline test");
	f->initial.x[0]=canonical;
	uint64_t start=timer_read_milliseconds();
	int error=execute(f,native_nv_sctlr_write_loop,SCTLR_WRITE_POLICY,VIRT_EXIT_TIMESLICE,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_TIMESLICE&&timer_read_milliseconds()-start<1000&&
		f->actual.x[20]>0&&(f->actual.pstate&UINT64_C(0x3c0))==UINT64_C(0x3c0),
		"masked loops of unchanged SCTLR writes retain the independent deadline"
	);
}

static void scalar_cases(register_fixture*f){
	virt_exit exit={0};
	check(virt_vcpu_run_flags(f->vcpu,REGISTER_BUDGET_US,VIRT_RUN_ARM64_NV_REGISTERS,&exit)==EINVAL,"register assistance requires NV");
	check(
		virt_vcpu_run_flags(f->vcpu,REGISTER_BUDGET_US,VIRT_RUN_ARM64_NV_SCTLR_WRITES,&exit)==EINVAL,
		"unchanged SCTLR write assistance requires NV"
	);
	unhandled(f,native_nv_read_sctlr,VIRT_RUN_ARM64_NV_EL2);
	unhandled(f,native_nv_read_vbar,VIRT_RUN_ARM64_NV_EL2);
	unhandled(f,native_nv_write_tpidr,VIRT_RUN_ARM64_NV_EL2);
	if(completed(f,native_nv_read_vbar))check(f->actual.x[10]==f->initial.sys[NATIVE_VBAR],"VBAR_EL2 reads its installed physical mirror");
	if(completed(f,native_nv_read_tpidr))check(f->actual.x[10]==REGISTER_TPIDR,"TPIDR_EL2 reads private vCPU storage");
	if(completed(f,native_nv_read_lower_tpidr))check(f->actual.x[10]==REGISTER_LOWER,"TPIDR_EL1 remains independent of the EL2 shadow");
	if(completed(f,native_nv_write_tpidr))check(f->actual.tpidr_el2==REGISTER_SEED&&f->actual.x[0]==REGISTER_SEED,"TPIDR writes preserve operands");
	if(completed(f,native_nv_read_tpidr_x0))check(f->actual.x[0]==REGISTER_TPIDR,"an X0 read updates the saved guest frame");
	if(completed(f,native_nv_write_tpidr_xzr))check(!f->actual.tpidr_el2,"XZR writes zero to the private EL2 thread register");
	const char*xzr[]={native_nv_read_tpidr_xzr,native_nv_read_vbar_xzr,native_nv_read_sctlr_xzr};
	for(unsigned i=0;i<ARRAY_SIZE(xzr);i++)if(completed(f,xzr[i]))
		check(f->actual.x[0]==REGISTER_SEED&&f->actual.x[10]==REGISTER_SEED,"XZR register reads discard their result");
	f->initial.x[0]=f->initial.sys[NATIVE_VBAR]|0x123;
	if(completed(f,native_nv_write_vbar))check(f->actual.sys[NATIVE_VBAR]==REGISTER_RAM+PAGE_SIZE,"identical VBAR writes normalize low bits");
	f->initial.x[0]=REGISTER_RAM+2*PAGE_SIZE;
	unhandled(f,native_nv_write_vbar,REGISTER_POLICY);
	f->initial.sys[NATIVE_VBAR]=0;
	if(completed(f,native_nv_write_vbar_xzr))check(!f->actual.sys[NATIVE_VBAR],"an identical zero vector write handles XZR");
	f->initial.sys[NATIVE_VBAR]=REGISTER_RAM+PAGE_SIZE;
	unhandled(f,native_nv_read_lower_vbar,REGISTER_POLICY);
	f->initial.x[0]=ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I;
	unhandled(f,native_nv_write_sctlr,REGISTER_POLICY);
	uint64_t physical=f->initial.sys[NATIVE_SCTLR];
	f->initial.sys[NATIVE_SCTLR]|=UINT64_C(1)<<14;
	unhandled(f,native_nv_read_sctlr,REGISTER_POLICY);
	f->initial.sys[NATIVE_SCTLR]=physical;
	sctlr_write_cases(f);
}

static void control_cases(register_fixture*f){
	const uint64_t fields[]={ARM64_STAGE1_SCTLR_M,ARM64_STAGE1_SCTLR_A,ARM64_STAGE1_SCTLR_C,
		ARM64_STAGE1_SCTLR_SA,ARM64_STAGE1_SCTLR_I,ARM64_STAGE1_SCTLR_WXN};
	for(unsigned bits=0;bits<(1U<<ARRAY_SIZE(fields));bits++){
		uint64_t canonical=ARM64_STAGE1_SCTLR_EL2_RES1;
		for(unsigned i=0;i<ARRAY_SIZE(fields);i++)if(bits&(1U<<i))canonical|=fields[i];
		if(!check(!controls(f,canonical),"construct each supported canonical SCTLR through the common converter"))break;
		if(completed(f,native_nv_read_sctlr))check(f->actual.x[10]==canonical,"hardware control reads preserve all canonical EL2 bits");
		f->initial.x[0]=canonical;
		if(completed_policy(f,native_nv_write_sctlr,SCTLR_WRITE_POLICY))
			check(f->actual.sys[NATIVE_SCTLR]==f->initial.sys[NATIVE_SCTLR]&&f->actual.x[0]==canonical,
				"unchanged writes retain every supported effective SCTLR vector and operand");
		f->initial.x[0]=canonical&~ARM64_STAGE1_SCTLR_EL2_RES1;
		if(completed_policy(f,native_nv_write_sctlr,SCTLR_WRITE_POLICY))
			check(f->actual.sys[NATIVE_SCTLR]==f->initial.sys[NATIVE_SCTLR],"ignored RES1 clearing preserves the same effective control");
		if(!bits&&completed_policy(f,native_nv_write_sctlr_xzr,SCTLR_WRITE_POLICY))
			check(f->actual.sys[NATIVE_SCTLR]==f->initial.sys[NATIVE_SCTLR],"XZR writes the unchanged all-RES1 canonical control");
	}
	check(!controls(f,ARM64_STAGE1_SCTLR_EL2_RES1|ARM64_STAGE1_SCTLR_M|ARM64_STAGE1_SCTLR_C|ARM64_STAGE1_SCTLR_I),"restore cached controls");
}

static void zero_vbar_cases(register_fixture*f){
	unsigned zero_only=VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_ZERO_VBAR;
	unsigned combined=REGISTER_POLICY|VIRT_RUN_ARM64_NV_ZERO_VBAR;
	uint64_t operand=f->initial.x[0],vector=f->initial.sys[NATIVE_VBAR];
	virt_exit exit={0};
	check(virt_vcpu_run_flags(f->vcpu,REGISTER_BUDGET_US,VIRT_RUN_ARM64_NV_ZERO_VBAR,&exit)==EINVAL,"zero-vector assistance requires NV");
	f->initial.x[0]=0;
	unhandled(f,native_nv_write_vbar,REGISTER_POLICY);
	if(completed_policy(f,native_nv_write_vbar,zero_only))
		check(!f->actual.sys[NATIVE_VBAR]&&!f->actual.x[0],"the explicit zero policy clears an installed vector without changing its operand");
	f->initial.x[0]=0x123;
	if(completed_policy(f,native_nv_write_vbar,zero_only))
		check(!f->actual.sys[NATIVE_VBAR]&&f->actual.x[0]==0x123,"ignored low vector bits normalize to zero and leave their source intact");
	if(completed_policy(f,native_nv_write_vbar_xzr,combined))
		check(!f->actual.sys[NATIVE_VBAR],"XZR clears the virtual EL2 vector with both register policies enabled");
	f->initial.x[0]=vector+PAGE_SIZE;
	unhandled(f,native_nv_write_vbar,combined);
	f->initial.x[0]=vector;
	unhandled(f,native_nv_write_vbar,zero_only);
	unhandled(f,native_nv_read_vbar,zero_only);
	unhandled(f,native_nv_write_lower_vbar,combined);
	unhandled(f,native_nv_write_tpidr,zero_only);
	unhandled(f,native_nv_read_sctlr,zero_only);
	uint64_t start=timer_read_milliseconds();
	int error=execute(f,native_nv_zero_vbar_loop,zero_only,VIRT_EXIT_TIMESLICE,&exit);
	check(!error&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0&&!f->actual.sys[NATIVE_VBAR]&&
		timer_read_milliseconds()-start<1000,"masked zero-vector loops retain independent preemption without enabling other register policies");
	f->initial.x[0]=operand;
}

static void isolation_cases(register_fixture*f){
	virt_vcpu*other=virt_vcpu_create(f->vm,1);
	if(!check(other!=NULL,"allocate another vCPU sharing the same VM"))return;
	virt_vcpu*first=f->vcpu;
	f->initial.tpidr_el2=REGISTER_TPIDR;
	if(completed(f,native_nv_read_tpidr))check(f->actual.x[10]==REGISTER_TPIDR,"first vCPU retains its private thread value");
	f->vcpu=other;
	f->initial.tpidr_el2=REGISTER_LOWER;
	if(completed(f,native_nv_read_tpidr))check(f->actual.x[10]==REGISTER_LOWER,"second vCPU has a different private thread value");
	f->vcpu=first;
	check(!virt_vcpu_get_state(first,&f->actual,sizeof(f->actual))&&f->actual.tpidr_el2==REGISTER_TPIDR,"another vCPU cannot overwrite the first bank");
	f->initial.tpidr_el2=REGISTER_TPIDR;
	virt_vcpu_unref(other);
}

static int publication_restore(register_fixture*f,bool replace,unsigned policy,virt_exit*exit){
	for(unsigned attempt=0;attempt<64;attempt++){
		virt_memory_view*view=virt_vm_memory(f->vm);
		if(!view)return EFAULT;
		int error;
		if(replace){
			virt_memory_slot slot;
			error=virt_memory_view_slot(view,0,&slot);
			if(!error)error=virt_vm_update_slot(f->vm,0,&slot);
		}else error=virt_vm_rearm_memory(f->vm,view);
		virt_memory_view_unref(view);
		if(error)return error;
		f->initial.pc=address(native_nv_restore_vbar);
		if((error=virt_vcpu_set_state(f->vcpu,&f->initial,sizeof(f->initial))))return error;
		if((error=virt_vcpu_run_flags(f->vcpu,REGISTER_BUDGET_US,policy,exit)))return error;
		if(exit->reason==VIRT_EXIT_INTERRUPT||exit->reason==VIRT_EXIT_TIMESLICE)continue;
		return virt_vcpu_get_state(f->vcpu,&f->actual,sizeof(f->actual));
	}
	return ETIMEDOUT;
}

static void restore_vbar_cases(register_fixture*f){
	unsigned restore=VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_ZERO_VBAR|VIRT_RUN_ARM64_NV_RESTORE_VBAR;
	unsigned zero=VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_ZERO_VBAR;
	uint64_t vector=f->initial.sys[NATIVE_VBAR],operand=f->initial.x[0];
	virt_exit exit={0};
	check(
		virt_vcpu_run_flags(f->vcpu,REGISTER_BUDGET_US,VIRT_RUN_ARM64_NV_RESTORE_VBAR,&exit)==EINVAL,
		"entry-vector restoration requires NV at the generic virt boundary"
	);
	f->initial.x[0]=vector|0x123;
	int error=execute(f,native_nv_restore_vbar,zero,VIRT_EXIT_SYSREG,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(native_nv_restore_vbar)+4&&!f->actual.sys[NATIVE_VBAR],
		"without a restore grant nonzero reinstallation still exits after the zero write"
	);
	if(completed_policy(f,native_nv_restore_vbar,restore|VIRT_RUN_ARM64_NV_REGISTERS))
		check(
			f->actual.sys[NATIVE_VBAR]==vector&&f->actual.x[10]==vector&&f->actual.x[0]==(vector|0x123),
			"a single entry authorizes restoring exactly its original canonical vector and preserves the source"
		);
	/* The MRS following the two writes remains a client exit without the
	 * independent read policy, proving the new flag grants writes only. */
	error=execute(f,native_nv_restore_vbar,restore,VIRT_EXIT_SYSREG,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(native_nv_restore_vbar)+8&&f->actual.sys[NATIVE_VBAR]==vector,
		"vector restore assistance does not authorize register reads"
	);
	f->initial.x[0]=vector+PAGE_SIZE;
	error=execute(f,native_nv_restore_vbar,restore,VIRT_EXIT_SYSREG,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(native_nv_restore_vbar)+4&&!f->actual.sys[NATIVE_VBAR],
		"a different nonzero vector never borrows the entry-vector grant"
	);
	f->initial.x[0]=vector;
	f->initial.sys[NATIVE_VBAR]=0;
	unhandled(f,native_nv_write_vbar,restore);
	check(!f->actual.sys[NATIVE_VBAR],"a later zero-vector entry cannot retain the preceding run's nonzero grant");
	f->initial.sys[NATIVE_VBAR]=vector;
	unsigned restore_only=VIRT_RUN_ARM64_NV_EL2|VIRT_RUN_ARM64_NV_RESTORE_VBAR;
	unhandled(f,native_nv_write_vbar_xzr,restore_only);
	unhandled(f,native_nv_write_lower_vbar,restore|VIRT_RUN_ARM64_NV_REGISTERS);
	unhandled(f,native_nv_read_lower_vbar,restore|VIRT_RUN_ARM64_NV_REGISTERS);
	uint64_t start=timer_read_milliseconds();
	error=execute(f,native_nv_restore_vbar_loop,restore,VIRT_EXIT_TIMESLICE,&exit);
	check(
		!error&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0&&timer_read_milliseconds()-start<1000&&
		(!f->actual.sys[NATIVE_VBAR]||f->actual.sys[NATIVE_VBAR]==vector),
		"a masked clear/restore loop retains the independent deadline and only its two authorized vectors"
	);
	unsigned complete=restore|VIRT_RUN_ARM64_NV_REGISTERS;
	for(unsigned replacement=0;replacement<2;replacement++){
		error=publication_restore(f,replacement!=0,complete,&exit);
		check(
			!error&&exit.reason==VIRT_EXIT_SYSREG&&f->actual.pc==address(native_nv_restore_vbar)+4&&!f->actual.sys[NATIVE_VBAR],
			"rearmed and replaced memory each force fresh client validation before a vector restore grant can take effect"
		);
		if(completed_policy(f,native_nv_restore_vbar,complete))
			check(f->actual.sys[NATIVE_VBAR]==vector,"a newly checked grant works after the first exit with the current memory view");
	}
	f->initial.x[0]=operand;
}

static int selftest(void){
	virt_engine_info info;
	int error=virt_engine_query(VIRT_ENGINE_ARM64_NVHE,&info);
	if(error)return error==ENOTSUP?ENODEV:error;
	if(!(info.features&VIRT_ENGINE_ARM64_NV_REGISTERS))return ENODEV;
	passed=failed=0;
	register_fixture*f=zalloc(sizeof(*f));
	if(!check(f!=NULL,"allocate owned native register fixture"))return ENOMEM;
	if(check(!setup(f),"create shared S1 tables, readonly code and private vCPU banks")){
		hyp_info before={0},after={0};
		uint64_t vector_before,vector_after;
		__asm__ volatile("mrs %0,vbar_el1":"=r"(vector_before));
		(void)hyp_get_info(&before);
		scalar_cases(f);
		control_cases(f);
		zero_vbar_cases(f);
		restore_vbar_cases(f);
		isolation_cases(f);
		virt_exit exit={0};
		uint64_t start=timer_read_milliseconds();
		error=execute(f,native_nv_register_loop,REGISTER_POLICY,VIRT_EXIT_TIMESLICE,&exit);
		bool bounded=!error&&exit.reason==VIRT_EXIT_TIMESLICE&&f->actual.x[20]>0&&timer_read_milliseconds()-start<1000;
		check(bounded,"masked control loops retain the deadline");
		(void)hyp_get_info(&after);
		check(!memcmp(&before,&after,sizeof(before)),"monitor controls remain intact after private register execution");
		__asm__ volatile("mrs %0,vbar_el1":"=r"(vector_after));
		check(vector_before==vector_after,"clearing a guest vector never clears the host exception vector");
	}
	virt_vcpu_unref(f->vcpu);
	virt_vm_unref(f->vm);
	mm_pinned_unref(f->ram);
	free(f);
	log_info("ARM64 NV register self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virt_nv_register,"virt-nv-register","native virtual EL2 control register banks",selftest,SELFTEST_ALLOW_ENODEV);
