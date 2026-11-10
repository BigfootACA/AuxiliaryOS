/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-arm64-exceptions-test"
#include"../../uefi/execution/execution-private.h"
#include<arch/arm64/emulated-cpu.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<string.h>
#include<reference/esr.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static void state_tests(void){
	arm64_emulated_cpu first,second;
	arm64_emulated_cpu_init(&first);
	arm64_emulated_cpu_init(&second);
	cpu_context_aarch64 frame={.sp=0x20000,.elr=0x10000,.spsr=UINT64_C(0x40000000),.daif=ARM64_EMULATED_DAIF_MASK};
	uint64_t value;
	check(!arm64_emulated_register_read(&first,&frame,ARM64_EMULATED_CPACR,&value)&&value==ARM64_EMULATED_CPACR_FP_ENABLE,
		"logical firmware enables standard FP and SIMD access");
	check(arm64_emulated_register_write(&first,&frame,ARM64_EMULATED_CPACR,0)==ENOTSUP&&
		first.registers[ARM64_EMULATED_CPACR]==ARM64_EMULATED_CPACR_FP_ENABLE,"reject unapplied FP traps without modifying logical CPU state");
	check(!arm64_emulated_register_write(&first,&frame,ARM64_EMULATED_TPIDR,0xabcdef),"write thread-owned TPIDR");
	check(!arm64_emulated_register_read(&first,&frame,ARM64_EMULATED_TPIDR,&value)&&value==0xabcdef,"read written TPIDR value");
	check(!arm64_emulated_register_read(&second,&frame,ARM64_EMULATED_TPIDR,&value)&&!value,"a second logical CPU does not share TPIDR");
	check(!arm64_emulated_register_write(&first,&frame,ARM64_EMULATED_DAIF,UINT64_MAX)&&
		first.registers[ARM64_EMULATED_DAIF]==ARM64_EMULATED_DAIF_MASK,"DAIF retains only architectural mask bits");
	check(frame.daif==ARM64_EMULATED_DAIF_MASK&&!(frame.spsr&ARM64_EMULATED_DAIF_MASK),"logical masks leave physical exception state unchanged");
	check(!arm64_emulated_register_write(&first,&frame,ARM64_EMULATED_SP_EL0,0x30000),"prepare alternate virtual stack");
	check(!arm64_emulated_register_write(&first,&frame,ARM64_EMULATED_SPSEL,0)&&frame.sp==0x30000,"select the EL0 stack bank without changing actual privilege");
	check(!arm64_emulated_register_write(&first,&frame,ARM64_EMULATED_VBAR,0x40123)&&first.registers[ARM64_EMULATED_VBAR]==0x40000,
		"VBAR ignores RES0 alignment bits");
	uint64_t vector;
	check(!arm64_emulated_exception_vector(&first,&vector)&&vector==0x40000,"EL1t exceptions select the SP0 vector group");
	first.registers[ARM64_EMULATED_DAIF]=0;
	check(!arm64_emulated_exception_enter(&first,&frame,0x02000000,0)&&frame.elr==0x40000&&frame.sp==0x20000,"exception entry switches to the EL1 stack bank");
	check(first.registers[ARM64_EMULATED_SPSR]==(UINT64_C(0x40000000)|ARM64_EMULATED_EL1T)&&
		first.registers[ARM64_EMULATED_ELR]==0x10000,"save interrupted mode PC and condition flags");
	check(first.exception_depth==1&&first.registers[ARM64_EMULATED_DAIF]==ARM64_EMULATED_DAIF_MASK,"exception entry masks logical interrupts");
	first.registers[ARM64_EMULATED_ELR]+=4;
	check(!arm64_emulated_exception_return(&first,&frame)&&frame.elr==0x10004&&frame.sp==0x30000&&!first.exception_depth,
		"ERET restores the interrupted alternate stack and guest PC");
	check(!(frame.spsr&ARM64_EMULATED_MODE_MASK)&&frame.daif==ARM64_EMULATED_DAIF_MASK,"ERET never promotes physical EL0 or changes host DAIF");
	check(!arm64_emulated_register_write(&first,&frame,ARM64_EMULATED_SPSEL,1)&&frame.sp==0x20000,"restore original live stack");
	check(!arm64_emulated_exception_vector(&first,&vector)&&vector==0x40200,"EL1h exceptions select SPx vector group");
	first.registers[ARM64_EMULATED_SPSR]=8;
	uint64_t original=frame.elr;
	check(arm64_emulated_exception_return(&first,&frame)==ENOTSUP&&frame.elr==original,"reject unsupported privilege returns before modifying context");
	arm64_emulated_cpu_init(&first);
	first.registers[ARM64_EMULATED_VBAR]=0x40000;
	for(unsigned count=0;count<ARM64_EMULATED_REPEAT_LIMIT;count++){
		frame.elr=0x10000,frame.sp=0x20000;
		check(!arm64_emulated_exception_enter(&first,&frame,0x02000000,0),"bounded repeated fault can enter guest handler");
		first.registers[ARM64_EMULATED_ELR]=0x10000;
		check(!arm64_emulated_exception_return(&first,&frame),"guest returns from bounded fault");
	}
	check(arm64_emulated_exception_enter(&first,&frame,0x02000000,0)==ELOOP,"stop a guest handler repeatedly returning to the same fault");
}

