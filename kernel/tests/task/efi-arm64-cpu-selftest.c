/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-arm64-cpu-test"
#include"../../uefi/execution/arm64/cpu-state.h"
#include"../../uefi/execution/arm64/cpu-state-private.h"
#include"../../uefi/execution/execution-private.h"
#include"../../uefi/execution/boot-exit-private.h"
#include"../../kexec/arm64/handoff-private.h"
#include<kernel/firmware/efi-domain.h>
#include<kernel/mm/vma.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<platform.h>
#include<reference/current_el.h>
#include<reference/sctlr.h>
#include<errno.h>
#include"efi-arm64-cpu-features.h"

static unsigned passed,failed;
extern const uint32_t arm64_atomic_sp_instructions[];

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int apply_handoff_prepare(kexec_plan*plan,void*context){
	return kexec_arm64_prepare(plan,context);
}

static int apply_handoff_quiesce(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
	return 0;
}

static void apply_handoff_rollback(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
}

static void apply_handoff_release(kexec_plan*plan,void*context){
	(void)plan;
	kexec_arm64_handoff**handoff=context;
	kexec_arm64_release(*handoff);
	*handoff=NULL;
}

static void apply_handoff_commit(kexec_plan*plan,void*context){
	(void)plan;
	(void)context;
	panic("EFI CPU self test attempted a physical handoff");
}

static const kexec_backend_ops apply_handoff_backend={
	.name="efi-arm64-cpu-test",
	.capabilities=KEXEC_BACKEND_ARM64_CONTINUATION|KEXEC_BACKEND_EL2|
		KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|KEXEC_BACKEND_STOP_TASKS|
		KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF,
	.prepare=apply_handoff_prepare,
	.quiesce=apply_handoff_quiesce,
	.rollback=apply_handoff_rollback,
	.release=apply_handoff_release,
	.commit=apply_handoff_commit,
};

static void handoff_apply_vbar_tests(efi_domain*domain,efi_execution*image){
	mm_pinned_region*memory=mm_pinned_alloc(1);
	kexec_plan*plan=NULL;
	kexec_arm64_handoff*handoff=NULL;
	if(!check(memory!=NULL,"allocate a continuation backing for apply_handoff"))return;
	kexec_target target={
		.kind=KEXEC_ENTRY_ARM64_CONTINUATION,
		.level=KEXEC_LEVEL_EL2,
		.pc=mm_pinned_phys(memory),
		.sp=mm_pinned_phys(memory)+2*PAGE_SIZE,
	};
	plan=kexec_plan_create(&target);
	if(!check(plan!=NULL,"create an EL2 continuation for apply_handoff"))goto done;
	if(!check(!kexec_plan_preserve(plan,memory,0,2*PAGE_SIZE,
		KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE),
		"retain the continuation code and stack for apply_handoff"))goto done;
	int error=kexec_plan_prepare(plan,&apply_handoff_backend,&handoff);
	if(error==ENOTSUP){
		log_info("EFI CPU apply_handoff VBAR test skipped without EL2 ownership");
		goto done;
	}
	if(!check(!error&&handoff!=NULL,"prepare an EL2 handoff without quiescing hardware"))goto done;
	image->arm64_cpu.level=ARM64_EMULATED_LEVEL_EL2;
	const uint64_t retained=UINT64_C(0x40000);
	kexec_arm64_mmu active={
		.apply=true,
		.sctlr=KEXEC_ARM64_SCTLR_EL2_MMU_OFF,
		.tcr=KEXEC_ARM64_TCR_EL2_RES1|16,
		.vbar=retained,
	};
	const uint64_t loaders[]={0,UINT64_C(0x80000)};
	for(unsigned i=0;i<ARRAY_SIZE(loaders);i++){
		uint64_t loader=loaders[i];
		check(!efi_arm64_cpu_write(domain,ARM64_STAGE1_VBAR,loader),
			"install the loader VBAR before applying the handoff");
		check(!efi_arm64_cpu_apply_handoff(image,handoff,&active)&&
			handoff->mmu.vbar==(loader?:retained),
			loader?"apply_handoff preserves a nonzero loader VBAR":
			"apply_handoff replaces a zero loader VBAR with retained vectors");
	}
done:
	if(plan)check(!kexec_plan_destroy(plan),"release the apply_handoff continuation plan");
	mm_pinned_unref(memory);
}

