/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"

static bool named(acpi_object_kind kind){
	return kind==ACPI_OBJECT_CPU||kind==ACPI_OBJECT_UART||kind==ACPI_OBJECT_PCI_ROOT;
}

static bool valid_name(const char*name){
	if(!name||name[4])return false;
	for(unsigned i=0;i<4;i++){
		if(name[i]=='_'||(name[i]>='A'&&name[i]<='Z'))continue;
		if(i&&name[i]>='0'&&name[i]<='9')continue;
		return false;
	}
	return true;
}

static bool span(uint64_t base,uint64_t size){
	return size&&base<=UINT64_MAX-size;
}

static bool overlap(uint64_t left,uint64_t size,uint64_t right,uint64_t other){
	return left<right+other&&right<left+size;
}

static int shape(const acpi_object_description*object){
	if((unsigned)object->kind>=ACPI_OBJECT_KIND_COUNT)return EINVAL;
	if(named(object->kind)&&!valid_name(object->name))return EINVAL;
	switch(object->kind){
		case ACPI_OBJECT_CPU:
			if(object->cpu.mpidr&~UINT64_C(0x000000ff00ffffff))return EINVAL;
			return 0;
		case ACPI_OBJECT_GIC:
			if(!span(object->gic.distributor,object->gic.distributor_size))return EINVAL;
			if(object->gic.maintenance_gsi&&(object->gic.maintenance_gsi<16||object->gic.maintenance_gsi>=32))return EINVAL;
			if(object->gic.version==ACPI_GIC_V2)
				return span(object->gic.cpu_interface,object->gic.cpu_interface_size)?0:EINVAL;
			if(object->gic.version!=ACPI_GIC_V3&&object->gic.version!=ACPI_GIC_V4)return EINVAL;
			return span(object->gic.redistributor,object->gic.redistributor_size)?0:EINVAL;
		case ACPI_OBJECT_TIMER:
			for(unsigned i=0;i<ACPI_TIMER_INDEX_COUNT;i++){
				if(object->timer.flags[i]&~(ACPI_TIMER_INTERRUPT_EDGE|ACPI_TIMER_INTERRUPT_LOW|ACPI_TIMER_ALWAYS_ON))return EINVAL;
				if(object->timer.gsi[i]&&(object->timer.gsi[i]<16||object->timer.gsi[i]>=32))return EINVAL;
			}
			return object->timer.gsi[ACPI_TIMER_VIRTUAL]?0:EINVAL;
		case ACPI_OBJECT_UART:
			if((unsigned)object->uart.type>ACPI_SERIAL_GENI)return EINVAL;
			if(object->uart.width!=ACPI_SERIAL_8BIT&&object->uart.width!=ACPI_SERIAL_32BIT)return EINVAL;
			return span(object->uart.base,object->uart.size)&&object->uart.gsi>=32?0:EINVAL;
		case ACPI_OBJECT_PCI_ROOT:
			if(object->pci_root.first_bus>object->pci_root.last_bus||!span(object->pci_root.ecam,object->pci_root.size))return EINVAL;
			/* MCFG only requires page alignment, not a whole megabyte. */
			if(object->pci_root.ecam%((uint64_t)1<<12))return EINVAL;
			if(object->pci_root.ecam<((uint64_t)object->pci_root.first_bus<<20))return EINVAL;
			uint64_t required=((uint64_t)object->pci_root.last_bus-object->pci_root.first_bus+1)<<20;
			return required<=object->pci_root.size?0:EINVAL;
		case ACPI_OBJECT_PCI_WINDOW:
			if(!object->pci_window.parent||(unsigned)object->pci_window.type>ACPI_PCI_PREFETCH)return EINVAL;
			return span(object->pci_window.bus,object->pci_window.size)&&span(object->pci_window.cpu,object->pci_window.size)?0:EINVAL;
		case ACPI_OBJECT_PCI_ROUTE:
			return object->pci_route.parent&&object->pci_route.slot<32&&object->pci_route.pin<4&&object->pci_route.gsi>=32?0:EINVAL;
		case ACPI_OBJECT_FIRMWARE:return (unsigned)object->firmware.psci<=ACPI_PSCI_HVC?0:EINVAL;
		case ACPI_OBJECT_GIC_MSI:
			if(!span(object->gic_msi.base,object->gic_msi.size)||object->gic_msi.first<32||!object->gic_msi.count)return EINVAL;
			return object->gic_msi.first+object->gic_msi.count<=1020?0:EINVAL;
		case ACPI_OBJECT_GIC_REDIST:
			/* Redistributor frames are 64 KiB aligned. */
			return object->gic_redist.base&&!(object->gic_redist.base&0xffffU)?0:EINVAL;
		case ACPI_OBJECT_PMU:return object->pmu.gsi>=16&&object->pmu.gsi<1020?0:EINVAL;
		case ACPI_OBJECT_MACHINE:
			for(unsigned i=0;i<sizeof(object->machine.oem_id);i++)
				if(object->machine.oem_id[i]<0x20||object->machine.oem_id[i]>0x7e)return EINVAL;
			for(unsigned i=0;i<sizeof(object->machine.oem_table_id);i++)
				if(object->machine.oem_table_id[i]<0x20||object->machine.oem_table_id[i]>0x7e)return EINVAL;
			return 0;
		case ACPI_OBJECT_AML:return object->aml.data&&object->aml.size?0:EINVAL;
		case ACPI_OBJECT_TABLE:
			if(!object->table.data||!object->table.size)return EINVAL;
			for(unsigned i=0;i<4;i++){
				char c=object->table.signature[i];
				if(!(c>='A'&&c<='Z')&&!(c>='0'&&c<='9'))return EINVAL;
			}
			/* Tables the generator builds itself cannot be replaced. */
			if(
				!memcmp(object->table.signature,"FACP",4)||!memcmp(object->table.signature,"APIC",4)||
				!memcmp(object->table.signature,"DSDT",4)||!memcmp(object->table.signature,"XSDT",4)||
				!memcmp(object->table.signature,"FACS",4)||!memcmp(object->table.signature,"GTDT",4)||
				!memcmp(object->table.signature,"SPCR",4)||!memcmp(object->table.signature,"MCFG",4)
			)return EINVAL;
			return 0;
		case ACPI_OBJECT_TIMER_BLOCK:
			if(!object->timer_block.count||object->timer_block.count>ACPI_TIMER_BLOCK_FRAMES)return EINVAL;
			if(!object->timer_block.control||object->timer_block.control==UINT64_MAX)return EINVAL;
			for(unsigned i=0;i<object->timer_block.count;i++){
				const acpi_timer_frame*frame=object->timer_block.frames+i;
				if(frame->number>7||!frame->base||frame->gsi<32)return EINVAL;
				if(frame->flags&~(ACPI_TIMER_INTERRUPT_EDGE|ACPI_TIMER_INTERRUPT_LOW))return EINVAL;
				if(frame->virtual_flags&~(ACPI_TIMER_INTERRUPT_EDGE|ACPI_TIMER_INTERRUPT_LOW))return EINVAL;
			}
			return 0;
		default:return EINVAL;
	}
}

