/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../private.h"

struct __attribute__((packed)) acpi_spcr{
	acpi_header header;
	uint8_t interface_type;
	uint8_t reserved[3];
	struct acpi_gas uart;
	uint8_t interrupt_type;
	uint8_t pc_interrupt;
	uint32_t interrupt;
	uint8_t baud_rate;
	uint8_t parity;
	uint8_t stop_bits;
	uint8_t flow_control;
	uint8_t terminal_type;
	uint8_t language;
	uint16_t pci_device_id;
	uint16_t pci_vendor_id;
	uint8_t pci_bus;
	uint8_t pci_device;
	uint8_t pci_function;
	uint32_t pci_flags;
	uint8_t pci_segment;
	uint32_t uart_clock;
	uint32_t precise_baud;
	uint16_t namespace_length;
	uint16_t namespace_offset;
};

static struct acpi_serial_info serial_info;

bool acpi_spcr_length_valid(const acpi_header*header){
	return header&&header->length>=
		offsetof(struct acpi_spcr,baud_rate)+sizeof(((struct acpi_spcr*)0)->baud_rate);
}

static uint32_t baud_code(uint8_t code){
	switch(code){
		case 3:return 9600;
		case 4:return 19200;
		case 6:return 57600;
		case 7:return 115200;
		default:return 0;
	}
}

static int handle_spcr(const acpi_table*table){
	const acpi_header*header=acpi_table_header(table);
	if(!acpi_spcr_length_valid(header))
		return EINVAL;
	const struct acpi_spcr*spcr=acpi_table_data(table);
	struct acpi_serial_info info={
		.uart=spcr->uart,
		.interface_type=spcr->interface_type,
		.interrupt_type=spcr->interrupt_type,
		.gsi=spcr->interrupt?spcr->interrupt:spcr->pc_interrupt,
		.baud=baud_code(spcr->baud_rate),
	};
	if(info.uart.address_space>1)return ENOTSUP;
	if(!info.uart.address||!info.uart.bit_width)return EINVAL;
	if(header->length>=offsetof(struct acpi_spcr,uart_clock)+sizeof(spcr->uart_clock))
		info.uart_clock=spcr->uart_clock;
	if(header->length>=offsetof(struct acpi_spcr,precise_baud)+sizeof(spcr->precise_baud)&&
		spcr->precise_baud)
		info.baud=spcr->precise_baud;
	info.size=info.uart.access_size?1U<<(info.uart.access_size-1):0;
	if(!info.size)info.size=info.uart.bit_width/8U;
	if(!info.size)return EINVAL;
	info.valid=true;
	serial_info=info;
	log_info("ACPI SPCR type %u at 0x%"FMT_H64" gsi %u",info.interface_type,
		info.uart.address,info.gsi);
	return 0;
}

static const struct acpi_table_registration spcr_registration={
	.signature={'S','P','C','R'},
	.phase=ACPI_PHASE_EARLY,
	.minimum_revision=1,
	.maximum_revision=4,
	.required=false,
	.handle=handle_spcr,
};

REGISTER_ACPI_TABLE(spcr,spcr_registration);

int acpi_serial_console(const struct acpi_serial_info**info){
	const struct acpi_serial_info*candidate=serial_info.valid?
		&serial_info:acpi_dbg2_serial_info();
	if(!candidate||!candidate->valid)return ENOENT;
	if(info)*info=candidate;
	return 0;
}