static void handoff_level_tests(void){
	check(efi_boot_exit_runtime_level_supported(KEXEC_LEVEL_EL1)&&
		efi_boot_exit_runtime_level_supported(KEXEC_LEVEL_EL2),
		"retained Runtime vectors support physical EL1 and EL2 continuation");
	check(
		efi_arm64_cpu_handoff_vbar(0,UINT64_C(0x40000))==UINT64_C(0x40000)&&
		efi_arm64_cpu_handoff_vbar(UINT64_C(0x80000),UINT64_C(0x40000))==UINT64_C(0x80000),
		"handoff supplies retained vectors only for a loader with zero VBAR"
	);
	efi_execution*image=zalloc(sizeof(*image));
	cpu_context*frame=zalloc(sizeof(*frame));
	if(!check(image&&frame,"allocate CPU handoff fixtures"))goto done;
	frame->arch=ARCH_ARM64;
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create handoff profile Runtime"))goto done;
	image->domain=domain;
	for(unsigned engine=EFI_EXECUTION_EL0;engine<=EFI_EXECUTION_NATIVE;engine++){
		domain->execution=engine;
		for(unsigned level=ARM64_EMULATED_LEVEL_EL1;level<=ARM64_EMULATED_LEVEL_EL2;level++){
			image->arm64_cpu.level=level;
			kexec_target target;
			frame->arm64.elr=0x1234000;
			frame->arm64.sp=0x2345000;
			check(
				!efi_boot_exit_continuation(image,&frame->arm64,&target)&&
				target.level==(level==ARM64_EMULATED_LEVEL_EL2?KEXEC_LEVEL_EL2:KEXEC_LEVEL_EL1)&&
				target.pc==frame->arm64.elr&&target.sp==frame->arm64.sp,
				"every engine preserves the loader's current EL at ExitBootServices"
			);
		}
	}
	domain->execution=EFI_EXECUTION_EL0;
	uintn_t code=0;
	if(check(!efi_arm64_cpu_prepare(domain)&&!efi_arm64_cpu_bind(image),"bind a CPU for cached CurrentEL reads")&&check(
		efi_domain_allocate_owned(domain,efi_loader_code,1,VM_READ|VM_WRITE|VM_EXEC,&code)==EFI_SUCCESS,
		"allocate a CurrentEL instruction page"
	)){
		uint32_t instruction=UINT32_C(0xd5384240); /* mrs x0, CurrentEL */
		check(!mm_copy_to_user(domain->mm,code,&instruction,sizeof(instruction)),"install original CurrentEL instruction");
		arm64_emulated_cpu_init_level(&image->arm64_cpu,ARM64_EMULATED_LEVEL_EL2);
		efi_arm64_patch_note(image,code,instruction);
		uint32_t patched=0;
		check(!mm_copy_from_user(domain->mm,&patched,code,sizeof(patched))&&
			(patched&UINT32_C(0xffe0001f))==UINT32_C(0xd4000001),"cached CurrentEL remains a dynamic trap");
		for(unsigned level=ARM64_EMULATED_LEVEL_EL1;level<=ARM64_EMULATED_LEVEL_EL2;level++){
			image->arm64_cpu.level=level;
			frame->arm64.elr=code+4;
			frame->arm64.esr=(UINT64_C(0x15)<<26)|((patched>>5)&0xffff);
			check(efi_arm64_patch_trap(image,frame)==EXEC_FAST_DONE&&
				frame->arm64.x0==(level==ARM64_EMULATED_LEVEL_EL2?8:4)&&frame->arm64.elr==code+4,
				"one cached CurrentEL site follows EL1 and EL2 transitions");
		}
	}
	handoff_apply_vbar_tests(domain,image);
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
done:
	free(frame);
	free(image);
}

static void handoff_authorization_tests(void){
	efi_domain*domain=efi_domain_create(2,EFI_EXECUTION_EL0);
	efi_execution*image=zalloc(sizeof(*image));
	cpu_context context={.arch=ARCH_ARM64};
	if(!check(domain&&image,"allocate an unauthorized handoff fixture"))goto done;
	image->domain=domain;
	image->tpl=TPL_APPLICATION;
	arm64_emulated_cpu_init_level(&image->arm64_cpu,ARM64_EMULATED_LEVEL_EL1);
	image->arm64_cpu.exception_depth=1;
	image->arm64_cpu.exception_kinds[0]=ARM64_EMULATED_EXCEPTION_HYPERCALL;
	check(
		efi_service_boot_exit(image,task_current(),&context)&&context.arm64.x0==EFI_ACCESS_DENIED,
		"an execution without boot handoff permission cannot exit boot services"
	);
done:
	free(image);
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
}

