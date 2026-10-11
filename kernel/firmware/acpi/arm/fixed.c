/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"generate-private.h"

#define ACPI_FADT_HARDWARE_REDUCED (1U<<20)
#define ACPI_FADT_PSCI_COMPLIANT (1U<<0)
#define ACPI_FADT_PSCI_HVC (1U<<1)
#define ACPI_SPCR_GIC (1U<<3)

typedef enum acpi_spcr_interface{ACPI_SPCR_PL011=3,ACPI_SPCR_SBSA=14}acpi_spcr_interface;
typedef enum acpi_spcr_baud{ACPI_SPCR_BAUD_KEEP,ACPI_SPCR_BAUD_9600=3,ACPI_SPCR_BAUD_19200,ACPI_SPCR_BAUD_57600=6,ACPI_SPCR_BAUD_115200}acpi_spcr_baud;

static acpi_spcr_baud baud_rate(uint32_t rate){
	switch(rate){
		case 9600:return ACPI_SPCR_BAUD_9600;
		case 19200:return ACPI_SPCR_BAUD_19200;
		case 57600:return ACPI_SPCR_BAUD_57600;
		case 115200:return ACPI_SPCR_BAUD_115200;
		default:return ACPI_SPCR_BAUD_KEEP;
	}
}

static int spcr(acpi_arm_generation*generation){
	if(!generation->console)return 0;
	const acpi_object_description*uart=generation->console;
	acpi_arm_spcr table={0};
	table.interface=uart->uart.type==ACPI_SERIAL_PL011?ACPI_SPCR_PL011:ACPI_SPCR_SBSA;
	table.base=(acpi_gas){.space=0,.width=uart->uart.width,.access=uart->uart.width==ACPI_SERIAL_32BIT?3:1,.address=uart->uart.base};
	table.interrupt_type=ACPI_SPCR_GIC;
	table.gsi=uart->uart.gsi;
	table.baud=baud_rate(uart->uart.baud);
	table.stop_bits=1;
	table.pci_device=UINT16_MAX;
	table.pci_vendor=UINT16_MAX;
	acpi_table_token token;
	return acpi_set_add_table(
		generation->tables,"SPCR",2,(uint8_t*)&table+sizeof(acpi_header),sizeof(table)-sizeof(acpi_header),&token
	);
}

int acpi_arm_add_fixed(acpi_arm_generation*generation,acpi_table_token dsdt){
	acpi_arm_fadt fadt={0};
	fadt.flags=ACPI_FADT_HARDWARE_REDUCED;
	fadt.arm_boot_arch=ACPI_FADT_PSCI_COMPLIANT;
	if(generation->firmware->firmware.psci==ACPI_PSCI_HVC)fadt.arm_boot_arch|=ACPI_FADT_PSCI_HVC;
	fadt.minor=6;
	acpi_table_token token;
	int error=acpi_set_add_table(
		generation->tables,"FACP",6,(uint8_t*)&fadt+sizeof(acpi_header),sizeof(fadt)-sizeof(acpi_header),&token
	);
	if(error)return error;
	if((error=acpi_set_link(generation->tables,token,ACPI_TABLE_LINK_DSDT,dsdt)))return error;
	acpi_arm_gtdt gtdt={0};
	gtdt.control_base=UINT64_MAX;
	gtdt.read_base=UINT64_MAX;
	for(unsigned i=0;i<ACPI_TIMER_INDEX_COUNT;i++){
		gtdt.timers[i].gsi=generation->timer->timer.gsi[i];
		gtdt.timers[i].flags=generation->timer->timer.flags[i];
	}
	error=acpi_set_add_table(
		generation->tables,"GTDT",3,(uint8_t*)&gtdt+sizeof(acpi_header),sizeof(gtdt)-sizeof(acpi_header),&token
	);
	if(error)return error;
	return spcr(generation);
}
