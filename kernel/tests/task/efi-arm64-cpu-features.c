/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"efi-arm64-cpu-features.h"
#include"../../uefi/execution/execution-private.h"
#include<platform.h>
#include<stdlib.h>

typedef enum feature_register_instruction{
	FEATURE_REGISTER_UDF=0,
	FEATURE_REGISTER_MIDR_READ_X10=0xd538000a,
	FEATURE_REGISTER_MIDR_READ_XZR=0xd538001f,
	FEATURE_REGISTER_MIDR_WRITE_X10=0xd518000a,
	FEATURE_REGISTER_ISAR1_READ_X8=0xd5380628,
	FEATURE_REGISTER_ISAR1_READ_XZR=0xd538063f,
	FEATURE_REGISTER_ISAR1_WRITE_X8=0xd5180628,
	FEATURE_REGISTER_PFR0_READ_X13=0xd538040d,
	FEATURE_REGISTER_PFR0_READ_XZR=0xd538041f,
	FEATURE_REGISTER_PFR0_WRITE_X13=0xd518040d,
	FEATURE_REGISTER_MMFR2_READ_X8=0xd5380748,
	FEATURE_REGISTER_MMFR2_READ_XZR=0xd538075f,
	FEATURE_REGISTER_MMFR2_WRITE_X8=0xd5180748,
	FEATURE_REGISTER_DFR0_READ_X8=0xd5380508,
	FEATURE_REGISTER_DFR0_READ_XZR=0xd538051f,
	FEATURE_REGISTER_DFR0_WRITE_X8=0xd5180508,
}feature_register_instruction;

typedef enum feature_register_syndrome{
	FEATURE_REGISTER_UNDEFINED=0x02000000,
	FEATURE_REGISTER_SYSREG_TRAP=0x62300000,
	FEATURE_PFR0_SYSREG_READ_X13=0x623001a9,
	FEATURE_PFR0_SYSREG_READ_XZR=0x623003e9,
	FEATURE_PFR0_SYSREG_WRITE_X13=0x623001a8,
	FEATURE_MMFR2_SYSREG_READ_X8=0x6234010f,
	FEATURE_MMFR2_SYSREG_READ_XZR=0x623403ef,
	FEATURE_MMFR2_SYSREG_WRITE_X8=0x6234010e,
	FEATURE_DFR0_SYSREG_READ_X8=0x6230010b,
	FEATURE_DFR0_SYSREG_READ_XZR=0x623003eb,
	FEATURE_DFR0_SYSREG_WRITE_X8=0x6230010a,
	FEATURE_TPIDR_SYSREG_WRITE_X13=0x623835a0,
	FEATURE_TPIDR_SYSREG_WRITE_XZR=0x623837e0,
}feature_register_syndrome;

typedef enum processor_feature_mode{
	PROCESSOR_FEATURE_AARCH64_ONLY=1,
}processor_feature_mode;

typedef enum memory_feature_syndrome{
	MEMORY_FEATURE_IDS_SHIFT=36,
	MEMORY_FEATURE_IDS_UNDEFINED=0,
	MEMORY_FEATURE_IDS_SYSTEM_TRAP=1,
}memory_feature_syndrome;

