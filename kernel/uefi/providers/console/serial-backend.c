/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"console-private.h"
#include<kernel/time/timer.h>

#define EFI_SERIAL_HARDWARE_WAIT_MS 100U

/* Transient driver trylock/idle contention must not become a false EFI device failure. */
int efi_console_serial_backend(
	efi_console_device*device,efi_console_serial_operation operation,
	const serial_configuration*requested,serial_configuration*actual,uint32_t*control
){
	uint64_t deadline=timer_read_milliseconds()+EFI_SERIAL_HARDWARE_WAIT_MS;
	for(;;){
		if(!device->present||!efi_event_live(device->state->domain))return ENODEV;
		int r;
		switch(operation){
			case EFI_CONSOLE_SERIAL_GET_CONFIGURATION:r=tty_endpoint_get_configuration(device->endpoint,actual);break;
			case EFI_CONSOLE_SERIAL_SET_CONFIGURATION:r=tty_endpoint_set_configuration(device->endpoint,requested,actual);break;
			case EFI_CONSOLE_SERIAL_GET_HARDWARE_CONTROL:r=tty_endpoint_get_control(device->endpoint,control);break;
			case EFI_CONSOLE_SERIAL_SET_HARDWARE_CONTROL:r=tty_endpoint_set_control(device->endpoint,*control);break;
			default:return EINVAL;
		}
		if(r!=EBUSY&&r!=EAGAIN)return r;
		if(timer_read_milliseconds()>=deadline)return r;
		if((r=task_msleep_interruptible(1)))return r;
	}
}
