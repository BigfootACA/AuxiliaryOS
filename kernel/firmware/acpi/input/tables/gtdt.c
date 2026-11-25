/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../private.h"

struct __attribute__((packed)) acpi_gtdt_v2{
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

struct __attribute__((packed)) acpi_gtdt_v3{
	struct acpi_gtdt_v2 v2;
	uint32_t virtual_el2_interrupt;
	uint32_t virtual_el2_flags;
};

struct __attribute__((packed)) acpi_gtdt_platform_timer{
	uint8_t type;
	uint8_t length;
	uint16_t reserved;
};

static struct acpi_timer_info timer_info;

static int parse_gtdt(const acpi_header*header,const void*data,
	struct acpi_timer_info*result){
	if(header->length<sizeof(struct acpi_gtdt_v2))return EINVAL;
	const struct acpi_gtdt_v2*gtdt=data;
	const struct acpi_gtdt_v3*gtdt_v3=data;
	if(header->revision>=3&&header->length<sizeof(struct acpi_gtdt_v3))return EINVAL;
	struct acpi_timer_info info={
		.gsiv={
			gtdt->secure_el1_interrupt,gtdt->non_secure_el1_interrupt,
			gtdt->virtual_timer_interrupt,gtdt->non_secure_el2_interrupt,
			0,
		},
		.flags={
			gtdt->secure_el1_flags,gtdt->non_secure_el1_flags,
			gtdt->virtual_timer_flags,gtdt->non_secure_el2_flags,
			0,
		},
	};
	if(header->revision>=3){
		info.gsiv[4]=gtdt_v3->virtual_el2_interrupt;
		info.flags[4]=gtdt_v3->virtual_el2_flags;
	}
	if(!info.gsiv[1]&&!info.gsiv[2]&&!info.gsiv[3]&&!info.gsiv[4])return EINVAL;
	if(gtdt->platform_timer_count){
		size_t platform_start=header->revision>=3?sizeof(struct acpi_gtdt_v3):sizeof(*gtdt);
		if(gtdt->platform_timer_offset<platform_start||
			gtdt->platform_timer_offset>header->length||
			gtdt->platform_timer_count>
				(header->length-gtdt->platform_timer_offset)/
				sizeof(struct acpi_gtdt_platform_timer))
			return EINVAL;
	}
	if(result)*result=info;
	return 0;
}

static int handle_gtdt(const acpi_table*table){
	const acpi_header*header=acpi_table_header(table);
	struct acpi_timer_info info;
	int r=parse_gtdt(header,acpi_table_data(table),&info);
	if(r)return r;
	timer_info=info;
	log_info("ACPI GTDT physical timer GSIV %u virtual timer GSIV %u hyp virtual GSIV %u",
		info.gsiv[1],info.gsiv[2],info.gsiv[4]);
	return 0;
}

#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
int acpi_gtdt_parse_test(uint8_t revision,const uint32_t gsiv[5]){
	struct acpi_gtdt_v3 table={0};
	struct acpi_timer_info info;
	table.v2.header.length=sizeof(table);
	table.v2.header.revision=revision;
	table.v2.non_secure_el1_interrupt=gsiv[1];
	table.v2.virtual_timer_interrupt=gsiv[2];
	table.v2.non_secure_el2_interrupt=gsiv[3];
	table.virtual_el2_interrupt=gsiv[4];
	return parse_gtdt(&table.v2.header,&table,&info);
}
#endif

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
	if(!timer_info.gsiv[1]&&!timer_info.gsiv[2]&&
		!timer_info.gsiv[3]&&!timer_info.gsiv[4])return ENOENT;
	if(info)*info=&timer_info;
	return 0;
}
