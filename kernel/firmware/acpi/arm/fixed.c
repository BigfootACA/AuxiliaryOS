/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"generate-private.h"

#define ACPI_FADT_HARDWARE_REDUCED (1U<<20)
#define ACPI_FADT_LOW_POWER_S0_IDLE (1U<<21)
#define ACPI_FADT_PSCI_COMPLIANT (1U<<0)
#define ACPI_FADT_PSCI_HVC (1U<<1)
/* Preferred_PM_Profile, the second byte after the DSDT pointer. */
#define ACPI_FADT_PM_PROFILE 1
#define ACPI_SPCR_GIC (1U<<3)
#define ACPI_SPCR_ANSI 3
#define ACPI_GT_BLOCK 0
#define ACPI_GT_SECURE (1U<<0)
#define ACPI_GT_ALWAYS_ON (1U<<1)
#define ACPI_FACS_VERSION 2

typedef enum acpi_spcr_interface{ACPI_SPCR_PL011=3,ACPI_SPCR_SBSA=14,ACPI_SPCR_GENI=0x13}acpi_spcr_interface;
typedef enum acpi_spcr_baud{ACPI_SPCR_BAUD_KEEP,ACPI_SPCR_BAUD_9600=3,ACPI_SPCR_BAUD_19200,ACPI_SPCR_BAUD_57600=6,ACPI_SPCR_BAUD_115200}acpi_spcr_baud;

typedef struct __attribute__((packed)) acpi_gt_block{
	uint8_t type;
	uint16_t length;
	uint8_t reserved;
	uint64_t control;
	uint32_t count;
	uint32_t offset;
}acpi_gt_block;

typedef struct __attribute__((packed)) acpi_gt_frame{
	uint8_t number;
	uint8_t reserved[3];
	uint64_t base;
	uint64_t el0_base;
	uint32_t gsi;
	uint32_t flags;
	uint32_t virtual_gsi;
	uint32_t virtual_flags;
	uint32_t common_flags;
}acpi_gt_frame;

_Static_assert(sizeof(acpi_gt_block)==20,"GT Block");
_Static_assert(sizeof(acpi_gt_frame)==40,"GT Block timer");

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
	switch(uart->uart.type){
		case ACPI_SERIAL_PL011:table.interface=ACPI_SPCR_PL011;break;
		case ACPI_SERIAL_GENI:table.interface=ACPI_SPCR_GENI;break;
		default:table.interface=ACPI_SPCR_SBSA;break;
	}
	table.base=(acpi_gas){.space=0,.width=uart->uart.width,.access=uart->uart.width==ACPI_SERIAL_32BIT?3:1,.address=uart->uart.base};
	table.interrupt_type=ACPI_SPCR_GIC;
	table.gsi=uart->uart.gsi;
	table.baud=baud_rate(uart->uart.baud);
	table.stop_bits=1;
	table.terminal=ACPI_SPCR_ANSI;
	table.pci_device=UINT16_MAX;
	table.pci_vendor=UINT16_MAX;
	acpi_table_token token;
	return acpi_set_add_table(
		generation->tables,"SPCR",2,(uint8_t*)&table+sizeof(acpi_header),sizeof(table)-sizeof(acpi_header),&token
	);
}

static uint32_t frame_flags(uint32_t flags){
	/* GT frame interrupt flags share the per-processor timer encoding. */
	return flags&(ACPI_TIMER_INTERRUPT_EDGE|ACPI_TIMER_INTERRUPT_LOW);
}

