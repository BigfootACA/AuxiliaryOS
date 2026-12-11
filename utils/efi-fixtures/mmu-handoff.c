/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/loaded_image.h>
#include<efi/protocols/graphics_output.h>
#include"mmu-clock.h"
#include"mmu-p0.h"
#if defined(EFI_HANDOFF_HVC)
#include"mmu-hvc.h"
static volatile unsigned exit_notifications;
static bool exit_notification_failed;

static void efiapi exit_notification(efi_event event,void*context){
	(void)event;
	efi_system_table*system=context;
	efi_time time={0};
	exit_notifications++;
	if(system->runtime_services->get_time(&time,NULL)!=EFI_SUCCESS||time.year<1900||system->boot_services->stall(0)!=EFI_SUCCESS)
		exit_notification_failed=true;
}
#endif

#define HANDOFF_UART_BASE UINT64_C(0x09000000)
#define HANDOFF_PAGE_SIZE UINT64_C(4096)
#define HANDOFF_TABLE_ADDRESS UINT64_C(0x0000fffffffff000)
#define HANDOFF_SCTLR_M (UINT64_C(1)<<0)
#define HANDOFF_SCTLR_C (UINT64_C(1)<<2)
#define HANDOFF_SCTLR_I (UINT64_C(1)<<12)
#define HANDOFF_SCTLR_NO_AA32_EL0_RES1 ((UINT64_C(1)<<7)|(UINT64_C(1)<<8))
#define HANDOFF_TCR_TBI0 (UINT64_C(1)<<37)
#define HANDOFF_HCR_E2H (UINT64_C(1)<<34)
#define HANDOFF_HCR_VM UINT64_C(1)
#define HANDOFF_HCR_TGE (UINT64_C(1)<<27)
#define HANDOFF_TTBR_TEST_ASID (UINT64_C(1)<<48)
#define HANDOFF_EL2_RES1 UINT64_C(0x30c50830)
#define HANDOFF_EL2_TCR_RES1 ((UINT64_C(1)<<31)|(UINT64_C(1)<<23))
#define HANDOFF_EL2_SCTLR_SHARED (UINT64_C(0x100f)|(UINT64_C(1)<<19))
#define HANDOFF_EL1_RES1 UINT64_C(0x30d00800)

typedef enum handoff_privilege{
	HANDOFF_EL1=4,
	HANDOFF_EL2=8,
	HANDOFF_EL1H_MASKED=0x3c5,
}handoff_privilege;

typedef enum handoff_uart_register{
	HANDOFF_UART_DATA=0,
	HANDOFF_UART_FLAGS=0x18,
}handoff_uart_register;

typedef enum handoff_uart_flag{
	HANDOFF_UART_BUSY=1U<<3,
	HANDOFF_UART_TX_FULL=1U<<5,
	HANDOFF_UART_RX_EMPTY=1U<<4,
}handoff_uart_flag;

typedef enum handoff_psci_function{
	HANDOFF_PSCI_AFFINITY_INFO=0xC4000004,
}handoff_psci_function;

typedef enum handoff_psci_state{
	HANDOFF_PSCI_OFF=1,
}handoff_psci_state;

typedef struct handoff_regime{
	uint64_t lower;
	uint64_t upper;
	uint64_t control;
	uint64_t tcr;
	uint64_t mair;
}handoff_regime;

static bool firmware_el2;

static uint64_t current_level(void){
	uint64_t value;
	__asm__ volatile("mrs %0,CurrentEL":"=r"(value));
	return value;
}

static bool vhe_host(void){
	if(current_level()!=HANDOFF_EL2)return false;
	uint64_t value;
	__asm__ volatile("mrs %0,hcr_el2":"=r"(value));
	return !!(value&HANDOFF_HCR_E2H);
}

static uint64_t tcr_el2(uint64_t source){
	return HANDOFF_EL2_TCR_RES1|(source&UINT64_C(0xff3f))|(((source>>32)&7)<<16)|(((source>>37)&1)<<20);
}

