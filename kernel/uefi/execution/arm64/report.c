/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Register, stack and code report for a Runtime killed by its own exception. */

#include<reference/esr.h>
#include<stdio.h>
#include"cpu-state.h"
#include"../execution-private.h"
#include"../image-private.h"
#include<udisasm.h>

#define REPORT_BACKTRACE_DEPTH 16U
#define REPORT_STACK_WORDS 16U
#define REPORT_CODE_BEFORE 4U
#define REPORT_CODE_AFTER 4U

static int guest_read(efi_execution*image,uint64_t address,void*buffer,size_t size){
	exec_memory_access access={
		.operation=EXEC_MEMORY_READ,
		.address=address,
		.buffer=buffer,
		.size=size,
		.permissions=VM_READ,
	};
	int error=efi_arm64_cpu_memory_access(image,image->domain->mm,&access);
	if(error!=ENOSYS)return error;
	return mm_copy_from_user(image->domain->mm,buffer,address,size);
}

/* "image+offset" when a loaded image owns the address. */
static void locate(efi_domain*domain,uint64_t address,char*text,size_t size){
	efi_image_record*record=efi_image_code_owner_get(domain,address);
	if(record){
		snprintf(text,size," <image %#llx+%#llx>",(unsigned long long)record->base,
			(unsigned long long)(address-record->base));
		efi_image_unref(record);
	}else text[0]=0;
}

static void report_registers(const cpu_context_aarch64*cpu){
	for(unsigned i=0;i<28;i+=4)log_error(
		"  X%-2u: %016llx X%-2u: %016llx X%-2u: %016llx X%-2u: %016llx",
		i,(unsigned long long)cpu->gregs[i],i+1,(unsigned long long)cpu->gregs[i+1],
		i+2,(unsigned long long)cpu->gregs[i+2],i+3,(unsigned long long)cpu->gregs[i+3]
	);
	log_error(
		"  X28: %016llx FP:  %016llx LR:  %016llx SP:  %016llx",
		(unsigned long long)cpu->gregs[28],(unsigned long long)cpu->fp,
		(unsigned long long)cpu->lr,(unsigned long long)cpu->sp
	);
	log_error(
		"  PC:  %016llx PSTATE: %08llx ESR: %016llx FAR: %016llx",
		(unsigned long long)cpu->elr,(unsigned long long)cpu->spsr,
		(unsigned long long)cpu->esr,(unsigned long long)cpu->far
	);
}

/* The EL1 view the loader believes it runs in. */
static void report_emulated(efi_execution*image){
	static const struct{arm64_stage1_register reg;const char*name;}translation[]={
		{ARM64_STAGE1_SCTLR,"SCTLR"},{ARM64_STAGE1_TCR,"TCR"},{ARM64_STAGE1_TTBR0,"TTBR0"},
		{ARM64_STAGE1_TTBR1,"TTBR1"},{ARM64_STAGE1_MAIR,"MAIR"},
	};
	const uint64_t*reg=image->arm64_cpu.registers;
	log_error(
		"  VBAR: %016llx ELR: %016llx SPSR: %016llx ESR: %016llx FAR: %016llx",
		(unsigned long long)reg[ARM64_EMULATED_VBAR],(unsigned long long)reg[ARM64_EMULATED_ELR],
		(unsigned long long)reg[ARM64_EMULATED_SPSR],(unsigned long long)reg[ARM64_EMULATED_ESR],
		(unsigned long long)reg[ARM64_EMULATED_FAR]
	);
	log_error(
		"  DAIF: %016llx SPSel: %llu TPIDR: %016llx exception depth %u",
		(unsigned long long)reg[ARM64_EMULATED_DAIF],(unsigned long long)reg[ARM64_EMULATED_SPSEL],
		(unsigned long long)reg[ARM64_EMULATED_TPIDR],(unsigned)image->arm64_cpu.exception_depth
	);
	for(size_t i=0;i<ARRAY_SIZE(translation);i++){
		uint64_t value=0;
		if(!efi_arm64_cpu_read(image->domain,translation[i].reg,&value))
			log_error("  %s: %016llx",translation[i].name,(unsigned long long)value);
	}
}