static cdecl_attr(noinline) void feature_register_tests(efi_execution*image,uintn_t code,efi_arm64_feature_check check){
	const uint32_t instructions[]={FEATURE_REGISTER_ISAR1_READ_X8,FEATURE_REGISTER_ISAR1_READ_XZR,FEATURE_REGISTER_ISAR1_WRITE_X8};
	if(!check(
		!mm_copy_to_user(image->domain->mm,code,instructions,sizeof(instructions)),
		"install Winload ISAR1 read and readonly-register instruction cases in owned executable backing"
	))return;
	cpu_context context={.arch=ARCH_ARM64,.arm64={.elr=code,.x8=UINT64_MAX,.esr=FEATURE_REGISTER_UNDEFINED}};
	if(!check(
		efi_execution_emulate_register(image,&context)&&context.arm64.elr==code+4,
		"Winload's actual Undefined MRS ISAR1 X8 succeeds and advances exactly one instruction"
	))return;
	uint64_t features=context.arm64.x8,host;
	__asm__ volatile("mrs %0,id_aa64isar1_el1":"=r"(host));
	const unsigned native_fields[]={12,16,32,36,44,48,52};
	for(unsigned i=0;i<ARRAY_SIZE(native_fields);i++)check(
		((features>>native_fields[i])&15U)==((host>>native_fields[i])&15U),
		"ISAR1 computational and barrier fields report the actual host capability"
	);
	const unsigned unsupported_fields[]={0,4,8,20,24,28,40,56,60};
	for(unsigned i=0;i<ARRAY_SIZE(unsupported_fields);i++)check(
		!((features>>unsupported_fields[i])&15U),"ISAR1 never enables unsupported key, cache, memory or system extensions"
	);
	check(
		efi_execution_emulate_register(image,&context)&&context.arm64.elr==code+8&&context.arm64.x8==features,
		"MRS ISAR1 XZR discards its result without modifying any general register"
	);
	check(
		!efi_execution_emulate_register(image,&context)&&context.arm64.elr==code+8&&context.arm64.x8==features,
		"MSR to readonly ISAR1 is rejected without changing guest registers or the return PC"
	);
	context.arm64.elr=code;
	context.arm64.esr=FEATURE_REGISTER_SYSREG_TRAP;
	check(
		efi_execution_emulate_register(image,&context)&&context.arm64.x8==features&&context.arm64.elr==code+4,
		"the privileged-register trap path returns the same ISAR1 feature view as Undefined"
	);
}

static cdecl_attr(noinline) void identity_register_tests(efi_execution*image,uintn_t code,efi_arm64_feature_check check){
	const uint32_t instructions[]={FEATURE_REGISTER_MIDR_READ_X10,FEATURE_REGISTER_MIDR_READ_XZR,FEATURE_REGISTER_MIDR_WRITE_X10};
	if(!check(
		!mm_copy_to_user(image->domain->mm,code,instructions,sizeof(instructions)),
		"install the actual Winload MIDR X10 read and readonly identity instruction cases"
	))return;
	const feature_register_syndrome causes[]={FEATURE_REGISTER_UNDEFINED,FEATURE_REGISTER_SYSREG_TRAP};
	for(unsigned i=0;i<ARRAY_SIZE(causes);i++){
		cpu_context context={.arch=ARCH_ARM64,.arm64={.elr=code,.x8=17,.x9=29,.x10=UINT64_MAX,.x11=43,.esr=causes[i]}};
		if(!check(
			efi_execution_emulate_register(image,&context)&&context.arm64.elr==code+4&&context.arm64.x10==arm_read_midr()&&
			context.arm64.x8==17&&context.arm64.x9==29&&context.arm64.x11==43,
			"Winload MIDR X10 read returns the actual processor identity through either trap path"
		))continue;
		cpu_context_aarch64 before=context.arm64;
		before.elr+=4;
		check(
			efi_execution_emulate_register(image,&context)&&context.arch==ARCH_ARM64&&!context.size&&
			!memcmp(&context.arm64,&before,sizeof(before)),
			"MIDR XZR read discards processor identity and changes only the instruction PC"
		);
		before=context.arm64;
		check(
			!efi_execution_emulate_register(image,&context)&&context.arch==ARCH_ARM64&&!context.size&&
			!memcmp(&context.arm64,&before,sizeof(before)),
			"writing readonly MIDR rejects the instruction without changing any guest state"
		);
	}
}