static void table_reader_tests(efi_domain*domain,uintn_t data,uint64_t foreign){
	uintn_t copy=0;
	if(!check(
		efi_domain_allocate_owned(domain,efi_loader_data,1,VM_READ|VM_WRITE,&copy)==EFI_SUCCESS,
		"allocate a writable customer page-table root for firmware reader fallback"
	))return;
	efi_arm64_cpu_state*state;
	if(check(!efi_arm64_cpu_begin(domain,&state),"retain firmware table backing through the complete walk")){
		arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
		operations.read_authorized=efi_arm64_table_read_locked;
		const struct{
			uint64_t address;
			arm64_stage1_access access;
			arm64_stage1_level level;
		}queries[]={
			{data+5,ARM64_STAGE1_READ,ARM64_STAGE1_EL1},
			{data,ARM64_STAGE1_WRITE,ARM64_STAGE1_EL1},
			{state->root,ARM64_STAGE1_READ,ARM64_STAGE1_EL1},
			{state->root,ARM64_STAGE1_WRITE,ARM64_STAGE1_EL1},
			{foreign,ARM64_STAGE1_READ,ARM64_STAGE1_EL1},
			{data,ARM64_STAGE1_READ,ARM64_STAGE1_EL0},
			{UINT64_C(0xfffff00000000000),ARM64_STAGE1_READ,ARM64_STAGE1_EL1},
		};
		for(unsigned i=0;i<ARRAY_SIZE(queries);i++){
			arm64_stage1_translation original={0},direct={0};
			arm64_stage1_context context={.level=queries[i].level,.address_translate=true};
			int before=arm64_stage1_translate(
				&state->translation,&efi_arm64_physical_ops,state,queries[i].address,1,queries[i].access,&context,&original
			);
			int after=arm64_stage1_translate(
				&state->translation,&operations,state,queries[i].address,1,queries[i].access,&context,&direct
			);
			check(before==after&&!memcmp(&original,&direct,sizeof(original)),"retained table reads preserve every translation and fault field");
		}
		check(
			!mm_copy_to_user(domain->mm,copy,(const void*)mm_phys_to_virt(state->root),PAGE_SIZE),
			"copy the actual firmware root into writable customer backing"
		);
		arm64_stage1_state customer=state->translation;
		customer.registers[ARM64_STAGE1_TTBR0]=copy;
		const arm64_stage1_context context={.level=ARM64_STAGE1_EL1,.address_translate=true};
		for(unsigned i=0;i<2;i++){
			arm64_stage1_translation original={0},direct={0};
			int before=arm64_stage1_translate(&customer,&efi_arm64_physical_ops,state,data,1,ARM64_STAGE1_READ,&context,&original);
			int after=arm64_stage1_translate(&customer,&operations,state,data,1,ARM64_STAGE1_READ,&context,&direct);
			check(
				before==after&&!memcmp(&original,&direct,sizeof(original))&&((i==0&&!after)||(i==1&&after==EFAULT)),
				"customer roots use current physical reads and observe actual descriptor mutations"
			);
			uint64_t descriptor=0;
			check(!mm_copy_to_user(domain->mm,copy,&descriptor,sizeof(descriptor)),"revoke the customer root descriptor without a cached replacement");
		}
		uint64_t descriptor=0;
		check(
			efi_arm64_table_read_locked(state,foreign,&descriptor,sizeof(descriptor))==EFAULT&&
			efi_arm64_table_read_locked(state,data,&descriptor,sizeof(descriptor))==0,
			"non-table addresses retain physical ownership authorization"
		);
		check(
			efi_arm64_table_read_locked(NULL,state->root,&descriptor,sizeof(descriptor))==EFAULT&&
			efi_arm64_table_read_locked(state,state->root,NULL,sizeof(descriptor))==EFAULT,
			"invalid locked reader inputs never dereference backing"
		);
		efi_arm64_cpu_end(state);
	}
	check(efi_domain_free_owned(domain,copy,1)==EFI_SUCCESS,"release the writable customer root");
}