static uint64_t sctlr_el2(uint64_t source){
	return HANDOFF_EL2_RES1|(source&HANDOFF_EL2_SCTLR_SHARED);
}

static void read_pending(handoff_regime*regime){
	if(firmware_el2&&current_level()==HANDOFF_EL2){
		uint64_t tcr,control;
		__asm__ volatile("mrs %0,ttbr0_el2; mrs %1,sctlr_el2; mrs %2,tcr_el2; mrs %3,mair_el2"
			:"=r"(regime->lower),"=r"(control),"=r"(tcr),"=r"(regime->mair));
		regime->upper=0;
		regime->control=HANDOFF_EL1_RES1|HANDOFF_SCTLR_NO_AA32_EL0_RES1|(control&HANDOFF_EL2_SCTLR_SHARED);
		regime->tcr=(tcr&UINT64_C(0xff3f))|(((tcr>>16)&7)<<32)|(((tcr>>20)&1)<<37)|
			(UINT64_C(16)<<16)|(UINT64_C(1)<<23)|(UINT64_C(2)<<30);
	}else{
		__asm__ volatile(
			"mrs %0,ttbr0_el1; mrs %1,ttbr1_el1; mrs %2,sctlr_el1; mrs %3,tcr_el1; mrs %4,mair_el1"
			:"=r"(regime->lower),"=r"(regime->upper),"=r"(regime->control),"=r"(regime->tcr),"=r"(regime->mair)
		);
	}
}

static void write_pending(const handoff_regime*regime){
	if(firmware_el2&&current_level()==HANDOFF_EL2){
		uint64_t tcr=tcr_el2(regime->tcr),control=sctlr_el2(regime->control);
		__asm__ volatile(
			"msr ttbr0_el2,%0; msr ttbr0_el2,%0; msr tcr_el2,%1; msr mair_el2,%2;"
			"tlbi alle2; dsb sy; isb; msr sctlr_el2,%3; isb"
			::"r"(regime->lower),"r"(tcr),"r"(regime->mair),"r"(control):"memory"
		);
	}else{
		__asm__ volatile(
			"msr ttbr0_el1,%0; msr ttbr0_el1,%0; msr ttbr1_el1,%1; msr tcr_el1,%2; msr mair_el1,%3;"
			"tlbi vmalle1; dsb sy; isb; msr sctlr_el1,%4; isb"
			::"r"(regime->lower),"r"(regime->upper),"r"(regime->tcr),"r"(regime->mair),"r"(regime->control):"memory"
		);
	}
}

static void switch_regime(const handoff_regime*regime){
	if(firmware_el2&&current_level()==HANDOFF_EL2){
		write_pending(regime);
		return;
	}
	__asm__ volatile(
		"dsb sy; msr ttbr0_el1,%0; msr ttbr1_el1,%1; msr tcr_el1,%2; msr mair_el1,%3;"
		"tlbi vmalle1; dsb sy; isb; msr sctlr_el1,%4; isb"
		::"r"(regime->lower),"r"(regime->upper),"r"(regime->tcr),"r"(regime->mair),"r"(regime->control):"memory"
	);
	if(current_level()==HANDOFF_EL2&&!vhe_host()){
		uint64_t root=regime->lower&HANDOFF_TABLE_ADDRESS;
		uint64_t control=tcr_el2(regime->tcr),sctlr=sctlr_el2(regime->control);
		__asm__ volatile(
			"dsb sy; msr ttbr0_el2,%0; msr tcr_el2,%1; msr mair_el2,%2;"
			"tlbi alle2; dsb sy; isb; msr sctlr_el2,%3; isb"
			::"r"(root),"r"(control),"r"(regime->mair),"r"(sctlr):"memory"
		);
	}
}