static void disassemble(uint64_t at,uint32_t word,char*text){
	/* The second word stops the decoder's run-of-NOPs scan. */
	uint32_t words[2]={word,~word};
	text[0]=0;
	disasm_at((uint64_t)(uintptr_t)words,at,text);
}

static void report_code(efi_execution*image,uint64_t pc){
	if(pc%4){
		log_error("  [misaligned PC]");
		return;
	}
	uint64_t start=pc>=REPORT_CODE_BEFORE*4?pc-REPORT_CODE_BEFORE*4:0;
	for(uint64_t at=start;at<=pc+REPORT_CODE_AFTER*4;at+=4){
		uint32_t fetched,original;
		char text[128]="[unreadable]",patched[128];
		if(efi_arm64_cpu_fetch_instruction(image,at,&fetched)){
			log_error(" %c %016llx: %s",at==pc?'>':' ',(unsigned long long)at,text);
			continue;
		}
		/* A patched site shows the loader's instruction and what replaced it. */
		original=fetched;
		efi_arm64_patch_unpatch(image,at,&original);
		disassemble(at,original,text);
		if(original==fetched){
			log_error(" %c %016llx: %08x  %s",at==pc?'>':' ',(unsigned long long)at,fetched,text);
			continue;
		}
		disassemble(at,fetched,patched);
		log_error(
			" %c %016llx: %08x -> %08x  %s -> %s",
			at==pc?'>':' ',(unsigned long long)at,original,fetched,text,patched
		);
	}
}

static void report_backtrace(efi_execution*image,const cpu_context_aarch64*cpu){
	char where[64];
	locate(image->domain,cpu->elr,where,sizeof(where));
	log_error("  #0  %016llx%s",(unsigned long long)cpu->elr,where);
	locate(image->domain,cpu->lr,where,sizeof(where));
	log_error("  LR  %016llx%s",(unsigned long long)cpu->lr,where);
	uint64_t fp=cpu->fp;
	for(unsigned depth=1;depth<REPORT_BACKTRACE_DEPTH&&fp&&!(fp&15U);depth++){
		uint64_t frame[2];
		if(guest_read(image,fp,frame,sizeof(frame)))break;
		if(!frame[1])break;
		locate(image->domain,frame[1],where,sizeof(where));
		log_error("  #%-2u %016llx%s",depth,(unsigned long long)frame[1],where);
		/* Frames move toward higher addresses; anything else is a loop. */
		if(frame[0]<=fp)break;
		fp=frame[0];
	}
}

static void report_stack(efi_execution*image,uint64_t sp){
	uint64_t words[REPORT_STACK_WORDS];
	if(guest_read(image,sp,words,sizeof(words))){
		log_error("  [stack unreadable at %016llx]",(unsigned long long)sp);
		return;
	}
	for(unsigned i=0;i<REPORT_STACK_WORDS;i+=4)log_error(
		"  %016llx: %016llx %016llx %016llx %016llx",(unsigned long long)(sp+i*8U),
		(unsigned long long)words[i],(unsigned long long)words[i+1],
		(unsigned long long)words[i+2],(unsigned long long)words[i+3]
	);
}

void efi_execution_report(efi_execution*image,const cpu_context*context,const char*reason){
	if(!image||!context||context->arch!=ARCH_ARM64)return;
	const cpu_context_aarch64*cpu=&context->arm64;
	const char*syndrome=arm_esr_ec_to_string(cpu->esr_data.EC,NULL);
	char where[64];
	locate(image->domain,cpu->elr,where,sizeof(where));
	log_error("--------------------------------");
	log_error(
		"EFI Runtime %llu: %s at %016llx%s",
		(unsigned long long)image->domain->id,reason,(unsigned long long)cpu->elr,where
	);
	if(syndrome)log_error("Syndrome: %s",syndrome);
	log_error("Registers");
	report_registers(cpu);
	log_error("Emulated EL1 state");
	report_emulated(image);
	log_error("Backtrace");
	report_backtrace(image,cpu);
	log_error("Stack");
	report_stack(image,cpu->sp);
	log_error("Code");
	report_code(image,cpu->elr);
}