static cdecl_attr(noinline) void processor_feature_tests(efi_execution*image,uintn_t code,efi_arm64_feature_check check){
	const uint32_t instructions[]={FEATURE_REGISTER_PFR0_READ_X13,FEATURE_REGISTER_PFR0_READ_XZR,FEATURE_REGISTER_PFR0_WRITE_X13};
	if(!check(
		!mm_copy_to_user(image->domain->mm,code,instructions,sizeof(instructions)),
		"install the actual Windows PFR0 X13 read and readonly-register instruction cases"
	))return;
	cpu_context context={.arch=ARCH_ARM64,.arm64={.elr=code,.x13=UINT64_MAX,.esr=FEATURE_REGISTER_UNDEFINED}};
	if(!check(
		efi_execution_emulate_register(image,&context)&&context.arm64.elr==code+4,
		"Windows's actual Undefined MRS PFR0 X13 succeeds and advances one instruction"
	))return;
	uint64_t features=context.arm64.x13,host;
	__asm__ volatile("mrs %0,id_aa64pfr0_el1":"=r"(host));
	const unsigned lower_levels[]={0,4};
	for(unsigned i=0;i<ARRAY_SIZE(lower_levels);i++)check(
		((features>>lower_levels[i])&15U)==PROCESSOR_FEATURE_AARCH64_ONLY,
		"PFR0 reports AArch64-only logical EL0 and EL1 execution"
	);
	const unsigned native_fields[]={16,20};
	for(unsigned i=0;i<ARRAY_SIZE(native_fields);i++)check(
		((features>>native_fields[i])&15U)==((host>>native_fields[i])&15U),
		"PFR0 preserves actual native FP and Advanced SIMD capability fields"
	);
	const unsigned unsupported_fields[]={8,12,24,28,32,36,40,44,48,52,56,60};
	for(unsigned i=0;i<ARRAY_SIZE(unsupported_fields);i++)check(
		!((features>>unsupported_fields[i])&15U),"PFR0 hides higher ELs and unsupported system, vector or private state"
	);
	context.arm64.esr=FEATURE_PFR0_SYSREG_READ_XZR;
	cpu_context_aarch64 before=context.arm64;
	before.elr+=4;
	check(
		efi_execution_emulate_register(image,&context)&&context.arch==ARCH_ARM64&&!context.size&&
		!memcmp(&context.arm64,&before,sizeof(before)),"PFR0 XZR changes only the return PC"
	);
	context.arm64.esr=FEATURE_PFR0_SYSREG_WRITE_X13;
	before=context.arm64;
	check(
		!efi_execution_emulate_register(image,&context)&&context.arch==ARCH_ARM64&&!context.size&&
		!memcmp(&context.arm64,&before,sizeof(before)),"readonly PFR0 rejects writes without changing guest state"
	);
	context.arm64.elr=code;
	context.arm64.esr=FEATURE_PFR0_SYSREG_READ_X13;
	check(
		efi_execution_emulate_register(image,&context)&&context.arm64.x13==features&&context.arm64.elr==code+4,
		"a valid PFR0 SYSREG read syndrome produces the same capability view as Undefined"
	);
}

static cdecl_attr(noinline) void memory_feature_tests(efi_execution*image,uintn_t code,efi_arm64_feature_check check){
	const uint32_t instructions[]={FEATURE_REGISTER_MMFR2_READ_X8,FEATURE_REGISTER_MMFR2_READ_XZR,FEATURE_REGISTER_MMFR2_WRITE_X8};
	if(!check(
		!mm_copy_to_user(image->domain->mm,code,instructions,sizeof(instructions)),
		"install the actual Winload MMFR2 X8 read and readonly-register instruction cases"
	))return;
	uint64_t host;
	__asm__ volatile("mrs %0,id_aa64mmfr2_el1":"=r"(host));
	unsigned ids=(host>>MEMORY_FEATURE_IDS_SHIFT)&15U;
	unsigned expected_ids=ids?MEMORY_FEATURE_IDS_SYSTEM_TRAP:MEMORY_FEATURE_IDS_UNDEFINED;
	const feature_register_syndrome causes[]={FEATURE_REGISTER_UNDEFINED,FEATURE_MMFR2_SYSREG_READ_X8};
	for(unsigned i=0;i<ARRAY_SIZE(causes);i++){
		cpu_context context={.arch=ARCH_ARM64,.arm64={.elr=code,.x8=UINT64_MAX,.esr=causes[i]}};
		if(!check(
			efi_execution_emulate_register(image,&context)&&context.arm64.elr==code+4,
			"Winload MMFR2 X8 read succeeds through both feature-ID trap classes"
		))continue;
		uint64_t features=context.arm64.x8;
		check(
			((features>>MEMORY_FEATURE_IDS_SHIFT)&15U)==expected_ids,
			"MMFR2 reports actual ID-access exception behavior without exposing EL3 trapping"
		);
		const unsigned baseline_fields[]={0,4,8,12,16,20,24,28,32,40,44,48,52,56,60};
		for(unsigned field=0;field<ARRAY_SIZE(baseline_fields);field++)check(
			!((features>>baseline_fields[field])&15U),
			"MMFR2 retains baseline geometry and hides unimplemented private state and LSE2 atomicity"
		);
		context.arm64.esr=FEATURE_MMFR2_SYSREG_READ_XZR;
		cpu_context_aarch64 before=context.arm64;
		before.elr+=4;
		check(
			efi_execution_emulate_register(image,&context)&&context.arch==ARCH_ARM64&&!context.size&&
			!memcmp(&context.arm64,&before,sizeof(before)),"MMFR2 XZR changes only the return PC"
		);
		context.arm64.esr=FEATURE_MMFR2_SYSREG_WRITE_X8;
		before=context.arm64;
		check(
			!efi_execution_emulate_register(image,&context)&&context.arch==ARCH_ARM64&&!context.size&&
			!memcmp(&context.arm64,&before,sizeof(before)),"readonly MMFR2 rejects writes without changing guest state"
		);
	}
}

