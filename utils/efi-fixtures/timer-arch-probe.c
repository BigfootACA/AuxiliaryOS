/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"timer-arch-contract.h"

extern const uint8_t _binary_timer_arch_driver_efi_start[],_binary_timer_arch_driver_efi_end[];
static const efi_guid timer_guid=EFI_TIMER_ARCH_PROTOCOL_GUID;
static const efi_guid control_guid=EFI_TIMER_CONTROL_GUID;
static const efi_guid driver_guid=EFI_TIMER_DRIVER_GUID;
static efi_system_table*table;
static efi_timer_arch_protocol*timer;
static efi_timer_arch_get_period original_get;
static timer_fixture_control control;
static unsigned patches;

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

static uint64_t daif(void){
	uint64_t value;
	__asm__ volatile("mrs %0,daif":"=r"(value)::"memory");
	return value;
}

static bool check(bool success,const char16*message){
	if(success)return true;
	table->con_stdout->output_string(table->con_stdout,L"EFI Timer probe failed: ");
	table->con_stdout->output_string(table->con_stdout,(char16*)message);
	table->con_stdout->output_string(table->con_stdout,L"\r\n");
	return false;
}

static void diagnostic(uint64_t value){
	char16 text[]=L" 0x0000000000000000";
	const char16 digits[]=L"0123456789abcdef";
	for(unsigned i=0;i<16;i++)text[18-i]=digits[(value>>(4*i))&15];
	table->con_stdout->output_string(table->con_stdout,text);
}

static efi_status efiapi get_period(efi_timer_arch_protocol*protocol,uint64_t*period){
	patches++;
	return original_get(protocol,period);
}

static void efiapi tick(uint64_t elapsed){
#ifdef EFI_TIMER_FAULT
	__asm__ volatile("mov x9,xzr; ldr xzr,[x9]":::"x9","memory");
#endif
	efi_boot_services*boot=table->boot_services;
	efi_tpl old=boot->raise_tpl(TPL_HIGH_LEVEL);
	if(old!=TPL_HIGH_LEVEL||!(daif()&EFI_TIMER_IRQ_MASK))control.status=EFI_COMPROMISED_DATA;
	boot->restore_tpl(old);
	uint64_t period=0;
	if(timer->get_timer_period(timer,&period)!=EFI_SUCCESS)control.status=EFI_DEVICE_ERROR;
	control.elapsed=elapsed;
	if(control.phase==TIMER_PROBE_MASKED&&elapsed>control.coalesced)control.coalesced=elapsed;
	control.count++;
	if(control.phase==TIMER_PROBE_NESTED){
		control.phase=TIMER_PROBE_ORDINARY;
		if(boot->stall(2000)!=EFI_SUCCESS)control.status=EFI_DEVICE_ERROR;
	}
}

static bool stable_map(uint64_t period){
	efi_boot_services*boot=table->boot_services;
	void*map=NULL;
	if(boot->alloc_pool(efi_bs_data,65536,&map)!=EFI_SUCCESS)return false;
	uintn_t size=65536,key=0,stride=0;
	uint32_t version=0;
	efi_status first=boot->get_mem_map(&size,map,&key,&stride,&version),last=EFI_NOT_READY;
	bool result=first==EFI_SUCCESS;
	if(result)result=boot->stall(period/10*3)==EFI_SUCCESS;
	uintn_t before=0;
	unsigned calls=0,stable=0;
	/* The map covers all host physical consumers. Require repeated equal-key
	 * windows with actual IRQ delivery; unrelated host writes require a fresh
	 * snapshot, exactly as an EFI loader must retry a stale EBS map key. */
	for(unsigned attempt=0;result&&attempt<10&&stable<2;attempt++){
		size=65536;
		first=boot->get_mem_map(&size,map,&key,&stride,&version);
		if(first!=EFI_SUCCESS){
			result=false;
			break;
		}
		before=key;
		calls=control.count;
		if(boot->stall(period/10*4)!=EFI_SUCCESS){
			result=false;
			break;
		}
		size=65536;
		last=boot->get_mem_map(&size,map,&key,&stride,&version);
		result=last==EFI_SUCCESS&&control.count>calls;
		if(result&&key==before)stable++;
	}
	result=result&&stable==2;
	if(!result){
		table->con_stdout->output_string(table->con_stdout,L"Timer map diagnostics: first/last/key-before/key-after/count-before/count-after");
		diagnostic(first);
		diagnostic(last);
		diagnostic(before);
		diagnostic(key);
		diagnostic(calls);
		diagnostic(control.count);
		table->con_stdout->output_string(table->con_stdout,L"\r\n");
	}
	(void)boot->free_pool(map);
	return check(result,L"live periodic IRQs preserve repeated stable real memory-map keys");
}