static void unsupported_instruction_test(efi_domain*domain,efi_domain*other){
	uintn_t code=0;
	bool allocated=check(
		efi_domain_allocate_owned(domain,efi_loader_code,1,VM_READ|VM_WRITE|VM_EXEC,&code)==EFI_SUCCESS,
		"allocate an actual pinned instruction page for exception syndrome validation"
	);
	if(!allocated)return;
	efi_execution*image=zalloc(sizeof(*image));
	if(!check(image!=NULL,"allocate a bound execution fixture for protected instruction reads")){
		(void)efi_domain_free_owned(domain,code,1);
		return;
	}
	image->domain=domain;
	uintn_t foreign=0;
	bool foreign_allocated=check(
		efi_domain_allocate_owned(other,efi_loader_code,1,VM_READ|VM_EXEC,&foreign)==EFI_SUCCESS,
		"allocate executable code in a different Runtime"
	);
	uint32_t instruction=UINT32_C(0x7dc00020); /* reserved SIMD width */
	check(!mm_copy_to_user(domain->mm,code,&instruction,sizeof(instruction)),"populate a real reserved instruction");
	efi_arm64_cpu_state*state;
	if(check(!efi_arm64_cpu_begin(domain,&state),"lock the firmware CPU state for a translated instruction test")){
		image->arm64_translation_state=state;
		uint32_t fetched=0;
		check(
			!efi_arm64_cpu_fetch_instruction(image,code,&fetched)&&fetched==instruction,
			"fetch the owned instruction from its actual mapped RX view"
		);
		check(
			efi_arm64_cpu_fetch_instruction(image,code+1,&fetched)==EFAULT&&
			efi_arm64_cpu_fetch_instruction(NULL,code,&fetched)==EINVAL&&
			efi_arm64_cpu_fetch_instruction(image,code,NULL)==EINVAL,
			"instruction fetch rejects bad alignment and invalid bound arguments"
		);
		if(foreign_allocated)check(
			efi_arm64_cpu_fetch_instruction(image,foreign,&fetched)==EFAULT,
			"another Runtime's executable allocation is not an instruction source"
		);
		image->domain=other;
		check(
			efi_arm64_cpu_fetch_instruction(image,code,&fetched)==EINVAL,
			"a mismatched CPU attachment never selects another Runtime's view"
		);
		image->domain=domain;
		cpu_context_aarch64 frame={
			.elr=code,
			.far=UINT64_C(0xfffff00000000000),
			.esr=UINT64_C(0x92000044),
		};
		int error=efi_arm64_native_map_locked(state,code,ARM64_STAGE1_READ|ARM64_STAGE1_EXECUTE,NULL);
		if(check(!error,"map the actual instruction in its cached execution view")){
			check(
				efi_arm64_emulate_memory_locked(state,&frame)==ENOSYS&&frame.esr==UINT64_C(0x02000000)&&!frame.far&&frame.elr==code,
				"undefined instruction syndrome retains IL32 and clears data-abort ISS/FAR without advancing PC"
			);
			instruction=UINT32_C(0xf8200022); /* LDADD X0,X2,[X1] */
			uint64_t value=7,observed=0;
			check(
				!mm_copy_to_user(domain->mm,code,&instruction,sizeof(instruction))&&
				!mm_copy_to_user(domain->mm,code+128,&value,sizeof(value)),"prepare an actual owned LSE instruction and operand"
			);
			frame=(cpu_context_aarch64){.elr=code,.x0=1,.x1=code+128,.x2=UINT64_MAX,.esr=UINT64_C(0x02000000)};
			check(
				!efi_arm64_emulate_atomic_locked(state,&frame)&&frame.x2==7&&frame.elr==code+4&&
				!mm_copy_from_user(domain->mm,&observed,code+128,sizeof(observed))&&observed==8,
				"Undefined LSE on a v8.0 host executes against owned identity backing"
			);
			frame=(cpu_context_aarch64){.elr=code,.x0=1,.x1=code+129,.x2=UINT64_MAX,.esr=UINT64_C(0x02000000)};
			check(
				efi_arm64_emulate_atomic_locked(state,&frame)==EFAULT&&frame.elr==code&&frame.x2==UINT64_MAX&&
				frame.esr==UINT64_C(0x92000061)&&frame.far==code+129,
				"Undefined atomics report an actual Data Abort with write/alignment syndrome for invalid operands"
			);
			value=7;
			check(
				!mm_copy_to_user(domain->mm,code,arm64_atomic_sp_instructions,3*sizeof(uint32_t))&&
				!mm_copy_to_user(domain->mm,code+136,&value,sizeof(value)),"prepare an exclusive store through a different SP base"
			);
			frame=(cpu_context_aarch64){.elr=code,.x0=code+136,.x1=1,.sp=code+136,.esr=UINT64_C(0x92000004)};
			check(
				efi_arm64_emulate_atomic_locked(state,&frame)==EFAULT&&frame.elr==code+8&&frame.x2==7&&frame.x3==8&&
				frame.esr==UINT64_C(0x9a000000)&&!frame.far&&
				!mm_copy_from_user(domain->mm,&observed,code+136,sizeof(observed))&&observed==7,
				"STXR checks its own SP base and reports SP alignment at the actual store PC without writing backing"
			);
		}
		efi_arm64_cpu_end(state);
		efi_arm64_cpu_features_test(image,code,check);
	}
	check(efi_domain_protect_owned(domain,code,1,efi_loader_code,VM_READ|VM_WRITE)==EFI_SUCCESS,"remove instruction execute permission");
	uint32_t fetched=0;
	check(efi_arm64_cpu_fetch_instruction(image,code,&fetched)==EFAULT,"current NX protection rejects instruction fetch despite readable backing");
	uint32_t retained=0;
	check(!mm_copy_from_user(domain->mm,&retained,code,sizeof(retained)),"capture the actual bytes before returning code to its arena");
	check(efi_domain_free_owned(domain,code,1)==EFI_SUCCESS,"return the instruction allocation to conventional ownership");
	check(!efi_arm64_cpu_fetch_instruction(image,code,&fetched)&&fetched==retained,
		"conventional physical instruction storage remains available until its Runtime ends");
	free(image);
	if(foreign_allocated)check(efi_domain_free_owned(other,foreign,1)==EFI_SUCCESS,"release the independent instruction allocation");
}

