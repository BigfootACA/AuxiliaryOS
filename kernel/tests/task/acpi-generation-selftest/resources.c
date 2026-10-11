/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test-private.h"

void acpi_resource_tests(void){
	acpi_resources*resources=acpi_resources_create(128);
	acpi_generation_check(resources!=NULL,"create a bounded resource-template builder");
	if(!resources)return;
	acpi_generation_check(!acpi_resources_memory32(resources,0x9000000,0x1000,true),"encode a writable fixed UART MMIO resource");
	acpi_generation_check(
		!acpi_resources_interrupt(resources,33,ACPI_RESOURCE_IRQ_LEVEL,ACPI_RESOURCE_IRQ_HIGH,false),
		"encode a level-triggered active-high GSI"
	);
	acpi_generation_check(!acpi_resources_finish(resources),"seal resource descriptors with an EndTag");
	size_t size=0;
	const uint8_t*bytes=acpi_resources_data(resources,&size);
	acpi_generation_check(
		bytes&&size==23&&bytes[0]==0x86&&bytes[12]==0x89&&bytes[15]==1&&bytes[17]==33&&bytes[21]==0x79,
		"resource-template bytes match ACPI memory/interrupt/EndTag layouts"
	);
	acpi_generation_check(acpi_resources_memory32(resources,1,1,true)==EBUSY,"do not append descriptors after EndTag");
	acpi_resources_destroy(resources);
	resources=acpi_resources_create(18);
	if(!resources)return;
	acpi_generation_check(
		!acpi_resources_address(resources,ACPI_RESOURCE_BUS,true,0,255,0,256,0)&&!acpi_resources_finish(resources),
		"encode a PCI bus range with the standard WordBusNumber descriptor"
	);
	bytes=acpi_resources_data(resources,&size);
	acpi_generation_check(
		bytes&&size==18&&bytes[0]==0x88&&bytes[3]==2&&bytes[10]==255&&bytes[14]==0&&bytes[15]==1,
		"retain the complete 256-bus range in a word address descriptor"
	);
	acpi_resources_destroy(resources);
	resources=acpi_resources_create(48);
	if(!resources)return;
	acpi_generation_check(
		!acpi_resources_address(resources,ACPI_RESOURCE_IO,true,0,0xffff,0x3eff0000,0x10000,3),
		"encode a translated PCI IO producer window"
	);
	acpi_generation_check(!acpi_resources_finish(resources),"finish a QWord address descriptor");
	bytes=acpi_resources_data(resources,&size);
	acpi_generation_check(
		bytes&&size==48&&bytes[0]==0x8a&&bytes[3]==1&&bytes[4]==12&&bytes[32]==0xff&&bytes[33]==0x3e,
		"preserve PCI translation and producer flags"
	);
	acpi_resources_destroy(resources);
	resources=acpi_resources_create(2);
	if(!resources)return;
	acpi_generation_check(acpi_resources_memory32(resources,UINT32_MAX,2,true)==EINVAL,"reject wrapping fixed-memory resources");
	acpi_generation_check(acpi_resources_memory32(resources,0x9000000,0x1000,true)==ENOSPC,"reject short resource buffers without partial append");
	acpi_generation_check(!acpi_resources_finish(resources),"a failed append leaves enough space for the original empty EndTag");
	bytes=acpi_resources_data(resources,&size);
	acpi_generation_check(bytes&&size==2&&bytes[0]==0x79&&bytes[1]==0,"failed appends preserve every original resource byte");
	acpi_resources_destroy(resources);
}
