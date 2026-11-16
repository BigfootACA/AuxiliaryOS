/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"metronome-contract.h"
#include<efi/protocols/timestamp.h>
#include<efi/protocols/reset_notification.h>

static const efi_guid metronome_guid=EFI_METRONOME_ARCH_PROTOCOL_GUID;
static const efi_guid control_guid=METRONOME_CONTROL_GUID;
#ifndef EFI_METRONOME_HOLD
static const efi_guid timestamp_guid=EFI_TIMESTAMP_PROTOCOL_GUID;
static const efi_guid reset_guid = EFI_RESET_NOTIFICATION_PROTOCOL_GUID;
#endif
static metronome_control control;
#ifndef EFI_METRONOME_HOLD
static efi_metronome_wait_for_tick original;
static unsigned patched_calls;

static void efiapi reset_notify(efi_reset_type type, efi_status status, uintn_t size, void *data)
{
	(void)type;
	(void)status;
	(void)size;
	(void)data;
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

#ifndef EFI_METRONOME_HOLD
static uint64_t counter(void){
	uint64_t value;
	__asm__ volatile("isb; mrs %0,cntvct_el0":"=r"(value)::"memory");
	return value;
}

static efi_status efiapi patched(efi_metronome_arch_protocol*protocol,uint32_t ticks){
	patched_calls++;
	return original(protocol,ticks);
}
#endif

efi_status efi_entry(efi_handle image,efi_system_table*system){
	efi_boot_services*boot=system->boot_services;
	efi_metronome_arch_protocol*protocol=NULL;
	if(boot->locate_proto(&metronome_guid,NULL,(void**)&protocol)!=EFI_SUCCESS||!protocol)return EFI_NOT_FOUND;
	if(protocol->tick_period<100||protocol->tick_period>2000)return EFI_COMPROMISED_DATA;
	if(boot->install_proto_interface(&image,&control_guid,efi_native_interface,&control)!=EFI_SUCCESS)return EFI_PROTOCOL_ERROR;
#ifdef EFI_METRONOME_HOLD
	control.phase=1;
	(void)protocol->wait_for_tick(protocol,UINT32_MAX);
	return EFI_ABORTED;
#else
	efi_reset_notification_protocol *reset = NULL;
	if (boot->locate_proto(&reset_guid, NULL, (void **)&reset) != EFI_SUCCESS || !reset ||
	    !reset->register_reset_notify || !reset->unregister_reset_notify ||
	    reset->register_reset_notify(reset, NULL) != EFI_INVALID_PARAMETER ||
	    reset->register_reset_notify(reset, reset_notify) != EFI_SUCCESS ||
	    reset->register_reset_notify(reset, reset_notify) != EFI_ALREADY_STARTED ||
	    reset->unregister_reset_notify(reset, reset_notify) != EFI_SUCCESS ||
	    reset->unregister_reset_notify(reset, reset_notify) != EFI_INVALID_PARAMETER)
		return EFI_COMPROMISED_DATA;
	uint64_t frequency;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	if(!frequency)return EFI_DEVICE_ERROR;
	efi_timestamp_protocol*timestamp=NULL;
	efi_timestamp_properties properties={0};
	if(boot->locate_proto(&timestamp_guid,NULL,(void**)&timestamp)!=EFI_SUCCESS||!timestamp||
		!timestamp->get_timestamp||!timestamp->get_properties||
		timestamp->get_properties(NULL)!=EFI_INVALID_PARAMETER||
		timestamp->get_properties(&properties)!=EFI_SUCCESS||properties.frequency!=frequency||
		properties.end_value!=((UINT64_C(1)<<56)-1))return EFI_COMPROMISED_DATA;
	uint64_t stamp=timestamp->get_timestamp();
	if(stamp>properties.end_value)return EFI_COMPROMISED_DATA;
	if(boot->stall(100)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	uint64_t later=timestamp->get_timestamp();
	if(((later-stamp)&properties.end_value)<frequency/20000)return EFI_TIMEOUT;
	if(protocol->wait_for_tick((void*)1,1)!=EFI_INVALID_PARAMETER||protocol->wait_for_tick(protocol,0)!=EFI_SUCCESS)
		return EFI_COMPROMISED_DATA;
	uint32_t period=protocol->tick_period;
	original=protocol->wait_for_tick;
	protocol->wait_for_tick=patched;
	uint64_t before=counter();
	if(protocol->wait_for_tick(protocol,4)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	uint64_t elapsed=counter()-before;
	if(elapsed<frequency*3*period/UINT64_C(10000000)||patched_calls!=1)return EFI_TIMEOUT;
	protocol->tick_period=1;
	before=counter();
	if(protocol->wait_for_tick(protocol,2)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(counter()-before<frequency*period/UINT64_C(10000000))return EFI_TIMEOUT;
	protocol->tick_period=period;
	protocol->wait_for_tick=original;
	if(boot->stall(UINT64_MAX)!=EFI_INVALID_PARAMETER||boot->stall(0)!=EFI_SUCCESS)return EFI_COMPROMISED_DATA;
	before=counter();
	for(unsigned i=0;i<32;i++)if(boot->stall(100)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	elapsed=counter()-before;
	if(elapsed<frequency*32/10000)return EFI_TIMEOUT;
	control.stall_average_us=elapsed*1000000/frequency/32;
	char16 text[]=L"EFI Stall(100us) average: 0x0000000000000000 us\r\n";
	const char16 digits[]=L"0123456789abcdef";
	for(unsigned i=0;i<16;i++)text[43-i]=digits[(control.stall_average_us>>(4*i))&15];
	(void)system->con_stdout->output_string(system->con_stdout,text);
	(void)boot->uninstall_proto_interface(image,&control_guid,&control);
	return system->con_stdout->output_string(system->con_stdout,L"EFI Metronome calibrated waits and mutable methods passed\r\n");
#endif
}
