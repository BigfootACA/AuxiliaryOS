/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"timer-arch-contract.h"

static const efi_guid timer_guid=EFI_TIMER_ARCH_PROTOCOL_GUID;
static const efi_guid loaded_guid=EFI_LOADED_IMAGE_PROTOCOL_GUID;
static const efi_guid driver_guid=EFI_TIMER_DRIVER_GUID;
static const efi_guid exit_guid={0x27abf055,0xb1b8,0x4c26,{0x80,0x48,0x74,0x8f,0x37,0xba,0xa2,0xdf}};
static efi_system_table*table;
static efi_timer_arch_protocol*timer;
static timer_fixture_control control;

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

static void efiapi tick(uint64_t elapsed){
	uint64_t daif;
	__asm__ volatile("mrs %0,daif":"=r"(daif));
	efi_tpl old=table->boot_services->raise_tpl(TPL_HIGH_LEVEL);
	if(old!=TPL_HIGH_LEVEL||!(daif&EFI_TIMER_IRQ_MASK))control.status=EFI_COMPROMISED_DATA;
	table->boot_services->restore_tpl(old);
	control.elapsed=elapsed;
	control.count++;
	control.unload_status=table->boot_services->unload_image(control.image);
	if(control.phase==TIMER_PROBE_PIN_HOLD){
		uint64_t start,now,frequency;
		__asm__ volatile("mrs %0,cntvct_el0":"=r"(start));
		__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
		control.entered=1;
		do{
			if(control.release)break;
			(void)table->boot_services->stall(1000);
			__asm__ volatile("mrs %0,cntvct_el0":"=r"(now));
		}while(now-start<frequency*2);
		control.phase=TIMER_PROBE_ORDINARY;
	}
}

static void efiapi exiting(efi_event event,void*context){
	(void)event;
	(void)context;
	efi_status period=timer->set_timer_period(timer,0);
	efi_status handler=timer->register_handler(timer,NULL);
	if(period==EFI_SUCCESS&&handler==EFI_SUCCESS&&control.count&&control.status==EFI_SUCCESS)
		table->con_stdout->output_string(table->con_stdout,L"EFI Timer exit notification disabled source\r\n");
	else table->con_stdout->output_string(table->con_stdout,L"EFI Timer exit cleanup failed\r\n");
}

static efi_status efiapi unload(efi_handle image){
	return image==control.image?EFI_SUCCESS:EFI_INVALID_PARAMETER;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	table=system;
	control.image=image;
	if(system->boot_services->locate_proto(&timer_guid,NULL,(void**)&timer)!=EFI_SUCCESS)return EFI_NOT_FOUND;
	efi_loaded_image_protocol*loaded=NULL;
	if(system->boot_services->handle_proto(image,&loaded_guid,(void**)&loaded)!=EFI_SUCCESS||!loaded)return EFI_NOT_FOUND;
	loaded->unload=unload;
	if(system->boot_services->install_proto_interface(&image,&driver_guid,efi_native_interface,&control)!=EFI_SUCCESS)return EFI_PROTOCOL_ERROR;
	if(timer->register_handler(timer,tick)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	uint64_t period=0;
	if(timer->get_timer_period(timer,&period)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(timer->set_timer_period(timer,period?:100000)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	efi_event exit_event=NULL;
	if(system->boot_services->create_event_ex(EVT_NOTIFY_SIGNAL,TPL_NOTIFY,exiting,NULL,&exit_guid,&exit_event)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(!period&&timer->get_timer_period(timer,&period)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	if(system->boot_services->stall(period/10*2)!=EFI_SUCCESS||!control.count||control.status!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI Timer resident driver ready\r\n");
}