static bool resident(efi_handle image,uint64_t period){
	efi_boot_services*boot=table->boot_services;
	efi_handle driver=NULL;
	uintn_t size=_binary_timer_arch_driver_efi_end-_binary_timer_arch_driver_efi_start;
	if(!check(
		boot->load_image(false,image,NULL,(void*)_binary_timer_arch_driver_efi_start,size,&driver)==EFI_SUCCESS&&
		boot->start_image(driver,NULL,NULL)==EFI_SUCCESS,L"load and execute a real resident Timer driver"
	))return false;
	timer_fixture_control*state=NULL;
	if(!check(
		boot->handle_proto(driver,&driver_guid,(void**)&state)==EFI_SUCCESS&&state&&state->image==driver,
		L"resident Timer handler retains its actual LoadedImage identity"
	))return false;
	if(boot->stall(period/10*4)!=EFI_SUCCESS)return false;
	if(!check(
		state->count&&state->status==EFI_SUCCESS&&state->unload_status==EFI_UNSUPPORTED,
		L"IRQ execution uses HIGH_LEVEL, masks IRQs and rejects invalid high-TPL unloading"
	))return false;
	if(!check(boot->unload_image(driver)==EFI_SUCCESS,L"unload unregisters the real producer and cancels pending timer work"))return false;
	return check(timer->register_handler(timer,tick)==EFI_SUCCESS,L"another image can register after producer unload");
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	table=system;
	efi_boot_services*boot=system->boot_services;
	uint64_t saved=daif();
	__asm__ volatile("msr daifclr,#2; isb":::"memory");
	if(!check(boot->locate_proto(&timer_guid,NULL,(void**)&timer)==EFI_SUCCESS&&timer,L"actual Timer architectural protocol"))return EFI_NOT_FOUND;
	uint64_t initial=0,period=0;
	if(!check(
		timer->get_timer_period(timer,&initial)==EFI_SUCCESS&&initial&&
		timer->get_timer_period(timer,NULL)==EFI_INVALID_PARAMETER&&timer->get_timer_period((void*)1,&period)==EFI_INVALID_PARAMETER,
		L"default hardware period and checked GetTimerPeriod outputs"
	))return EFI_COMPROMISED_DATA;
	if(!check(
		timer->register_handler(timer,NULL)==EFI_INVALID_PARAMETER&&
		timer->register_handler(timer,(efi_timer_arch_notify)(uintn_t)1)==EFI_INVALID_PARAMETER,
		L"invalid handler registration has no side effects"
	))return EFI_COMPROMISED_DATA;
	if(!check(
		timer->set_timer_period(timer,UINT64_MAX)==EFI_DEVICE_ERROR&&timer->get_timer_period(timer,&period)==EFI_SUCCESS&&period==initial,
		L"unrepresentable periods preserve the old timer programming"
	))return EFI_COMPROMISED_DATA;
	if(!check(
		timer->set_timer_period(timer,1)==EFI_SUCCESS&&timer->get_timer_period(timer,&period)==EFI_SUCCESS&&period>=initial,
		L"periods round upward to actual clockevent resolution"
	))return EFI_DEVICE_ERROR;
	if(!check(
		boot->install_proto_interface(&image,&control_guid,efi_native_interface,&control)==EFI_SUCCESS,
		L"publish actual IRQ fixture control state"
	))return EFI_PROTOCOL_ERROR;
	original_get=timer->get_timer_period;
	timer->get_timer_period=get_period;
	if(!check(
		timer->register_handler(timer,tick)==EFI_SUCCESS&&timer->register_handler(timer,tick)==EFI_ALREADY_STARTED,
		L"register a handler once with correct duplicate status"
	))return EFI_DEVICE_ERROR;
	control.phase=TIMER_PROBE_NESTED;
	if(boot->stall(period/10*4)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(!check(
		control.count>=2&&patches&&control.status==EFI_SUCCESS&&control.phase==TIMER_PROBE_ORDINARY,
		L"periodic HIGH_LEVEL IRQs run during Stall and permit nested service calls"
	))return EFI_COMPROMISED_DATA;
	control.phase=TIMER_PROBE_MASKED;
	__asm__ volatile("msr daifset,#2":::"memory");
	unsigned before=control.count;
	if(timer->generate_soft_interrupt(timer)!=EFI_SUCCESS||boot->stall(period/10*5)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(!check(control.count==before,L"DAIF masks both periodic and software timer IRQ delivery"))return EFI_COMPROMISED_DATA;
	__asm__ volatile("msr daifclr,#2; isb":::"memory");
	if(boot->stall(0)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(!check(
		control.count>before&&control.coalesced>=period*4&&!(daif()&EFI_TIMER_IRQ_MASK),
		L"unmasking coalesces missed IRQs and returns actual elapsed time with restored DAIF"
	))return EFI_COMPROMISED_DATA;
	control.phase=TIMER_PROBE_ORDINARY;
	efi_tpl old=boot->raise_tpl(TPL_HIGH_LEVEL);
	before=control.count;
	if(timer->generate_soft_interrupt(timer)!=EFI_SUCCESS||boot->stall(period/10*2)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(!check(control.count==before,L"HIGH_LEVEL defers equal-priority IRQs"))return EFI_COMPROMISED_DATA;
	boot->restore_tpl(old);
	if(!check(control.count>before,L"RestoreTPL delivers the pending software interrupt"))return EFI_COMPROMISED_DATA;
	if(!check(timer->set_timer_period(timer,0)==EFI_SUCCESS,L"disable the actual timer source"))return EFI_DEVICE_ERROR;
	before=control.count;
	if(timer->generate_soft_interrupt(timer)!=EFI_SUCCESS||boot->stall(period/10*3)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(!check(
		control.count==before&&timer->get_timer_period(timer,&initial)==EFI_SUCCESS&&!initial,
		L"disabled timer suppresses hardware and soft interrupts"
	))return EFI_COMPROMISED_DATA;
	if(timer->set_timer_period(timer,period)!=EFI_SUCCESS||!stable_map(period))return EFI_COMPROMISED_DATA;
	if(!check(
		timer->register_handler(timer,NULL)==EFI_SUCCESS&&timer->register_handler(timer,NULL)==EFI_INVALID_PARAMETER,
		L"unregister is exact and cancels queued callbacks"
	))return EFI_DEVICE_ERROR;
	timer->get_timer_period=original_get;
	if(!resident(image,period))return EFI_COMPROMISED_DATA;
	if(timer->register_handler(timer,NULL)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	(void)boot->uninstall_proto_interface(image,&control_guid,&control);
	__asm__ volatile("msr daif,%0"::"r"(saved):"memory");
	return system->con_stdout->output_string(system->con_stdout,L"EFI Timer periodic and software IRQs, masks and producer lifetime passed\r\n");
}
