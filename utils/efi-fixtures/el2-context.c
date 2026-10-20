/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include"el2-context.h"

#define CONTEXT_PAGE_SIZE UINT64_C(4096)
#define CONTEXT_VECTOR_STRIDE 128U
#define CONTEXT_VECTOR_SLOTS 16U
#define CONTEXT_TPIDR1 UINT64_C(0x13572468)
#define CONTEXT_TPIDR2 UINT64_C(0x24681357)
#define CONTEXT_HCR_TGE (UINT64_C(1)<<27)

el2_context_observation efi_el2_observation;
static efi_boot_services*context_boot;
static efi_handle context_image;
static efi_status context_exit_status;
static efi_event context_high_event;
static bool context_services_ok=true;

typedef enum context_callback_slot{
	CONTEXT_CALLBACK_LOW,
	CONTEXT_CALLBACK_HIGH,
	CONTEXT_CALLBACK_TIMER,
	CONTEXT_CALLBACK_COUNT,
}context_callback_slot;

static volatile unsigned context_callbacks[CONTEXT_CALLBACK_COUNT];

static void efiapi context_notify(efi_event event,void*context){
	(void)event;
	volatile unsigned*count=context;
	(*count)++;
	void*pool=NULL;
	if(context_boot->alloc_pool(efi_loader_data,17,&pool)!=EFI_SUCCESS||context_boot->free_pool(pool)!=EFI_SUCCESS)
		context_services_ok=false;
	if(count==&context_callbacks[CONTEXT_CALLBACK_LOW]){
		if(context_boot->signal_event(context_high_event)!=EFI_SUCCESS||context_callbacks[CONTEXT_CALLBACK_HIGH]!=1)
			context_services_ok=false;
	}
}

static bool context_services(void){
	efi_event low=NULL,timer=NULL;
	bool valid=false;
	uint64_t before,after;
	__asm__ volatile("mrs %0,daif":"=r"(before));
	if(context_boot->create_event(EVT_NOTIFY_SIGNAL,TPL_NOTIFY,context_notify,(void*)&context_callbacks[CONTEXT_CALLBACK_HIGH],&context_high_event))
		goto done;
	if(context_boot->create_event(EVT_NOTIFY_SIGNAL,TPL_CALLBACK,context_notify,(void*)&context_callbacks[CONTEXT_CALLBACK_LOW],&low))goto done;
	if(context_boot->signal_event(low)!=EFI_SUCCESS||context_callbacks[CONTEXT_CALLBACK_LOW]!=1||context_callbacks[CONTEXT_CALLBACK_HIGH]!=1)
		goto done;
	if(context_boot->create_event(EVT_TIMER|EVT_NOTIFY_SIGNAL,TPL_CALLBACK,context_notify,(void*)&context_callbacks[CONTEXT_CALLBACK_TIMER],&timer))
		goto done;
	/* A raw masked guest loop must not dispatch a timer. The following
	 * explicit firmware call must dispatch it without changing guest DAIF. */
	if(context_boot->set_timer(timer,timer_relative,UINT64_C(10000000))!=EFI_SUCCESS)goto done;
	uint64_t start,now,frequency;
	__asm__ volatile("mrs %0,cntfrq_el0; mrs %1,cntvct_el0":"=r"(frequency),"=r"(start));
	do{
		__asm__ volatile("yield; mrs %0,cntvct_el0":"=r"(now)::"memory");
	}while(now-start<frequency+frequency/8);
	if(context_callbacks[CONTEXT_CALLBACK_TIMER])goto done;
	if(context_boot->stall(0)!=EFI_SUCCESS||context_callbacks[CONTEXT_CALLBACK_TIMER]!=1)goto done;
	valid=true;
done:
	if(timer)(void)context_boot->close_event(timer);
	if(low)(void)context_boot->close_event(low);
	if(context_high_event)(void)context_boot->close_event(context_high_event);
	__asm__ volatile("mrs %0,daif":"=r"(after));
	return valid&&context_services_ok&&before==after;
}

void efi_el2_context_service(void){
	context_exit_status=context_boot->exit_boot_services(context_image,0);
	if(context_exit_status!=EFI_INVALID_PARAMETER)efi_el2_observation.failed=1;
	context_services_ok=context_services();
	if(!context_services_ok)efi_el2_observation.failed=1;
}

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