static int gtdt(acpi_arm_generation*generation){
	size_t blocks=0,frames=0;
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind!=ACPI_OBJECT_TIMER_BLOCK)continue;
		blocks++;
		frames+=object->timer_block.count;
	}
	size_t size=sizeof(acpi_arm_gtdt)+blocks*sizeof(acpi_gt_block)+frames*sizeof(acpi_gt_frame);
	uint8_t*bytes=zalloc(size);
	if(!bytes)return ENOMEM;
	acpi_arm_gtdt*table=(acpi_arm_gtdt*)bytes;
	table->control_base=UINT64_MAX;
	table->read_base=UINT64_MAX;
	for(unsigned i=0;i<ACPI_TIMER_INDEX_COUNT;i++){
		table->timers[i].gsi=generation->timer->timer.gsi[i];
		table->timers[i].flags=generation->timer->timer.flags[i];
	}
	table->platform_count=(uint32_t)blocks;
	table->platform_offset=blocks?sizeof(acpi_arm_gtdt):0;
	uint8_t*next=bytes+sizeof(acpi_arm_gtdt);
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind!=ACPI_OBJECT_TIMER_BLOCK)continue;
		acpi_gt_block*block=(acpi_gt_block*)next;
		acpi_gt_frame*frame=(acpi_gt_frame*)(block+1);
		block->type=ACPI_GT_BLOCK;
		block->length=(uint16_t)(sizeof(*block)+object->timer_block.count*sizeof(*frame));
		block->control=object->timer_block.control;
		block->count=object->timer_block.count;
		block->offset=sizeof(*block);
		for(unsigned j=0;j<object->timer_block.count;j++){
			const acpi_timer_frame*source=object->timer_block.frames+j;
			frame[j].number=source->number;
			frame[j].base=source->base;
			frame[j].el0_base=source->el0_base;
			frame[j].gsi=source->gsi;
			frame[j].flags=frame_flags(source->flags);
			frame[j].virtual_gsi=source->virtual_gsi;
			frame[j].virtual_flags=frame_flags(source->virtual_flags);
			frame[j].common_flags=source->always_on?ACPI_GT_ALWAYS_ON:0;
		}
		next+=block->length;
	}
	acpi_table_token token;
	int error=acpi_set_add_table(generation->tables,"GTDT",3,bytes+sizeof(acpi_header),size-sizeof(acpi_header),&token);
	free(bytes);
	return error;
}

int acpi_arm_add_fixed(acpi_arm_generation*generation,acpi_table_token dsdt){
	const acpi_object_description*machine=generation->machine;
	acpi_arm_fadt fadt={0};
	fadt.flags=ACPI_FADT_HARDWARE_REDUCED;
	if(machine){
		fadt.legacy_fixed[ACPI_FADT_PM_PROFILE]=machine->machine.pm_profile;
		if(machine->machine.low_power_idle)fadt.flags|=ACPI_FADT_LOW_POWER_S0_IDLE;
	}
	fadt.arm_boot_arch=ACPI_FADT_PSCI_COMPLIANT;
	if(generation->firmware->firmware.psci==ACPI_PSCI_HVC)fadt.arm_boot_arch|=ACPI_FADT_PSCI_HVC;
	/* As Qualcomm's AcpiTablesDxe publishes it; Linux needs only 5.1. */
	fadt.minor=0;
	acpi_table_token token;
	int error=acpi_set_add_table(
		generation->tables,"FACP",6,(uint8_t*)&fadt+sizeof(acpi_header),sizeof(fadt)-sizeof(acpi_header),&token
	);
	if(error)return error;
	if((error=acpi_set_link(generation->tables,token,ACPI_TABLE_LINK_DSDT,dsdt)))return error;
	if(machine&&machine->machine.low_power_idle){
		/* Hardware-reduced ACPI may omit FACS; S0-idle OSes read it anyway. */
		uint8_t facs[64]={'F','A','C','S',64};
		facs[32]=ACPI_FACS_VERSION;
		acpi_table_token facs_token;
		if((error=acpi_set_add_facs(generation->tables,facs,sizeof(facs),&facs_token)))return error;
		if((error=acpi_set_link(generation->tables,token,ACPI_TABLE_LINK_FACS,facs_token)))return error;
	}
	if((error=gtdt(generation)))return error;
	return spcr(generation);
}
