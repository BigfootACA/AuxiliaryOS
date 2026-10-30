/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "acpi-x86"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/tty/ns16550.h>

extern int x86_isa_irq(unsigned isa,unsigned*irq);

static device*serial_device;

device*acpi_serial_device(void){
	return serial_device;
}

int acpi_platform_create(void){
	const struct acpi_serial_info*info=NULL;
	unsigned irq;
	int error=acpi_serial_console(&info);
	if(error==ENOENT){
		/* PC firmware without SPCR/DBG2 still has the standard COM1 UART. */
		if((error=x86_isa_irq(4,&irq)))return error;
		if((error=ns16550_register_pio(0x3f8,irq)))return error;
		serial_device=ns16550_registered_pio();
		if(!serial_device)return ENODEV;
		log_warn("ACPI has no serial description; using standard COM1");
		return 0;
	}
	if(error)return error;
	/* SPCR types 0-2 all describe a conventional 16550 register layout. */
	if(info->interface_type>2)return ENOTSUP;
	if(info->uart.address_space==1){
		if(info->uart.address>UINT16_MAX)return EOVERFLOW;
		error=ns16550_register_pio((uint16_t)info->uart.address,info->gsi);
		if(!error)serial_device=ns16550_registered_pio();
	}else if(info->uart.address_space==0)
		error=ns16550_register_mmio(info->uart.address,info->gsi);
	else return ENOTSUP;
	if(error)return error;
	if(!serial_device)return ENODEV;
	log_info("ACPI x86 serial at 0x%"FMT_H64", GSI %u",info->uart.address,info->gsi);
	return 0;
}

/* x86_platform_init() has already built the interrupt, timer and CPU state. */
int acpi_platform_probe_cpus(void){
	return 0;
}