static void physical_element_tests(efi_domain*domain,uint64_t foreign){
	uintn_t address=0;
	bool allocated=check(
		efi_domain_allocate_owned(domain,efi_loader_data,2,VM_READ|VM_WRITE,&address)==EFI_SUCCESS,
		"allocate real backing for batched physical element transfers"
	);
	if(!allocated)return;
	uint64_t pattern[8],copied[8];
	for(unsigned i=0;i<ARRAY_SIZE(pattern);i++)pattern[i]=UINT64_C(0x123456789abcde00)+i;
	efi_arm64_cpu_state*state;
	if(check(!efi_arm64_cpu_begin(domain,&state),"lock the CPU state for physical transfer coverage")){
		const unsigned sizes[]={1,2,4,8,16};
		for(unsigned i=0;i<ARRAY_SIZE(sizes);i++){
			memzero(copied,sizeof(copied));
			uint64_t at=address+PAGE_SIZE-16;
			check(
				!efi_arm64_physical_elements(state,at,pattern,sizeof(pattern),sizes[i],0,true)&&
				!efi_arm64_physical_elements(state,at,copied,sizeof(copied),sizes[i],0,false)&&
				!memcmp(pattern,copied,sizeof(pattern)),"batch each scalar/vector width across an actual page boundary"
			);
		}
		check(
			!efi_arm64_physical_elements(state,address+PAGE_SIZE-3,pattern,32,8,3,true)&&
			!efi_arm64_physical_elements(state,address+PAGE_SIZE-3,copied,32,8,3,false)&&!memcmp(pattern,copied,32),
			"partial first/last elements retain their byte position across page fragments"
		);
		check(efi_arm64_physical_elements(state,foreign,copied,8,8,0,false)==EFAULT,"batched reads reject another Runtime's physical backing");
		check(
			efi_arm64_physical_elements(state,address,copied,8,3,0,false)==EINVAL&&
			efi_arm64_physical_elements(state,address,copied,8,8,8,false)==EINVAL&&
			efi_arm64_physical_elements(state,address,copied,65,8,0,false)==EINVAL,
			"reject invalid element widths, offsets and unbounded transfers before copying"
		);
		const unsigned atomic_sizes[]={1,2,4,8,16};
		for(unsigned i=0;i<ARRAY_SIZE(atomic_sizes);i++){
			uint64_t expected[2]={0},desired[2]={17,19},observed[2]={0};
			bool exchanged=false;
			unsigned size=atomic_sizes[i];
			int error=efi_arm64_physical_copy(state,address,expected,size,false);
			if(!error)error=efi_arm64_physical_compare_exchange(state,address,size,expected,desired,&exchanged);
			if(!error)error=efi_arm64_physical_copy(state,address,observed,size,false);
			check(!error&&exchanged&&!memcmp(desired,observed,size),"real owned physical atomics exchange each scalar/pair width");
			expected[0]^=UINT64_C(0xff);
			exchanged=true;
			check(
				!efi_arm64_physical_compare_exchange(state,address,size,expected,desired,&exchanged)&&!exchanged&&
				!memcmp(expected,observed,size),"a mismatching owned CAS returns actual bytes without replacing them"
			);
		}
		bool exchanged=false;
		check(
			efi_arm64_physical_compare_exchange(state,address+1,8,pattern,copied,&exchanged)==EFAULT&&
			efi_arm64_physical_compare_exchange(state,foreign,8,pattern,copied,&exchanged)==EFAULT,
			"physical atomics reject misalignment and foreign backing before accessing memory"
		);
		efi_arm64_cpu_end(state);
	}
	check(efi_domain_protect_owned(domain,address+PAGE_SIZE,1,efi_loader_data,VM_READ)==EFI_SUCCESS,"protect the second transfer page");
	if(!efi_arm64_cpu_begin(domain,&state)){
		check(efi_arm64_physical_elements(state,address+PAGE_SIZE,pattern,32,1,0,true)==EFAULT,"batched stores retain current readonly protection");
		bool exchanged=false;
		check(
			efi_arm64_physical_compare_exchange(state,address+PAGE_SIZE,8,pattern,copied,&exchanged)==EFAULT,
			"even mismatching atomic comparisons require writable backing"
		);
		efi_arm64_cpu_end(state);
	}
	uint64_t retained=0;
	check(!mm_copy_from_user(domain->mm,&retained,address,sizeof(retained)),"capture bytes before returning transfer backing to conventional ownership");
	check(efi_domain_free_owned(domain,address,2)==EFI_SUCCESS,"return physical transfer backing to conventional ownership");
	if(!efi_arm64_cpu_begin(domain,&state)){
		check(!efi_arm64_physical_elements(state,address,copied,8,8,0,false)&&copied[0]==retained,
			"batched transfers retain access to conventional physical bytes");
		bool exchanged=false;
		uint64_t expected=retained,desired=retained;
		check(!efi_arm64_physical_compare_exchange(state,address,8,&expected,&desired,&exchanged)&&exchanged,
			"physical atomics remain valid on retained conventional memory");
		efi_arm64_cpu_end(state);
	}
}

