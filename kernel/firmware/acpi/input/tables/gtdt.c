/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../private.h"

struct __attribute__((packed)) acpi_gtdt{
	acpi_header header;
	uint64_t counter_block_address;
	uint32_t reserved;
	uint32_t secure_el1_interrupt;
	uint32_t secure_el1_flags;
	uint32_t non_secure_el1_interrupt;
	uint32_t non_secure_el1_flags;
	uint32_t virtual_timer_interrupt;
	uint32_t virtual_timer_flags;
	uint32_t non_secure_el2_interrupt;
	uint32_t non_secure_el2_flags;
	uint64_t counter_read_block_address;
	uint32_t platform_timer_count;
	uint32_t platform_timer_offset;
};

struct __attribute__((packed)) acpi_gtdt_platform_timer{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
};

static struct acpi_timer_info timer_info;

static int handle_gtdt(const acpi_table*table){
	const acpi_header*header=acpi_table_header(table);
	if(header->length<sizeof(struct acpi_gtdt))return EINVAL;
	const struct acpi_gtdt*gtdt=acpi_table_data(table);
	struct acpi_timer_info info={
		.gsiv={
			gtdt->secure_el1_interrupt,gtdt->non_secure_el1_interrupt,
			gtdt->virtual_timer_interrupt,gtdt->non_secure_el2_interrupt,
		},
		.flags={
			gtdt->secure_el1_flags,gtdt->non_secure_el1_flags,
			gtdt->virtual_timer_flags,gtdt->non_secure_el2_flags,
		},
	};
	if(!info.gsiv[1]||!info.gsiv[2])return EINVAL;
	if(gtdt->platform_timer_count){
		if(gtdt->platform_timer_offset<sizeof(*gtdt)||
			gtdt->platform_timer_offset>header->length||
			gtdt->platform_timer_count>
				(header->length-gtdt->platform_timer_offset)/
				sizeof(struct acpi_gtdt_platform_timer))
			return EINVAL;
	}
	timer_info=info;
	log_info("ACPI GTDT physical timer GSIV %u virtual timer GSIV %u",
		info.gsiv[1],info.gsiv[2]);
	return 0;
}

static const struct acpi_table_registration gtdt_registration={
	.signature={'G','T','D','T'},
	.phase=ACPI_PHASE_EARLY,
	.minimum_revision=1,
	.maximum_revision=3,
	.required=false,
	.handle=handle_gtdt,
};

REGISTER_ACPI_TABLE(gtdt,gtdt_registration);

int acpi_timer_firmware(const struct acpi_timer_info**info){
	if(!timer_info.gsiv[1]||!timer_info.gsiv[2])return ENOENT;
	if(info)*info=&timer_info;
	return 0;
}