static cdecl_attr(noinline) void debug_feature_tests(efi_execution*image,uintn_t code,efi_arm64_feature_check check){
	const uint32_t instructions[]={FEATURE_REGISTER_DFR0_READ_X8,FEATURE_REGISTER_DFR0_READ_XZR,FEATURE_REGISTER_DFR0_WRITE_X8};
	if(!check(
		!mm_copy_to_user(image->domain->mm,code,instructions,sizeof(instructions)),
		"install original Winload DFR0 read plus XZR and readonly-write probes"
	))return;
	uint64_t host;
	__asm__ volatile("mrs %0,id_aa64dfr0_el1":"=r"(host));
	arm64_emulated_level saved_level=image->arm64_cpu.level,saved_highest=image->arm64_cpu.highest_level;
	image->arm64_cpu.level=ARM64_EMULATED_LEVEL_EL1;
	const arm64_emulated_level highest[]={ARM64_EMULATED_LEVEL_EL1,ARM64_EMULATED_LEVEL_EL2};
	const feature_register_syndrome causes[]={FEATURE_REGISTER_UNDEFINED,FEATURE_DFR0_SYSREG_READ_X8};
	for(unsigned level=0;level<ARRAY_SIZE(highest);level++){
		image->arm64_cpu.highest_level=highest[level];
		for(unsigned cause=0;cause<ARRAY_SIZE(causes);cause++){
			cpu_context context={.arch=ARCH_ARM64,.arm64={.elr=code,.x7=17,.x8=UINT64_MAX,.x9=29,.esr=causes[cause]}};
			if(!check(
				efi_execution_emulate_register(image,&context)&&context.arm64.elr==code+4&&context.arm64.x8==host&&
				context.arm64.x7==17&&context.arm64.x9==29,
				"DFR0 reports hardware identity at EL1, including EL1 entered from an initialized EL2"
			))continue;
			context.arm64.esr=cause?FEATURE_DFR0_SYSREG_READ_XZR:FEATURE_REGISTER_UNDEFINED;
			cpu_context_aarch64 before=context.arm64;
			before.elr+=4;
			check(
				efi_execution_emulate_register(image,&context)&&!memcmp(&context.arm64,&before,sizeof(before)),
				"DFR0 XZR read changes only the instruction PC through either ID-access trap path"
			);
			context.arm64.esr=cause?FEATURE_DFR0_SYSREG_WRITE_X8:FEATURE_REGISTER_UNDEFINED;
			before=context.arm64;
			check(
				!efi_execution_emulate_register(image,&context)&&!memcmp(&context.arm64,&before,sizeof(before)),
				"DFR0 writes remain rejected without changing any caller register or its PC"
			);
		}
	}
	image->arm64_cpu.level=saved_level;
	image->arm64_cpu.highest_level=saved_highest;
}