static void firmware_call_tests(efi_domain*domain){
	uintn_t code=0;
	cpu_context*context=NULL,*expected=NULL;
	if(!check(
		efi_domain_allocate_owned(domain,efi_loader_code,1,VM_READ|VM_WRITE|VM_EXEC,&code)==EFI_SUCCESS,
		"allocate an owned firmware-call instruction page"
	))return;
	efi_execution*image=zalloc(sizeof(*image));
	if(!check(image!=NULL,"allocate a firmware-call execution fixture"))goto done;
	image->domain=domain;
	if(!check(!efi_arm64_cpu_bind(image),"bind the firmware-call fixture to its Runtime"))goto release;
	context=zalloc(sizeof(*context));
	expected=zalloc(sizeof(*expected));
	if(!check(context&&expected,"allocate firmware-call contexts without consuming the kernel stack"))goto release;
	const uint32_t instructions[]={UINT32_C(0xd4000003),UINT32_C(0xd4000002)}; /* SMC #0, HVC #0 */
	const uint64_t identifiers[]={UINT64_C(0xc3000001),UINT64_C(0x83000001),UINT64_C(0x84000009),UINT64_MAX};
	for(unsigned operation=0;operation<ARRAY_SIZE(instructions);operation++){
		check(!mm_copy_to_user(domain->mm,code,&instructions[operation],sizeof(uint32_t)),"populate an actual SMCCC instruction");
		for(unsigned call=0;call<ARRAY_SIZE(identifiers);call++){
			memzero(context,sizeof(*context));
			context->arch=ARCH_ARM64;
			context->arm64.elr=code;
			context->arm64.esr=UINT64_C(0x02000000);
			for(unsigned reg=0;reg<ARRAY_SIZE(context->arm64.gregs);reg++)context->arm64.gregs[reg]=UINT64_C(0x9876543200)+reg;
			context->arm64.x0=identifiers[call];
			*expected=*context;
			expected->arm64.x0=UINT64_MAX;
			expected->arm64.elr+=sizeof(uint32_t);
			check(
				efi_execution_emulate_register(image,context)&&!memcmp(context,expected,sizeof(*context)),
				"unsupported OEM, reset and unknown calls advance only PC and return NOT_SUPPORTED in X0"
			);
		}
	}
	const uint32_t rejected[]={UINT32_C(0xd4000023),UINT32_C(0xd4000022),UINT32_C(0xd4000001)};
	for(unsigned i=0;i<ARRAY_SIZE(rejected);i++){
		check(!mm_copy_to_user(domain->mm,code,&rejected[i],sizeof(uint32_t)),"populate a non-SMCCC exception instruction");
		memzero(context,sizeof(*context));
		context->arch=ARCH_ARM64;
		context->arm64.elr=code;
		context->arm64.esr=UINT64_C(0x02000000);
		*expected=*context;
		check(!efi_execution_emulate_register(image,context)&&!memcmp(context,expected,sizeof(*context)),
			"nonzero immediates and SVC retain their original exception context");
	}
	check(!mm_copy_to_user(domain->mm,code,&instructions[0],sizeof(uint32_t)),"restore the owned SMC instruction");
	context->arm64.esr=UINT64_C(0x92000004);
	check(!efi_execution_emulate_register(image,context)&&context->arm64.elr==code,"a memory fault is never treated as a firmware call");
	check(efi_domain_protect_owned(domain,code,1,efi_loader_data,VM_READ|VM_WRITE)==EFI_SUCCESS,"revoke firmware-call execute permission");
	context->arm64.esr=UINT64_C(0x02000000);
	check(!efi_execution_emulate_register(image,context)&&context->arm64.elr==code,"nonexecutable SMCCC bytes are never decoded");
release:
	free(context);
	free(expected);
	free(image);
done:
	check(efi_domain_free_owned(domain,code,1)==EFI_SUCCESS,"release the firmware-call instruction allocation");
}