static void el2_state_tests(void){
	arm64_emulated_cpu cpu,other;
	cpu_context_aarch64 frame={.sp=0x90000,.elr=0x10000,.spsr=UINT64_C(0x40000000),.daif=ARM64_EMULATED_DAIF_MASK};
	cpu_context_aarch64 saved_frame;
	check(!arm64_emulated_cpu_init_level(&cpu,ARM64_EMULATED_LEVEL_EL2),"initialize a logical CPU with EL2 available");
	check(arm64_emulated_cpu_mode(&cpu)==ARM64_EMULATED_EL2H,"initial EL2 uses its own active stack selector");
	arm64_emulated_cpu_init(&other);
	uint64_t value=UINT64_MAX;
	check(
		arm64_emulated_register_read_level(&other,&frame,ARM64_EMULATED_LEVEL_EL2,ARM64_EMULATED_TPIDR,&value)==ENOTSUP&&value==UINT64_MAX,
		"an EL1-only CPU cannot acquire an unimplemented higher register bank"
	);
	arm64_emulated_cpu saved_cpu;
	check(!arm64_emulated_hcr_write(&cpu,ARM64_EMULATED_HCR_TGE)&&
		cpu.hcr==(ARM64_EMULATED_HCR_RW|ARM64_EMULATED_HCR_TGE),"EL2 TGE is retained and AArch64-only RW reads as one");
	memcpy(&saved_cpu,&cpu,sizeof(cpu));
	check(arm64_emulated_hcr_write(&cpu,UINT64_C(1))==ENOTSUP&&!memcmp(&cpu,&saved_cpu,sizeof(cpu)),
		"unsupported Stage2 controls cannot partially replace HCR routing");
	check(arm64_emulated_hcr_write(&other,0)==EPERM&&!other.hcr,"EL1-only callers cannot modify EL2 routing");
	check(!arm64_emulated_hcr_write(&cpu,0)&&cpu.hcr==ARM64_EMULATED_HCR_RW,"EL2 can clear TGE without changing mandatory RW");
	memcpy(&saved_cpu,&cpu,sizeof(cpu));
	check(
		arm64_emulated_cpu_init_level(&cpu,(arm64_emulated_level)3)==EINVAL&&!memcmp(&cpu,&saved_cpu,sizeof(cpu)),
		"invalid initial privilege cannot partially reset a live logical CPU"
	);
	check(
		!arm64_emulated_register_write(&cpu,&frame,ARM64_EMULATED_TPIDR,0x1111)&&
		!arm64_emulated_register_write_level(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,ARM64_EMULATED_TPIDR,0x2222),
		"EL2 may configure independent named EL1 and EL2 thread pointers"
	);
	check(
		!arm64_emulated_register_read(&cpu,&frame,ARM64_EMULATED_TPIDR,&value)&&value==0x1111&&
		!arm64_emulated_register_read_level(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,ARM64_EMULATED_TPIDR,&value)&&value==0x2222,
		"named EL1 accesses never alias EL2 state merely because the caller is at EL2"
	);
	(void)arm64_emulated_cpu_init_level(&other,ARM64_EMULATED_LEVEL_EL2);
	check(
		!arm64_emulated_register_read_level(&other,&frame,ARM64_EMULATED_LEVEL_EL2,ARM64_EMULATED_TPIDR,&value)&&!value,
		"different logical threads retain separate EL2 register banks"
	);
	check(
		!arm64_emulated_register_write(&cpu,&frame,ARM64_EMULATED_VBAR,0x40000)&&
		!arm64_emulated_register_write_level(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,ARM64_EMULATED_VBAR,0x20123)&&
		cpu.el2_registers[ARM64_EMULATED_VBAR]==0x20000,
		"EL1 and EL2 vectors retain independent aligned addresses"
	);
	check(
		!arm64_emulated_stack_write(&cpu,&frame,ARM64_EMULATED_LEVEL_EL1,0x80000)&&frame.sp==0x90000&&
		!arm64_emulated_stack_read(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,&value)&&value==0x90000,
		"preparing a future EL1 stack does not replace the live EL2 stack"
	);
	(void)arm64_emulated_register_write(&cpu,&frame,ARM64_EMULATED_SP_EL0,0x70000);
	(void)arm64_emulated_register_write(&cpu,&frame,ARM64_EMULATED_SPSEL,0);
	check(arm64_emulated_cpu_mode(&cpu)==ARM64_EMULATED_EL2T&&frame.sp==0x70000,"EL2t selects the common SP_EL0 bank");
	uint64_t vector=0;
	check(!arm64_emulated_exception_vector(&cpu,&vector)&&vector==0x20000,"EL2t uses its own SP0 synchronous vector group");
	check(
		!arm64_emulated_exception_enter(&cpu,&frame,0x02000000,0)&&frame.sp==0x90000&&frame.elr==0x20000&&
		(cpu.el2_registers[ARM64_EMULATED_SPSR]&ARM64_EMULATED_MODE_MASK)==ARM64_EMULATED_EL2T,
		"same-level EL2 exception entry parks SP0 and saves the actual interrupted EL2 mode"
	);
	cpu.el2_registers[ARM64_EMULATED_ELR]+=4;
	check(
		!arm64_emulated_exception_return(&cpu,&frame)&&frame.elr==0x10004&&frame.sp==0x70000&&
		arm64_emulated_cpu_mode(&cpu)==ARM64_EMULATED_EL2T&&!cpu.exception_depth,
		"EL2 ERET restores its alternate stack and complete logical mode"
	);
	(void)arm64_emulated_register_write(&cpu,&frame,ARM64_EMULATED_SPSEL,1);
	const arm64_emulated_mode invalid_aarch32_modes[]={ARM64_EMULATED_EL1H,ARM64_EMULATED_EL2H};
	for(unsigned i=0;i<ARRAY_SIZE(invalid_aarch32_modes);i++){
		cpu.el2_registers[ARM64_EMULATED_SPSR]=invalid_aarch32_modes[i]|ARM64_EMULATED_AARCH32;
		memcpy(&saved_cpu,&cpu,sizeof(cpu));
		memcpy(&saved_frame,&frame,sizeof(frame));
		check(
			arm64_emulated_exception_return(&cpu,&frame)==ENOTSUP&&!memcmp(&cpu,&saved_cpu,sizeof(cpu))&&
			!memcmp(&frame,&saved_frame,sizeof(frame)),"AArch32 return state cannot be mistaken for an AArch64 lower or same-level mode"
		);
	}
	cpu.el2_registers[ARM64_EMULATED_SPSR]=UINT64_C(0x80000000)|ARM64_EMULATED_EL1H|ARM64_EMULATED_IRQ_MASK;
	cpu.el2_registers[ARM64_EMULATED_ELR]=0x50000;
	(void)arm64_emulated_hcr_write(&cpu,ARM64_EMULATED_HCR_TGE);
	memcpy(&saved_cpu,&cpu,sizeof(cpu));
	memcpy(&saved_frame,&frame,sizeof(frame));
	check(
		arm64_emulated_exception_return(&cpu,&frame)==ENOTSUP&&!memcmp(&cpu,&saved_cpu,sizeof(cpu))&&
		!memcmp(&frame,&saved_frame,sizeof(frame)),"TGE rejects an EL1 return before changing any logical register or stack"
	);
	(void)arm64_emulated_hcr_write(&cpu,0);
	check(
		!arm64_emulated_exception_return(&cpu,&frame)&&frame.elr==0x50000&&frame.sp==0x80000&&cpu.sp_el2==0x90000&&
		arm64_emulated_cpu_mode(&cpu)==ARM64_EMULATED_EL1H,
		"EL2 ERET may lower to EL1 and retains the former EL2 stack for a later exception"
	);
	check(
		(frame.spsr&ARM64_EMULATED_NZCV_MASK)==UINT64_C(0x80000000)&&!(frame.spsr&ARM64_EMULATED_MODE_MASK)&&
		frame.daif==ARM64_EMULATED_DAIF_MASK&&cpu.registers[ARM64_EMULATED_DAIF]==ARM64_EMULATED_IRQ_MASK,
		"logical cross-level ERET restores guest flags without promoting physical EL0 or changing host masks"
	);
	value=UINT64_MAX;
	check(
		arm64_emulated_register_read_level(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,ARM64_EMULATED_TPIDR,&value)==EPERM&&
		value==UINT64_MAX&&arm64_emulated_stack_write(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,0xdead)==EPERM&&cpu.sp_el2==0x90000,
		"a lowered EL1 caller cannot inspect or modify its retained EL2 state"
	);
	cpu.registers[ARM64_EMULATED_SPSR]=ARM64_EMULATED_EL2H;
	memcpy(&saved_cpu,&cpu,sizeof(cpu));
	memcpy(&saved_frame,&frame,sizeof(frame));
	check(
		arm64_emulated_exception_return(&cpu,&frame)==ENOTSUP&&!memcmp(&cpu,&saved_cpu,sizeof(cpu))&&
		!memcmp(&frame,&saved_frame,sizeof(frame)),"EL1 ERET cannot raise privilege even when EL2 exists"
	);
	cpu.registers[ARM64_EMULATED_SPSR]=0x55;
	check(
		!arm64_emulated_exception_enter_level(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,0x9200000f,0x12345)&&
		frame.elr==0x20400&&frame.sp==0x90000&&cpu.registers[ARM64_EMULATED_SPSR]==0x55&&
		cpu.el2_registers[ARM64_EMULATED_ELR]==0x50000&&cpu.el2_registers[ARM64_EMULATED_FAR]==0x12345,
		"an EL1 exception routed upward uses EL2's lower-A64 vector and preserves the EL1 exception bank"
	);
	check(
		!arm64_emulated_exception_return(&cpu,&frame)&&frame.elr==0x50000&&frame.sp==0x80000,
		"EL2 returns a routed exception to the original EL1 stack"
	);
	check(!arm64_emulated_exception_enter(&cpu,&frame,0x02000000,0)&&frame.elr==0x40200,"EL1 still uses its own SPx vectors");
	check(
		!arm64_emulated_exception_enter_level(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,0x9200000f,0x12345)&&cpu.exception_depth==2&&
		!arm64_emulated_exception_return(&cpu,&frame)&&frame.elr==0x40200&&cpu.exception_depth==1&&
		!arm64_emulated_exception_return(&cpu,&frame)&&frame.elr==0x50000&&frame.sp==0x80000&&!cpu.exception_depth,
		"nested EL1 and EL2 handlers unwind through their independent saved return registers"
	);
}

