/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../private.h"

struct __attribute__((packed)) acpi_madt{
	acpi_header header;
	uint32_t local_interrupt_address;
	uint32_t flags;
};

static int dispatch_madt(uint8_t type,const void*data,size_t length,void*context){
	return acpi_subtable_dispatch(context,type,data,length);
}

static int handle_madt(const acpi_table*table){
	const acpi_header*header=acpi_table_header(table);
	if(header->length<sizeof(struct acpi_madt))return EINVAL;
	const struct acpi_madt*madt=acpi_table_data(table);
	log_info("ACPI MADT local-controller=0x%"FMT_H64" flags=0x%x",
		(uint64_t)madt->local_interrupt_address,madt->flags);
	return acpi_subtable_walk(table,sizeof(*madt),2,dispatch_madt,(void*)table);
}

static const struct acpi_table_registration madt_registration={
	.signature=ACPI_MADT_SIGNATURE,
	.phase=ACPI_PHASE_EARLY,
	.minimum_revision=1,
	.maximum_revision=6,
	.required=true,
	.handle=handle_madt,
};

REGISTER_ACPI_TABLE(madt,madt_registration);