static bool enter_el1(const handoff_regime*regime){
	if(vhe_host())return false;
	uint64_t physical_root,before_tcr,after_root,after_tcr;
	uint64_t bank_root=regime->lower|HANDOFF_TTBR_TEST_ASID;
	__asm__ volatile("mrs %0,ttbr0_el2; mrs %1,tcr_el2":"=r"(physical_root),"=r"(before_tcr));
	/* Model an OS loader writing its future EL1 bank while still at EL2.
	 * A VHE alias would leave EL1's old roots in place after the ERET. */
	__asm__ volatile(
		"msr ttbr0_el1,%0; msr ttbr1_el1,%1; msr tcr_el1,%2; msr mair_el1,%3; msr sctlr_el1,%4; isb"
		::"r"(bank_root),"r"(regime->lower),"r"(regime->tcr),"r"(regime->mair),"r"(regime->control):"memory"
	);
	__asm__ volatile("mrs %0,ttbr0_el2; mrs %1,tcr_el2":"=r"(after_root),"=r"(after_tcr));
	if(physical_root!=after_root||before_tcr!=after_tcr)return false;
	__asm__ volatile(
		"mov x9,sp; msr sp_el1,x9; adr x9,1f; msr elr_el2,x9; mov x9,%0; msr spsr_el2,x9; eret; 1:"
		::"i"(HANDOFF_EL1H_MASKED):"x9","cc","memory"
	);
	uint64_t lower,upper;
	__asm__ volatile("mrs %0,ttbr0_el1; mrs %1,ttbr1_el1":"=r"(lower),"=r"(upper));
	if(current_level()!=HANDOFF_EL1||lower!=bank_root||upper!=regime->lower)return false;
	__asm__ volatile("msr ttbr0_el1,%0; msr ttbr1_el1,xzr; tlbi vmalle1; dsb sy; isb"::"r"(regime->lower):"memory");
	return true;
}

static bool cpu_off(unsigned index){
	bool el2=current_level()==HANDOFF_EL2;
	register uint64_t result __asm__("x0")=HANDOFF_PSCI_AFFINITY_INFO;
	register uint64_t target __asm__("x1")=index;
	register uint64_t level __asm__("x2")=0;
	if(el2)__asm__ volatile(
		"smc #0":"+r"(result),"+r"(target),"+r"(level)::
		"x3","x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory"
	);
	else __asm__ volatile(
		"hvc #0":"+r"(result),"+r"(target),"+r"(level)::
		"x3","x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","memory"
	);
	return result==HANDOFF_PSCI_OFF;
}

static void uart(const char*text){
	volatile uint32_t*data=(void*)(uintn_t)(HANDOFF_UART_BASE+HANDOFF_UART_DATA);
	volatile uint32_t*flags=(void*)(uintn_t)(HANDOFF_UART_BASE+HANDOFF_UART_FLAGS);
	while(*text){
		while(*flags&HANDOFF_UART_TX_FULL)__asm__ volatile("yield":::"memory");
		*data=(uint8_t)*text++;
	}
	while(*flags&HANDOFF_UART_BUSY)__asm__ volatile("yield":::"memory");
}

#if defined(EFI_HANDOFF_RUNTIME_FAULT)
static efi_status console_range(efi_simple_text_output_protocol*output,uint64_t start,uint64_t end){
	static const char digits[]="0123456789abcdef";
	static char16 prefix[]=L"EFI_RUNTIME_VECTOR_FAULT_RANGE:";
	char16 text[128];
	efi_status status=output->output_string(output,prefix);
	if(status!=EFI_SUCCESS)return status;
	size_t at=0;
	text[at++]=L' '; text[at++]=L's'; text[at++]=L't'; text[at++]=L'a'; text[at++]=L'r'; text[at++]=L't'; text[at++]=L'=';
	for(unsigned i=0;i<16;i++)text[at++]=digits[(start>>(60-4*i))&15];
	text[at]=0;
	status=output->output_string(output,text);
	if(status!=EFI_SUCCESS)return status;
	at=0;
	text[at++]=L' '; text[at++]=L'e'; text[at++]=L'n'; text[at++]=L'd'; text[at++]=L'=';
	for(unsigned i=0;i<16;i++)text[at++]=digits[(end>>(60-4*i))&15];
	text[at++]=L'\r'; text[at++]=L'\n'; text[at]=0;
	return output->output_string(output,text);
}
#endif

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