static cdecl_attr(noinline) void native_syndrome_tests(efi_execution*image,uintn_t code,efi_arm64_feature_check check){
	cpu_context*frames=zalloc(3*sizeof(*frames));
	if(!check(frames!=NULL,"allocate owned native syndrome comparison frames"))return;
	cpu_context*reference=&frames[0],*context=&frames[1];
	cpu_context_aarch64*before=&frames[2].arm64;
	uint32_t instruction=FEATURE_REGISTER_PFR0_READ_X13;
	if(!check(!mm_copy_to_user(image->domain->mm,code,&instruction,sizeof(instruction)),"install the native syndrome reference instruction"))goto done;
	reference->arch=ARCH_ARM64;
	reference->arm64.elr=code;
	reference->arm64.x13=UINT64_MAX;
	reference->arm64.esr=FEATURE_PFR0_SYSREG_READ_X13;
	if(!check(efi_execution_emulate_register(image,reference),"read the reference PFR0 view through executable instruction fetching"))goto done;
	instruction=FEATURE_REGISTER_UDF; /* Writable code may change after a genuine trap. */
	bool replaced=!mm_copy_to_user(image->domain->mm,code,&instruction,sizeof(instruction));
	if(!check(replaced,"replace instruction bytes after a simulated native trap"))goto done;
	*context=*reference;
	context->arm64.elr=code;
	context->arm64.x13=UINT64_MAX;
	check(
		efi_execution_emulate_native_register(image,context)&&!memcmp(&context->arm64,&reference->arm64,sizeof(reference->arm64)),
		"native emulation uses the executed MRS syndrome rather than changed instruction bytes"
	);
	context->arm64.elr=code;
	context->arm64.esr=FEATURE_PFR0_SYSREG_READ_XZR;
	*before=context->arm64;
	before->elr+=4;
	check(
		efi_execution_emulate_native_register(image,context)&&!memcmp(&context->arm64,before,sizeof(*before)),
		"the native XZR destination preserves every register and advances exactly one instruction"
	);
	const uint64_t invalid[]={
		FEATURE_PFR0_SYSREG_WRITE_X13,
		FEATURE_PFR0_SYSREG_READ_X13&~(UINT64_C(1)<<25),
		FEATURE_PFR0_SYSREG_READ_X13|(UINT64_C(1)<<22),
		FEATURE_PFR0_SYSREG_READ_X13|(UINT64_C(1)<<32),
		FEATURE_REGISTER_UNDEFINED,
	};
	for(unsigned i=0;i<ARRAY_SIZE(invalid);i++){
		context->arm64.elr=code;
		context->arm64.esr=invalid[i];
		*before=context->arm64;
		check(
			!efi_execution_emulate_native_register(image,context)&&!memcmp(&context->arm64,before,sizeof(*before)),
			"readonly writes, invalid native syndromes and Undefined UDF never change the guest frame"
		);
	}
	arm64_emulated_cpu saved=image->arm64_cpu;
	arm64_emulated_cpu_init(&image->arm64_cpu);
	context->arm64.elr=code;
	context->arm64.esr=FEATURE_TPIDR_SYSREG_WRITE_X13;
	context->arm64.x13=UINT64_C(0x123456789abcdef0);
	check(
		efi_execution_emulate_native_register(image,context)&&context->arm64.elr==code+4&&
		image->arm64_cpu.registers[ARM64_EMULATED_TPIDR]==context->arm64.x13,
		"native MSR decoding preserves Op0, Op1, CRn, CRm, Op2 and the source register"
	);
	context->arm64.elr=code;
	context->arm64.esr=FEATURE_TPIDR_SYSREG_WRITE_XZR;
	check(
		efi_execution_emulate_native_register(image,context)&&context->arm64.elr==code+4&&!image->arm64_cpu.registers[ARM64_EMULATED_TPIDR],
		"the native XZR source writes zero without reading outside the general register array"
	);
	image->arm64_cpu=saved;
done:
	free(frames);
}

void efi_arm64_cpu_features_test(efi_execution*image,uintn_t code,efi_arm64_feature_check check){
	feature_register_tests(image,code,check);
	identity_register_tests(image,code,check);
	processor_feature_tests(image,code,check);
	memory_feature_tests(image,code,check);
	debug_feature_tests(image,code,check);
	native_syndrome_tests(image,code,check);
}