static void model_tests(void){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	efi_domain*other=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain&&other,"create independent firmware CPU domains"))goto done;
	if(!check(!efi_arm64_cpu_prepare(domain)&&!efi_arm64_cpu_prepare(other),"create owned immutable identity tables"))goto done;
	uint64_t root=0,foreign_root=0,control=0,par=0;
	check(!efi_arm64_cpu_read(domain,ARM64_STAGE1_TTBR0,&root)&&!efi_arm64_cpu_read(other,ARM64_STAGE1_TTBR0,&foreign_root)&&
		root&&foreign_root&&root!=foreign_root,"Runtimes expose different physical table roots");
	mm_struct*mm=efi_domain_mm_get(domain);
	uint64_t descriptor=0;
	check(mm&&!mm_copy_from_user(mm,&descriptor,root,sizeof(descriptor))&&(descriptor&1),"firmware table root is readable in the owning Runtime");
	check(mm&&mm_copy_to_user(mm,root,&descriptor,sizeof(descriptor))==EFAULT,"guest cannot overwrite the firmware identity table");
	check(efi_domain_free_pages(domain,root,1)==EFI_NOT_FOUND&&efi_domain_free_pool(domain,root)==EFI_INVALID_PARAMETER,
		"FreePages and FreePool reject object-owned table backing");
	uintn_t address=0;
	if(!check(efi_domain_allocate_owned(domain,efi_loader_data,1,VM_READ|VM_WRITE,&address)==EFI_SUCCESS,"allocate ordinary firmware data")){
		mm_unref(mm);
		goto done;
	}
	check(!efi_arm64_cpu_translate(domain,address+5,ARM64_STAGE1_READ,ARM64_STAGE1_EL1,&par)&&!(par&1)&&
		(par&UINT64_C(0x0000fffffffff000))==address,"refresh identity tables after allocation and preserve actual PA");
	check(!efi_arm64_cpu_translate(domain,address,ARM64_STAGE1_WRITE,ARM64_STAGE1_EL1,&par)&&!(par&1),"writable firmware data translates for EL1");
	check(efi_domain_protect_owned(domain,address,1,efi_loader_data,VM_READ)==EFI_SUCCESS,"protect allocated data against writes");
	check(!efi_arm64_cpu_translate(domain,address,ARM64_STAGE1_WRITE,ARM64_STAGE1_EL1,&par)&&(par&1),"AT observes changed page permissions");
	check(!efi_arm64_cpu_translate(domain,foreign_root,ARM64_STAGE1_READ,ARM64_STAGE1_EL1,&par)&&(par&1),"another Runtime's tables are inaccessible");
	check(!efi_arm64_cpu_translate(domain,address,ARM64_STAGE1_READ,ARM64_STAGE1_EL0,&par)&&(par&1),"firmware pages use privileged EL1 descriptors");
	table_reader_tests(domain,address,foreign_root);
	check(efi_arm64_cpu_write(domain,ARM64_STAGE1_TTBR0,foreign_root)==EFAULT,"native backend rejects foreign page-table backing");
	uint64_t preserved=0;
	check(!efi_arm64_cpu_read(domain,ARM64_STAGE1_TTBR0,&preserved)&&preserved==root,"rejected register changes leave the firmware regime intact");
	kexec_target target={0};
	kexec_arm64_mmu pending={0};
	uint64_t host=arm_read_sctlr_el1().value;
	check(!efi_arm64_cpu_read(domain,ARM64_STAGE1_SCTLR,&control)&&(control&ARM64_STAGE1_SCTLR_M),"firmware advertises its initial enabled MMU");
	uint64_t reserved=ARM64_STAGE1_SCTLR_NO_AA32_EL0_RES1;
	check((control&reserved)==reserved,"AArch64-only EL0 firmware advertises SCTLR ITD and SED as RES1");
	check(!efi_arm64_cpu_write(domain,ARM64_STAGE1_SCTLR,control&~reserved)&&
		!efi_arm64_cpu_read(domain,ARM64_STAGE1_SCTLR,&preserved)&&preserved==control,
		"attempts to clear architecturally RES1 control fields preserve their readback");
	check(arm_read_sctlr_el1().value==host,"RES1 normalization never changes the host control register");
	uintn_t code=0;
	bool allocated=efi_domain_allocate_owned(domain,efi_loader_code,1,VM_READ|VM_EXEC,&code)==EFI_SUCCESS;
	check(
		allocated&&efi_domain_protect_owned(domain,address,1,efi_loader_data,VM_READ|VM_WRITE)==EFI_SUCCESS,
		"prepare authorized code and stack for a pending handoff snapshot"
	);
	target=(kexec_target){.kind=KEXEC_ENTRY_ARM64_CONTINUATION,.level=KEXEC_LEVEL_EL1,.pc=code,.sp=address+PAGE_SIZE};
	check(
		allocated&&!efi_arm64_cpu_handoff(domain,&target,&pending,NULL)&&pending.apply&&target.translated&&
		pending.ttbr0==root&&pending.sctlr==control,"rejected MMU writes leave the firmware regime as the handoff state"
	);
	check(!efi_arm64_cpu_write(domain,ARM64_STAGE1_SCTLR,control&~ARM64_STAGE1_SCTLR_M),"disable only the simulated firmware MMU");
	check(
		allocated&&!efi_arm64_cpu_handoff(domain,&target,&pending,NULL)&&pending.apply&&!target.translated&&
		pending.ttbr0==root&&pending.sctlr==(control&~ARM64_STAGE1_SCTLR_M),"capture pending MMU-off state without touching real registers"
	);
	check(!efi_arm64_cpu_translate(domain,address+7,ARM64_STAGE1_READ,ARM64_STAGE1_EL1,&par)&&!(par&1),"MMU-off firmware still uses physical identity");
	check(!efi_arm64_cpu_translate(domain,foreign_root,ARM64_STAGE1_READ,ARM64_STAGE1_EL1,&par)&&(par&1),"MMU-off cannot bypass Runtime ownership");
	check(!efi_arm64_cpu_write(domain,ARM64_STAGE1_SCTLR,control)&&arm_read_sctlr_el1().value==host,"firmware control writes leave host SCTLR unchanged");
	check(
		allocated&&!efi_arm64_cpu_handoff(domain,&target,&pending,NULL)&&pending.apply&&target.translated&&
		target.physical_pc==code&&target.physical_sp==address+PAGE_SIZE&&pending.sctlr==control,
		"the latest successful register write replaces the pending EBS snapshot"
	);
	check(
		allocated&&efi_arm64_cpu_handoff(domain,&target,&pending,domain->memory)==EFAULT,
		"reject a transition island whose data pages cannot execute in the pending regime"
	);
	if(allocated)check(efi_domain_free_owned(domain,code,1)==EFI_SUCCESS,"release pending-handoff test code");
	check(efi_domain_free_owned(domain,address,1)==EFI_SUCCESS,"release firmware data allocation");
	check(!efi_arm64_cpu_translate(domain,address,ARM64_STAGE1_READ,ARM64_STAGE1_EL1,&par)&&!(par&1)&&
		(par&ARM64_STAGE1_PA_MASK&~(uint64_t)(PAGE_SIZE-1))==address,"retain the physical identity leaf after returning an allocation to conventional memory");
	unsupported_instruction_test(domain,other);
	physical_element_tests(domain,foreign_root);
	firmware_call_tests(domain);
	efi_domain_begin_abort(domain);
	check(efi_arm64_cpu_resume(domain)==ECANCELED,"Runtime retirement cancels native activation before changing hardware");
	mm_unref(mm);
