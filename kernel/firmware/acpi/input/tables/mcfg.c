/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../private.h"

#define ACPI_MCFG_SIGNATURE {'M','C','F','G'}

struct __attribute__((packed)) acpi_mcfg_allocation{
	uint64_t base;
	uint16_t segment;
	uint8_t bus_start;
	uint8_t bus_end;
	uint32_t reserved;
};

static int mcfg_handler(const acpi_table*table){
	const acpi_header*header=acpi_table_header(table);
	if(!header||header->length<sizeof(*header)+8)return EINVAL;
	size_t length=header->length-sizeof(*header)-8;
	return length%sizeof(struct acpi_mcfg_allocation)?EINVAL:0;
}

static const struct acpi_table_registration mcfg_registration={
	.signature=ACPI_MCFG_SIGNATURE,
	.phase=ACPI_PHASE_DEVICE,
	.minimum_revision=1,
	.maximum_revision=1,
	.required=false,
	.handle=mcfg_handler,
};

REGISTER_ACPI_TABLE(mcfg,mcfg_registration);

int acpi_pci_mcfg_get(
	unsigned index,uint64_t*base,uint16_t*segment,uint8_t*bus_start,uint8_t*bus_end
){
	acpi_table*table=NULL;
	const struct acpi_mcfg_allocation*entry;
	const acpi_header*header;
	size_t count;
	if(!base||!segment||!bus_start||!bus_end)return EINVAL;
	if(acpi_table_get("MCFG",1,&table))return ENOENT;
	header=acpi_table_header(table);
	if(header->length<sizeof(*header)+8){
		acpi_table_put(table);
		return EINVAL;
	}
	count=(header->length-sizeof(*header)-8)/sizeof(*entry);
	entry=(const void*)((const uint8_t*)header+sizeof(*header)+8);
	if(index>=count||!entry[index].base||entry[index].bus_start>entry[index].bus_end){
		acpi_table_put(table);
		return ENOENT;
	}
	*base=entry[index].base;
	*segment=entry[index].segment;
	*bus_start=entry[index].bus_start;
	*bus_end=entry[index].bus_end;
	acpi_table_put(table);
	return 0;
}