int acpi_description_check_object(const acpi_description_builder*builder,acpi_object_token token,const acpi_object_description*object){
	int error=shape(object);
	if(error)return error;
	for(unsigned i=0;i<builder->count;i++){
		const acpi_object_entry*entry=builder->entries[i];
		if(i+1==token||!entry->assigned)continue;
		const acpi_object_description*other=&entry->object;
		if(named(object->kind)&&named(other->kind)&&!strcmp(object->name,other->name))return EEXIST;
		if(object->kind!=other->kind)continue;
		switch(object->kind){
			case ACPI_OBJECT_CPU:
				if(object->cpu.mpidr==other->cpu.mpidr)return EEXIST;
				break;
			case ACPI_OBJECT_PCI_ROOT:
				if(
					object->pci_root.segment==other->pci_root.segment&&object->pci_root.first_bus<=other->pci_root.last_bus&&
					other->pci_root.first_bus<=object->pci_root.last_bus
				)return EEXIST;
				if(overlap(object->pci_root.ecam,object->pci_root.size,other->pci_root.ecam,other->pci_root.size))return EADDRINUSE;
				break;
			case ACPI_OBJECT_UART:
				if(overlap(object->uart.base,object->uart.size,other->uart.base,other->uart.size))return EADDRINUSE;
				break;
			case ACPI_OBJECT_PCI_WINDOW:
				if(object->pci_window.parent!=other->pci_window.parent)continue;
				if((object->pci_window.type==ACPI_PCI_IO)!=(other->pci_window.type==ACPI_PCI_IO))continue;
				if(overlap(object->pci_window.bus,object->pci_window.size,other->pci_window.bus,other->pci_window.size))return EADDRINUSE;
				continue;
			case ACPI_OBJECT_PCI_ROUTE:
				if(
					object->pci_route.parent==other->pci_route.parent&&object->pci_route.slot==other->pci_route.slot&&
					object->pci_route.pin==other->pci_route.pin
				)return EEXIST;
				continue;
			case ACPI_OBJECT_GIC_MSI:
				if(overlap(object->gic_msi.base,object->gic_msi.size,other->gic_msi.base,other->gic_msi.size))return EADDRINUSE;
				if(
					object->gic_msi.first<other->gic_msi.first+other->gic_msi.count&&
					other->gic_msi.first<object->gic_msi.first+object->gic_msi.count
				)return EEXIST;
				break;
			case ACPI_OBJECT_GIC_REDIST:
				if(object->gic_redist.base==other->gic_redist.base)return EADDRINUSE;
				break;
			case ACPI_OBJECT_PMU:break;
			case ACPI_OBJECT_TABLE:
				if(!memcmp(object->table.signature,other->table.signature,4))return EEXIST;
				continue;
			case ACPI_OBJECT_TIMER_BLOCK:
				if(object->timer_block.control==other->timer_block.control)return EADDRINUSE;
				break;
			default:return EEXIST;
		}
		if(object->uid==other->uid)return EEXIST;
	}
	return 0;
}

int acpi_description_check_links(const acpi_description_builder*builder){
	for(unsigned i=0;i<builder->count;i++){
		const acpi_object_entry*entry=builder->entries[i];
		if(!entry->assigned)return ENOENT;
		const acpi_object_description*object=&entry->object;
		acpi_object_token parent=ACPI_OBJECT_TOKEN_NONE;
		if(object->kind==ACPI_OBJECT_PCI_WINDOW)parent=object->pci_window.parent;
		else if(object->kind==ACPI_OBJECT_PCI_ROUTE)parent=object->pci_route.parent;
		else continue;
		if(!parent||parent>builder->count||!builder->entries[parent-1]->assigned)return ENOENT;
		if(builder->entries[parent-1]->object.kind!=ACPI_OBJECT_PCI_ROOT)return EINVAL;
	}
	return 0;
}
