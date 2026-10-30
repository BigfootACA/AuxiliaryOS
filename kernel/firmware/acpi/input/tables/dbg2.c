/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../private.h"

struct __attribute__((packed)) acpi_dbg2{
	acpi_header header;
	uint32_t info_offset;
	uint32_t info_count;
};

struct __attribute__((packed)) acpi_dbg2_device{
	uint8_t revision;
	uint16_t length;
	uint8_t register_count;
	uint16_t namepath_length;
	uint16_t namepath_offset;
	uint16_t oem_data_length;
	uint16_t oem_data_offset;
	uint16_t port_type;
	uint16_t port_subtype;
	uint16_t reserved;
	uint16_t base_address_offset;
	uint16_t address_size_offset;
};

static struct acpi_serial_info dbg2_serial;

static int handle_dbg2(const acpi_table*table){
	if(dbg2_serial.valid)return 0;
	const acpi_header*header=acpi_table_header(table);
	if(header->length<sizeof(struct acpi_dbg2))return EINVAL;
	const struct acpi_dbg2*dbg2=acpi_table_data(table);
	const uint8_t*bytes=acpi_table_data(table);
	size_t offset=dbg2->info_offset;
	if(!dbg2->info_count||offset<sizeof(*dbg2)||offset>header->length)return EINVAL;
	for(uint32_t i=0;i<dbg2->info_count;i++){
		if(offset>header->length||header->length-offset<sizeof(struct acpi_dbg2_device))
			return EINVAL;
		const struct acpi_dbg2_device*device=(const void*)(bytes+offset);
		if(device->length<sizeof(*device)||device->length>header->length-offset)return EINVAL;
		if(device->port_type!=0x8000||!device->register_count)goto next;
		if(device->base_address_offset<sizeof(*device)||
			device->base_address_offset>device->length-sizeof(struct acpi_gas))
			return EINVAL;
		const struct acpi_gas*address=(const void*)(bytes+offset+device->base_address_offset);
		struct acpi_serial_info info={
			.uart=*address,
			.interface_type=(uint8_t)device->port_subtype,
			.size=address->access_size?1U<<(address->access_size-1):address->bit_width/8U,
		};
		if(info.uart.address_space!=0||!info.uart.address||!info.size)goto next;
		info.valid=true;
		dbg2_serial=info;
		log_info("ACPI DBG2 type %u at 0x%"FMT_H64,
			info.interface_type,info.uart.address);
		return 0;
		next:
		offset+=device->length;
	}
	return ENOENT;
}

static const struct acpi_table_registration dbg2_registration={
	.signature={'D','B','G','2'},
	.phase=ACPI_PHASE_EARLY,
	.minimum_revision=0,
	.maximum_revision=0,
	.required=false,
	.handle=handle_dbg2,
};

REGISTER_ACPI_TABLE(dbg2,dbg2_registration);

const struct acpi_serial_info*acpi_dbg2_serial_info(void){
	return &dbg2_serial;
}