static void synchronize_vectors(uint64_t address){
	uint64_t ctr;
	__asm__ volatile("mrs %0,ctr_el0":"=r"(ctr));
	size_t data_line=(size_t)4<<((ctr>>16)&15U),instruction_line=(size_t)4<<(ctr&15U);
	for(uint64_t at=address;at<address+CONTEXT_PAGE_SIZE;at+=data_line)__asm__ volatile("dc cvau,%0"::"r"(at):"memory");
	__asm__ volatile("dsb ish":::"memory");
	for(uint64_t at=address;at<address+CONTEXT_PAGE_SIZE;at+=instruction_line)__asm__ volatile("ic ivau,%0"::"r"(at):"memory");
	__asm__ volatile("dsb ish; isb":::"memory");
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!image||!system||!system->boot_services||!system->con_stdout)return EFI_INVALID_PARAMETER;
	uint64_t level;
	__asm__ volatile("mrs %0,CurrentEL":"=r"(level));
	if(level!=EL2_CONTEXT_LEVEL_EL2)return EFI_UNSUPPORTED;
	uint64_t debug_identity;
	__asm__ volatile("mrs %0,id_aa64dfr0_el1":"=r"(debug_identity));
	efi_boot_services*boot=system->boot_services;
	context_boot=boot;
	context_image=image;
	efi_address vectors={0},stack={0},tables={0};
	efi_status status=boot->alloc_pages(allocate_any_pages,efi_loader_code,1,&vectors);
	if(status!=EFI_SUCCESS)return status;
	status=boot->alloc_pages(allocate_any_pages,efi_loader_data,2,&stack);
	if(status!=EFI_SUCCESS)goto release;
	status=boot->alloc_pages(allocate_any_pages,efi_loader_data,1,&tables);
	if(status!=EFI_SUCCESS)goto release;
	uint64_t root1,root2,control1,control2,tcr1,mair1,old_stack,old_vbar,old_tpidr1,old_tpidr2,old_spsr,old_elr;
	__asm__ volatile("mrs %0,ttbr0_el1; mrs %1,ttbr0_el2; mrs %2,sctlr_el1; mrs %3,sctlr_el2"
		:"=r"(root1),"=r"(root2),"=r"(control1),"=r"(control2));
	__asm__ volatile("mrs %0,tcr_el1; mrs %1,mair_el1; mrs %2,sp_el1; mrs %3,vbar_el2"
		:"=r"(tcr1),"=r"(mair1),"=r"(old_stack),"=r"(old_vbar));
	__asm__ volatile("mrs %0,tpidr_el1; mrs %1,tpidr_el2; mrs %2,spsr_el2; mrs %3,elr_el2"
		:"=r"(old_tpidr1),"=r"(old_tpidr2),"=r"(old_spsr),"=r"(old_elr));
	if(!root1||!root2||root1==root2){
		status=EFI_DEVICE_ERROR;
		goto release;
	}
	memcpy(tables.ptr,(void*)(uintptr_t)root1,CONTEXT_PAGE_SIZE);
	size_t template_size=efi_el2_vector_template_end-efi_el2_vector_template;
	for(unsigned slot=0;slot<CONTEXT_VECTOR_SLOTS;slot++){
		uint8_t*entry=(uint8_t*)vectors.ptr+slot*CONTEXT_VECTOR_STRIDE;
		memcpy(entry,efi_el2_vector_template,template_size);
		*(uint64_t*)(entry+EL2_CONTEXT_VECTOR_HANDLER_OFFSET)=(uintptr_t)efi_el2_context_handler;
	}
	synchronize_vectors(vectors.uintn);
	uint64_t disabled=control1&~UINT64_C(1),lower_stack=stack.uintn+2*CONTEXT_PAGE_SIZE;
	__asm__ volatile("msr sctlr_el1,%0; msr ttbr0_el1,xzr; isb"::"r"(disabled):"memory");
	uint64_t unchanged_root,unchanged_control;
	__asm__ volatile("mrs %0,ttbr0_el2; mrs %1,sctlr_el2":"=r"(unchanged_root),"=r"(unchanged_control));
	bool independent=unchanged_root==root2&&unchanged_control==control2;
	__asm__ volatile(
		"msr ttbr0_el1,%0; msr tcr_el1,%1; msr mair_el1,%2; tlbi vmalle1; dsb sy; isb; msr sctlr_el1,%3; isb;"
		"msr sp_el1,%4; msr vbar_el2,%5; msr tpidr_el1,%6; msr tpidr_el2,%7"
		::"r"(tables.uintn),"r"(tcr1),"r"(mair1),"r"(control1),"r"(lower_stack),"r"(vectors.uintn),
		"r"(CONTEXT_TPIDR1),"r"(CONTEXT_TPIDR2):"memory"
	);
	/* A broken EL1 root must be bypassed by AT while HCR.TGE is set,
	 * without changing the stored SCTLR.M or the active EL2 root. */
	uint64_t*lower_root=tables.ptr;
	uint64_t entry=lower_root[0],old_hcr,observed_hcr,par_bypass,par_walk,stored_control;
	lower_root[0]=0;
	__asm__ volatile("dsb sy; tlbi vmalle1; dsb sy; isb; mrs %0,hcr_el2":"=r"(old_hcr)::"memory");
	uint64_t routing=old_hcr|CONTEXT_HCR_TGE;
	__asm__ volatile(
		"msr hcr_el2,%3; isb; mrs %0,hcr_el2; at s1e1r,%4; isb; mrs %1,par_el1; mrs %2,sctlr_el1"
		:"=&r"(observed_hcr),"=&r"(par_bypass),"=&r"(stored_control):"r"(routing),"r"(vectors.uintn):"memory"
	);
	__asm__ volatile(
		"msr hcr_el2,%1; isb; at s1e1r,%2; isb; mrs %0,par_el1"
		:"=r"(par_walk):"r"(old_hcr),"r"(vectors.uintn):"memory"
	);
	lower_root[0]=entry;
	__asm__ volatile("dsb sy; tlbi vmalle1; dsb sy; isb":::"memory");
	bool tge=observed_hcr==routing&&stored_control==control1&&!(par_bypass&1)&&(par_walk&1)&&
		(par_bypass&UINT64_C(0x0000fffffffff000))==vectors.uintn;
	/* A real firmware call must retain the native clear in the logical bank.
	 * Otherwise the next native export silently reinstalls the old vector. */
	uint64_t lower_vector;
	__asm__ volatile("mrs %0,vbar_el1":"=r"(lower_vector));
	__asm__ volatile("msr vbar_el1,%0; msr vbar_el2,xzr; isb"::"r"(vectors.uintn):"memory");
	bool zero_vector=boot->stall(0)==EFI_SUCCESS;
	uint64_t cleared_vector,retained_lower;
	__asm__ volatile("mrs %0,vbar_el2; mrs %1,vbar_el1":"=r"(cleared_vector),"=r"(retained_lower));
	__asm__ volatile("msr vbar_el1,%0; msr vbar_el2,%1; isb"::"r"(lower_vector),"r"(vectors.uintn):"memory");
	zero_vector=zero_vector&&!cleared_vector&&retained_lower==vectors.uintn;
	uint64_t iterations=128,restored_vector;
	__asm__ volatile(
		"1: msr vbar_el2,xzr; msr vbar_el2,%2; subs %0,%0,#1; b.ne 1b; mrs %1,vbar_el2"
		:"+&r"(iterations),"=r"(restored_vector):"r"(vectors.uintn):"cc","memory"
	);
	zero_vector=zero_vector&&restored_vector==vectors.uintn;
	efi_el2_context_enter();
	uint64_t observed1,observed2;
	__asm__ volatile("mrs %0,CurrentEL; mrs %1,tpidr_el1; mrs %2,tpidr_el2":"=r"(level),"=r"(observed1),"=r"(observed2));
	bool restored=level==EL2_CONTEXT_LEVEL_EL2&&observed1==CONTEXT_TPIDR1&&observed2==CONTEXT_TPIDR2;
	__asm__ volatile(
		"msr sctlr_el1,%0; msr ttbr0_el1,%1; msr tcr_el1,%2; msr mair_el1,%3; tlbi vmalle1; dsb sy; isb;"
		"msr sctlr_el1,%4; msr sp_el1,%5; msr vbar_el2,%6; isb"
		::"r"(disabled),"r"(root1),"r"(tcr1),"r"(mair1),"r"(control1),"r"(old_stack),"r"(old_vbar):"memory"
	);
	__asm__ volatile(
		"msr tpidr_el1,%0; msr tpidr_el2,%1; msr spsr_el2,%2; msr elr_el2,%3"
		::"r"(old_tpidr1),"r"(old_tpidr2),"r"(old_spsr),"r"(old_elr):"memory"
	);
	if(context_exit_status==EFI_UNSUPPORTED)
		(void)system->con_stdout->output_string(system->con_stdout,L"EFI_HVC_BOOT_EXIT_REJECTED: EFI_UNSUPPORTED inside HVC\r\n");
	else if(context_exit_status==EFI_INVALID_PARAMETER)
		(void)system->con_stdout->output_string(system->con_stdout,L"EFI_HVC_BOOT_EXIT_CONTEXT_PASS: invalid MapKey reached Boot Services\r\n");
	if(context_services_ok)
		(void)system->con_stdout->output_string(system->con_stdout,L"EFI_HVC_CALLBACKS_PASS: nested services, TPL, masked timer and DAIF\r\n");
	else (void)system->con_stdout->output_string(system->con_stdout,L"EFI_HVC_CALLBACKS_REJECTED: synchronous firmware work was not completed\r\n");
	if(!independent||!restored||!tge||!zero_vector||efi_el2_observation.failed||efi_el2_observation.count!=EL2_CONTEXT_CALLS||
		efi_el2_observation.level!=EL2_CONTEXT_LEVEL_EL1||efi_el2_observation.tpidr!=CONTEXT_TPIDR1||
		efi_el2_observation.dfr0_low!=debug_identity||efi_el2_observation.dfr0_high!=debug_identity)status=EFI_DEVICE_ERROR;
	else status=system->con_stdout->output_string(system->con_stdout,L"EFI_EL2_BANKS_PASS: EL2/EL1 translation, stacks and repeated HVC returns\r\n");
release:
	if(tables.uintn)(void)boot->free_pages(tables,1);
	if(stack.uintn)(void)boot->free_pages(stack,2);
	if(vectors.uintn)(void)boot->free_pages(vectors,1);
	return status;
}