done:
	if(domain)check(!efi_domain_destroy(domain),"destroy primary firmware CPU domain");
	if(other)check(!efi_domain_destroy(other),"destroy independent firmware CPU domain");
	efi_domain_unref(domain);
	efi_domain_unref(other);
}

static int selftest(void){
	passed=failed=0;
	handoff_level_tests();
	handoff_authorization_tests();
	model_tests();
	log_info("EFI ARM64 CPU self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static void release_domain(void*context){
	efi_domain_unref(context);
}

static void native(const char*path,bool fault){
	efi_domain*domain=efi_domain_create(10,EFI_EXECUTION_EL0);
	if(!check(domain!=NULL,"create a Runtime for native firmware MMU instructions"))return;
	if(!check(!efi_execution_tables_create(domain),"prepare native EFI services"))goto done;
	efi_domain_info before={0},after={0};
	(void)efi_domain_query(domain,&before);
	char*argv[]={(char*)path,NULL};
	task*child=user_task_create_format_args("efi-mmu-probe",path,argv,NULL,"efi-arm64",efi_domain_ref(domain),release_domain);
	if(!check(child!=NULL,"load actual MRS MSR AT and TLBI fixture"))goto done;
	task*pin=task_get(child);
	uint64_t host=arm_read_sctlr_el1().value;
	if(task_start(child)){
		check(false,"start native firmware MMU fixture");
		user_task_discard(child);
	}else{
		int code=-1;
		bool joined=!task_join(child,&code);
		if(fault)check(joined&&code==128+SIGSEGV&&!pin->image_status_valid,"unsafe TTBR change faults the Runtime before touching host translation");
		else check(joined&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,"real guest register and translation instructions complete");
	}
	check(arm_read_sctlr_el1().value==host,"native guest MSR leaves host MMU and caches configured");
	task_put(pin);
	(void)efi_domain_query(domain,&after);
	if(fault)check(after.state==EFI_DOMAIN_DEAD&&after.free_pages==after.pages,"unsafe MMU change releases the complete Runtime");
	else check(
		after.state==EFI_DOMAIN_LIVE&&efi_domain_info_used_pages(&after)==efi_domain_info_used_pages(&before),
		"successful MMU probe releases its allocation and image"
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
	check(info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,"destroy native fixture and architecture attachment");
	efi_domain_unref(domain);
}

static int native_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/mmu-probe.efi",FILE_READ))return ENODEV;
	file_unref(f);
	passed=failed=0;
	native("/efi/mmu-probe.efi",false);
	native("/efi/mmu-fault.efi",true);
	log_info("EFI ARM64 native self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_arm64_cpu,"efi-arm64-cpu","firmware CPU state and physical isolation",selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(efi_arm64_native,"efi-arm64-native","native firmware MRS MSR AT and TLBI",native_selftest,SELFTEST_ALLOW_ENODEV);
