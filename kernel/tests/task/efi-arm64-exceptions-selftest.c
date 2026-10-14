/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-arm64-exceptions-test"
#include"../../uefi/execution/execution-private.h"
#include<arch/arm64/emulated-cpu.h>
#include<kernel/tests/selftest.h>
#include<errno.h>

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

static int state_selftest(void){
	passed=failed=0;
	state_tests();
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
	uint64_t deadline=timer_read_milliseconds()+3000;
	efi_domain_info info={0};
	do{
		(void)efi_domain_query(domain,&info);
		if(info.state==EFI_DOMAIN_DEAD)break;
		task_msleep(1);
	}while(timer_read_milliseconds()<deadline);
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