static void exception_origin_tests(void){
	arm64_emulated_cpu cpu;
	(void)arm64_emulated_cpu_init_level(&cpu,ARM64_EMULATED_LEVEL_EL2);
	cpu_context_aarch64 frame={.sp=0x90000,.elr=0x10000};
	cpu.registers[ARM64_EMULATED_VBAR]=0x40000;
	cpu.el2_registers[ARM64_EMULATED_VBAR]=0x20000;
	cpu.el2_registers[ARM64_EMULATED_SPSR]=ARM64_EMULATED_EL1H;
	cpu.el2_registers[ARM64_EMULATED_ELR]=frame.elr;
	cpu.sp_el1=0x80000;
	const uint64_t hvc=((uint64_t)ESR_EC_HVC_AARCH64<<26)|(UINT64_C(1)<<25);
	const uint64_t fault=((uint64_t)ESR_EC_UNKNOWN<<26)|(UINT64_C(1)<<25);
	check(
		!arm64_emulated_exception_return(&cpu,&frame)&&arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),
		"an ordinary lower-level firmware caller has no active fault context"
	);
	check(
		!arm64_emulated_exception_enter(&cpu,&frame,fault,0)&&
		!arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),
		"an unresolved ordinary exception is distinct from a firmware hypercall"
	);
	check(
		!arm64_emulated_exception_enter_level(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,hvc,0)&&
		!arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),
		"a hypercall nested inside an unresolved fault cannot conceal the outer fault"
	);
	check(
		!arm64_emulated_exception_return(&cpu,&frame)&&!arm64_emulated_exception_return(&cpu,&frame)&&
		arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),
		"unwinding both frames restores an ordinary call context"
	);
	check(
		!arm64_emulated_exception_enter_level(&cpu,&frame,ARM64_EMULATED_LEVEL_EL2,hvc,0)&&
		arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),
		"a normal lower-to-higher hypercall retains its trusted entry origin"
	);
	cpu.el2_registers[ARM64_EMULATED_ESR]=fault;
	check(arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),"writing ESR does not erase a legitimate hypercall origin");
	uint64_t saved_pc=cpu.el2_registers[ARM64_EMULATED_ELR],saved_status=cpu.el2_registers[ARM64_EMULATED_SPSR];
	check(
		!arm64_emulated_exception_enter(&cpu,&frame,fault,0)&&!arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),
		"a new fault inside a firmware hypercall temporarily blocks normal-context services"
	);
	cpu.el2_registers[ARM64_EMULATED_ESR]=hvc;
	check(!arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),"a guest-written HVC syndrome cannot forge an exception origin");
	check(
		!arm64_emulated_exception_return(&cpu,&frame)&&arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),
		"returning from a recovered nested fault restores the outer hypercall origin"
	);
	cpu.el2_registers[ARM64_EMULATED_ELR]=saved_pc;
	cpu.el2_registers[ARM64_EMULATED_SPSR]=saved_status;
	check(!arm64_emulated_exception_return(&cpu,&frame)&&!cpu.exception_depth,"the final hypercall return releases its origin slot");
	cpu.exception_depth=ARM64_EMULATED_EXCEPTION_LIMIT+1;
	check(!arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_HYPERCALL),"invalid depths cannot index beyond the bounded origin stack");
	check(arm64_emulated_exception_return(&cpu,&frame)==EINVAL,"return rejects a corrupt depth before accessing its origin slot");
	check(!arm64_emulated_exception_only(NULL,ARM64_EMULATED_EXCEPTION_HYPERCALL),"a missing logical CPU has no valid service context");
	check(!arm64_emulated_exception_only(&cpu,ARM64_EMULATED_EXCEPTION_KIND_COUNT),"an invalid origin selector cannot authorize a context");
}