/* Copy the UART path before EBS; the original firmware tables stay read-only.
 * Other populated subtrees remain shared so late firmware regions are visible. */
static bool map_uart(uint64_t root,uint64_t pages){
	uint64_t*table=(void*)(uintn_t)root;
	unsigned used=0;
	for(unsigned level=0;level<=3;level++){
		unsigned index=(unsigned)((HANDOFF_UART_BASE>>(12U+9U*(3U-level)))&511U);
		if(level==3){
			table[index]=HANDOFF_UART_BASE|UINT64_C(3)|(UINT64_C(1)<<2)|(UINT64_C(1)<<10)|
				(UINT64_C(1)<<53)|(UINT64_C(1)<<54);
			return true;
		}
		uint64_t descriptor=table[index];
		if(used>=4)return false;
		uint64_t child=pages+(uint64_t)used++*HANDOFF_PAGE_SIZE;
		if(descriptor&1){
			if(!(descriptor&2))return false;
			memcpy((void*)(uintn_t)child,(void*)(uintn_t)(descriptor&HANDOFF_TABLE_ADDRESS),HANDOFF_PAGE_SIZE);
		}else memset((void*)(uintn_t)child,0,HANDOFF_PAGE_SIZE);
		table[index]=child|UINT64_C(3);
		table=(void*)(uintn_t)child;
	}
	return false;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->runtime_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	uint64_t root,control,tcr,mair,level;
	__asm__ volatile("mrs %0, CurrentEL":"=r"(level));
	firmware_el2=level==HANDOFF_EL2;
#if defined(EFI_HANDOFF_HVC)
	if(!firmware_el2)return EFI_UNSUPPORTED;
#endif
	handoff_regime initial;
	read_pending(&initial);
	root=initial.lower,control=initial.control,tcr=initial.tcr,mair=initial.mair;
#if defined(EFI_HANDOFF_SWITCH_REGIMES)
	const handoff_regime firmware={
		.lower=root,
		.upper=initial.upper,
		.control=control,
		.tcr=tcr,
		.mair=mair,
	};
#endif
	if((level!=HANDOFF_EL1&&level!=HANDOFF_EL2)||!root||!(control&1))return EFI_DEVICE_ERROR;
	if((control&HANDOFF_SCTLR_NO_AA32_EL0_RES1)!=HANDOFF_SCTLR_NO_AA32_EL0_RES1)return EFI_DEVICE_ERROR;
	uint64_t cleared=control&~HANDOFF_SCTLR_NO_AA32_EL0_RES1,readback;
	if(!firmware_el2){
		__asm__ volatile("msr sctlr_el1,%1; isb; mrs %0,sctlr_el1":"=r"(readback):"r"(cleared):"memory");
		if(readback!=control)return EFI_DEVICE_ERROR;
	}else{
		uint64_t before;
		__asm__ volatile("mrs %0,sctlr_el2":"=r"(before));
		cleared=before&~HANDOFF_EL2_RES1;
		__asm__ volatile("msr sctlr_el2,%1; isb; mrs %0,sctlr_el2":"=r"(readback):"r"(cleared):"memory");
		if(readback!=before)return EFI_DEVICE_ERROR;
		uint64_t routing;
		__asm__ volatile("mrs %0,hcr_el2":"=r"(routing));
		routing|=HANDOFF_HCR_TGE;
		__asm__ volatile("msr hcr_el2,%0; isb"::"r"(routing):"memory");
	}
	efi_boot_services*boot=system->boot_services;
#if defined(EFI_HANDOFF_HVC)
	efi_event exit_event=NULL;
	if(boot->create_event(EVT_SIGNAL_EXIT_BOOT_SERVICES,TPL_NOTIFY,exit_notification,system,&exit_event)!=EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
#endif
#if defined(EFI_HANDOFF_FRAMEBUFFER)
	static const efi_guid graphics_guid=EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
	efi_graphics_output_protocol*graphics=NULL;
	if(boot->locate_proto(&graphics_guid,NULL,(void**)&graphics)!=EFI_SUCCESS||!graphics||!graphics->mode)return EFI_DEVICE_ERROR;
	efi_graphics_output_protocol_mode*graphics_mode=graphics->mode;
	if(!graphics_mode->info||graphics_mode->info->format!=PIXEL_BGRA8888||!graphics_mode->fb_base.uintn)return EFI_UNSUPPORTED;
	if(graphics_mode->info->width<32||graphics_mode->info->height<32)return EFI_UNSUPPORTED;
	uintn_t framebuffer=graphics_mode->fb_base.uintn,scan=graphics_mode->info->scan;
	volatile uint32_t*pixels=(void*)framebuffer;
	for(unsigned y=0;y<32;y++)for(unsigned x=0;x<32;x++)pixels[y*scan+x]=UINT32_C(0x00050b13);
#endif
	if(boot->set_watchdog_timer(60,UINT64_C(0x10004),0,NULL)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
	efi_loaded_image_protocol*loaded=NULL;
	if(boot->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded||loaded->load_options_size!=4)return EFI_INVALID_PARAMETER;
	const char16*options=loaded->load_options;
	if(!options||(options[0]!=L'1'&&options[0]!=L'4')||options[1])return EFI_INVALID_PARAMETER;
	unsigned cpus=options[0]-L'0';
	efi_address extra={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_data,5,&extra);
	if(status!=EFI_SUCCESS)return status;
	efi_address growth={0};
	status=boot->alloc_pages(allocate_any_pages,efi_loader_data,4099,&growth);
	if(status!=EFI_SUCCESS)return status;
	volatile uint64_t*last=(void*)(uintn_t)(growth.uintn+4099*HANDOFF_PAGE_SIZE-sizeof(uint64_t));
	*last=UINT64_C(0xabcdef1234567890);
	memcpy(extra.ptr,(void*)(uintn_t)root,HANDOFF_PAGE_SIZE);
	root=extra.uintn;
	if(!map_uart(root,root+HANDOFF_PAGE_SIZE))return EFI_DEVICE_ERROR;
	tcr|=HANDOFF_TCR_TBI0;
#if defined(EFI_HANDOFF_MMU_OFF)
	control&=~(HANDOFF_SCTLR_M|HANDOFF_SCTLR_C|HANDOFF_SCTLR_I);
#endif
	/* Repeat writes deliberately: one warning belongs to the whole Runtime.
	 * Readback and AT are simulated now; real CSR installation waits for EBS. */
	const handoff_regime configured={.lower=root,.upper=0,.control=control,.tcr=tcr,.mair=mair};
	write_pending(&configured);
	uint64_t actual_root,actual_upper,actual_control,actual_tcr,actual_mair;
	handoff_regime observed;
	read_pending(&observed);
	actual_root=observed.lower,actual_upper=observed.upper,actual_control=observed.control,actual_tcr=observed.tcr,actual_mair=observed.mair;
	if(actual_root!=root||actual_upper||actual_control!=control||actual_tcr!=tcr||actual_mair!=mair)return EFI_DEVICE_ERROR;
#if defined(EFI_HANDOFF_SWITCH_REGIMES)
	const handoff_regime loader={
		.lower=root,
		.upper=0,
		.control=control,
		.tcr=tcr,
		.mair=mair,
	};
#endif
	status=system->con_stdout->output_string(system->con_stdout,L"EFI_ARM64_PENDING_MMU_PASS: pre-EBS register readback\r\n");
	if(status!=EFI_SUCCESS)return status;
	uintn_t size=0,key=0,stride=0;
	uint32_t version=0;
	status=boot->get_mem_map(&size,NULL,&key,&stride,&version);
	if(status!=EFI_BUFFER_TOO_SMALL||!size||!stride)return EFI_DEVICE_ERROR;
	uintn_t capacity=size+256*stride;
	void*map=NULL;
	status=boot->alloc_pool(efi_loader_data,capacity,&map);
	if(status!=EFI_SUCCESS)return status;
	status=EFI_INVALID_PARAMETER;
#if defined(EFI_HANDOFF_RUNTIME_FAULT)
	status=console_range(system->con_stdout,(uint64_t)&&efi_runtime_faulting_access,(uint64_t)&&efi_runtime_faulting_access_end);
	if(status!=EFI_SUCCESS)return status;
	status=EFI_INVALID_PARAMETER;
#endif
	for(unsigned retry=0;retry<8;retry++){
		size=capacity;
#if defined(EFI_HANDOFF_SWITCH_REGIMES)
		switch_regime(&firmware);
#endif
		status=boot->get_mem_map(&size,map,&key,&stride,&version);
#if defined(EFI_HANDOFF_SWITCH_REGIMES)
		switch_regime(&loader);
#endif
		if(status!=EFI_SUCCESS)return status;
#if defined(EFI_HANDOFF_SWITCH_REGIMES)
		switch_regime(&firmware);
#endif
#if defined(EFI_HANDOFF_HVC)
		status=efi_mmu_hvc_exit(image,key,boot->exit_boot_services);
#else
		status=boot->exit_boot_services(image,key);
#endif
#if defined(EFI_HANDOFF_SWITCH_REGIMES)
		bool applied=true;
		if(status==EFI_SUCCESS){
			read_pending(&observed);
			actual_root=observed.lower,actual_upper=observed.upper,actual_control=observed.control,actual_tcr=observed.tcr,actual_mair=observed.mair;
			applied=actual_root==firmware.lower&&actual_upper==firmware.upper&&actual_control==firmware.control&&
				actual_tcr==firmware.tcr&&actual_mair==firmware.mair;
		}
		switch_regime(&loader);
		if(!applied){
			uart("FAIL: EBS did not apply the firmware call's pending MMU configuration\r\n");
			return EFI_DEVICE_ERROR;
		}
#endif
		if(status==EFI_SUCCESS)break;
		if(status!=EFI_INVALID_PARAMETER)return status;
	}
	if(status!=EFI_SUCCESS)return status;
#if defined(EFI_HANDOFF_RUNTIME_FAULT)
	goto efi_runtime_faulting_access;
	efi_runtime_faulting_access:
	*(volatile uint64_t*)(uintptr_t)UINT64_C(0xbeefdeadbeefdead);
	efi_runtime_faulting_access_end:
	for(;;)__asm__ volatile("wfe");
#endif
#if defined(EFI_HANDOFF_SWITCH_REGIMES)
	uart("EFI_ARM64_SWITCHED_CALL_PASS: firmware and loader contexts restored across EBS\r\n");
#endif
#if defined(EFI_HANDOFF_HVC)
	if(exit_notifications!=1||exit_notification_failed){
		uart("FAIL: ExitBootServices notification did not complete before native return\r\n");
		return EFI_DEVICE_ERROR;
	}
	uart("EFI_ARM64_HVC_HANDOFF_PASS: physical HVC service returned after EBS\r\n");
#endif
	__asm__ volatile("mrs %0, CurrentEL":"=r"(level));
#if defined(EFI_HANDOFF_FRAMEBUFFER)
	/* No GOP calls or auxiliary kernel workers exist after this point. Only
	 * stores to the original physical framebuffer can change native scanout. */
	if(graphics_mode->fb_base.uintn!=framebuffer){
		uart("FAIL: GOP framebuffer PA changed at EBS\r\n");
		return EFI_DEVICE_ERROR;
	}
	for(unsigned y=0;y<32;y++)for(unsigned x=0;x<32;x++)pixels[y*scan+x]=UINT32_C(0x0011c953);
	__asm__ volatile("dsb sy":::"memory");
	uart("EFI_FRAMEBUFFER_HANDOFF_READY: original PA written after EBS\r\n");
	volatile uint32_t*uart_flags=(void*)(uintn_t)(HANDOFF_UART_BASE+HANDOFF_UART_FLAGS);
	volatile uint32_t*uart_data=(void*)(uintn_t)(HANDOFF_UART_BASE+HANDOFF_UART_DATA);
	uint64_t counter,frequency,start;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	__asm__ volatile("mrs %0,cntvct_el0":"=r"(start));
	bool acknowledged=false;
	for(;;){
		if(!(*uart_flags&HANDOFF_UART_RX_EMPTY)&&(*uart_data&255U)=='c'){
			acknowledged=true;
			break;
		}
		__asm__ volatile("mrs %0,cntvct_el0":"=r"(counter));
		if(counter-start>frequency*10U)break;
		__asm__ volatile("yield":::"memory");
	}
	if(!acknowledged){
		uart("FAIL: post-EBS native framebuffer was not observed\r\n");
		return EFI_DEVICE_ERROR;
	}
	uart("EFI_FRAMEBUFFER_HANDOFF_PASS: actual native scanout observed\r\n");
#endif
	if(level!=HANDOFF_EL1&&level!=HANDOFF_EL2){
		uart("FAIL: EFI MMU handoff did not enter physical EL1 or EL2\r\n");
		return EFI_DEVICE_ERROR;
	}
	read_pending(&observed);
	actual_root=observed.lower,actual_upper=observed.upper,actual_control=observed.control,actual_tcr=observed.tcr,actual_mair=observed.mair;
	if(actual_root!=root||actual_upper||actual_control!=control||actual_tcr!=tcr||actual_mair!=mair){
		uart("FAIL: EBS did not apply the exact pending MMU configuration\r\n");
		return EFI_DEVICE_ERROR;
	}
	if(level==HANDOFF_EL2){
		uint64_t hcr,vttbr,physical_root,physical_control,physical_tcr,physical_mair;
		__asm__ volatile("mrs %0,hcr_el2; mrs %1,vttbr_el2":"=r"(hcr),"=r"(vttbr));
		__asm__ volatile("mrs %0,ttbr0_el2; mrs %1,sctlr_el2":"=r"(physical_root),"=r"(physical_control));
		__asm__ volatile("mrs %0,tcr_el2; mrs %1,mair_el2":"=r"(physical_tcr),"=r"(physical_mair));
		bool vhe=!!(hcr&HANDOFF_HCR_E2H);
		if(firmware_el2&&!(hcr&HANDOFF_HCR_TGE)){
			uart("FAIL: physical EL2 did not retain pending HCR.TGE\r\n");
			return EFI_DEVICE_ERROR;
		}
		uint64_t wanted_root=root,wanted_control=control,wanted_tcr=tcr;
		if(!vhe){
			wanted_root&=HANDOFF_TABLE_ADDRESS;
			wanted_control=sctlr_el2(control);
			wanted_tcr=tcr_el2(tcr);
		}
		if((hcr&HANDOFF_HCR_VM)||vttbr||physical_root!=wanted_root||physical_control!=wanted_control||
			physical_tcr!=wanted_tcr||physical_mair!=mair){
			uart("FAIL: EL2 regime does not match the pending translation or retains Stage2\r\n");
			return EFI_DEVICE_ERROR;
		}
	}
#if defined(EFI_HANDOFF_MMU_OFF)
	if(level==HANDOFF_EL2)uart("EFI_ARM64_PENDING_MMU_OFF_PASS: real EL2 registers match pending state\r\n");
	else uart("EFI_ARM64_PENDING_MMU_OFF_PASS: real EL1 registers match pending state\r\n");
#else
	if(level==HANDOFF_EL2)uart("EFI_ARM64_PENDING_MMU_ON_PASS: real EL2 registers match pending state\r\n");
	else uart("EFI_ARM64_PENDING_MMU_ON_PASS: real EL1 registers match pending state\r\n");
#endif
	uint64_t affinity;
	__asm__ volatile("mrs %0, mpidr_el1":"=r"(affinity));
	if(affinity&UINT64_C(0xff00ffffff)){
		uart("FAIL: EFI MMU handoff did not select BSP\r\n");
		return EFI_DEVICE_ERROR;
	}
	for(unsigned index=1;index<cpus;index++)if(!cpu_off(index)){
		uart("FAIL: EFI MMU handoff left a secondary CPU online\r\n");
		return EFI_DEVICE_ERROR;
	}
	uart(cpus==1?"EFI_ARM64_CPUS_OFF_PASS: 0\r\n":"EFI_ARM64_CPUS_OFF_PASS: 3\r\n");
	control|=HANDOFF_SCTLR_M|HANDOFF_SCTLR_C|HANDOFF_SCTLR_I;
	const handoff_regime final={.lower=root,.upper=0,.control=control,.tcr=tcr,.mair=mair};
	switch_regime(&final);
	uint64_t actual;
	if(level==HANDOFF_EL2)__asm__ volatile("mrs %0,sctlr_el2":"=r"(actual));
	else __asm__ volatile("mrs %0,sctlr_el1":"=r"(actual));
	if(!(actual&1)){
		uart("FAIL: EFI saved firmware MMU was not enabled\r\n");
		return EFI_DEVICE_ERROR;
	}
	if(*last!=UINT64_C(0xabcdef1234567890)){
		uart("FAIL: EFI additional allocation arena did not survive physical MMU handoff\r\n");
		return EFI_DEVICE_ERROR;
	}
	efi_time time={0};
	if(system->runtime_services->get_time(&time,NULL)!=EFI_SUCCESS||time.year<1900){
		uart("FAIL: EFI retained RS with saved firmware MMU\r\n");
		return EFI_DEVICE_ERROR;
	}
	if(!p0_after_exit(system,map,size,stride)){
		uart("FAIL: EFI P0 retained tables or advertised runtime services\r\n");
		return EFI_DEVICE_ERROR;
	}
	uart("EFI_P0_RUNTIME_PASS: reserved identity tables and advertised services after EBS\r\n");
	if(level==HANDOFF_EL2)uart("EFI_ARM64_SHADOW_MMU_ON_PASS: physical EL2 saved TTBR0 and retained RS\r\n");
	else uart("EFI_ARM64_SHADOW_MMU_ON_PASS: physical EL1 saved TTBR0 and retained RS\r\n");
	if(level==HANDOFF_EL2){
		if(firmware_el2){
			uint64_t routing;
			__asm__ volatile("mrs %0,hcr_el2":"=r"(routing));
			routing&=~HANDOFF_HCR_TGE;
			__asm__ volatile("msr hcr_el2,%0; isb"::"r"(routing):"memory");
		}
		efi_handoff_clock_probe clock;
		if(!efi_handoff_clock_start(system->runtime_services,&clock)){
			uart("FAIL: retained clock offset probe could not start at EL2\r\n");
			return EFI_DEVICE_ERROR;
		}
		if(!enter_el1(&final)){
			uart("FAIL: EL2 loader writes did not reach the EL1 register bank\r\n");
			return EFI_DEVICE_ERROR;
		}
		if(!efi_handoff_clock_verify(system->runtime_services,&clock)){
			uart("FAIL: retained RTC changed after CNTVOFF and the actual EL2 to EL1 transition\r\n");
			return EFI_DEVICE_ERROR;
		}
		uart("EFI_ARM64_EL1_BANK_PASS: post-EBS EL2 to EL1 MSR and ERET\r\n");
		uart("EFI_ARM64_RUNTIME_CLOCK_OFFSET_PASS: RTC survives native CNTVOFF changes\r\n");
	}
	system->runtime_services->reset_system(RESET_SHUTDOWN,EFI_SUCCESS,0,NULL);
	return EFI_DEVICE_ERROR;
}