static int state_selftest(void){
	passed=failed=0;
	state_tests();
	el2_state_tests();
	exception_origin_tests();
	log_info("ARM64 thread CPU self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static void release(void*context){
	efi_domain_unref(context);
}

static void native(const char*path,bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create native exception Runtime"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare native services"))goto done;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-exception-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release);
	if(!check(child!=NULL,"create actual native exception application"))goto done;
	task*pin=task_get(child);
	if(task_start(child)){
		check(false,"start actual native exception application");
		user_task_discard(child);
	}else{
		int code=-1;
		bool joined=!task_join(child,&code);
		if(fault)check(joined&&code==128+SIGSEGV&&!pin->image_status_valid,"foreign vector or privileged ERET kills only the Runtime");
		else check(joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"BRK undefined instruction and data abort recover through guest vectors");
	}
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	if(fault)check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages,"failed exception application reclaims the entire Runtime");
	else check(
		after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"successful exception application releases its vectors stack and image"
	);
done:
	(void)efi_domain_terminate(domain);
	efi_domain_info info={0};
	{
		selftest_wait _do_wait=selftest_wait_begin("loop exit when info.state==EFI_DOMAIN_DEAD",__FILE__,__LINE__);
		do{
			(void)efi_domain_query(domain,&info);
			if(info.state==EFI_DOMAIN_DEAD)break;
			task_msleep(1);
		}while(((true) && (selftest_wait_check(&_do_wait,true,"exit_predicate=0"),true)));
	}
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"destroy native exception Runtime");
	efi_domain_unref(domain);
}

static int native_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/exception-probe.efi",FILE_READ))return ENODEV;
	file_unref(f);
	passed=failed=0;
	native("/efi/exception-probe.efi",false);
	native("/efi/exception-vector-fault.efi",true);
	native("/efi/exception-return-fault.efi",true);
	log_info("EFI ARM64 exceptions self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(arm64_thread_cpu,"arm64-thread-cpu","thread-owned logical CPU exception state",state_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(efi_arm64_exceptions,"efi-arm64-exceptions","native vectors ERET and domain isolation",native_selftest,SELFTEST_ALLOW_ENODEV);
