/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"generate-private.h"
#include<kernel/core/log.h>

#define ACPI_CONSOLE_LIMIT 16U

/* The console candidates are ordered by UID so the choice does not depend
 * on the order in which the providers described their serial ports. */
static void sort_consoles(const acpi_object_description**consoles,unsigned count){
	for(unsigned i=1;i<count;i++){
		const acpi_object_description*entry=consoles[i];
		unsigned j=i;
		while(j&&consoles[j-1]->uid>entry->uid){
			consoles[j]=consoles[j-1];
			j--;
		}
		consoles[j]=entry;
	}
}

static int discover(acpi_arm_generation*generation){
	acpi_description_builder*builder=generation->objects;
	const acpi_description_context*context=&builder->context;
	const acpi_object_description*consoles[ACPI_CONSOLE_LIMIT];
	unsigned console_count=0;
	for(unsigned i=0;i<builder->count;i++){
		if(!builder->entries[i]->assigned)return ENOENT;
		const acpi_object_description*object=&builder->entries[i]->object;
		switch(object->kind){
			case ACPI_OBJECT_GIC:generation->gic=object;break;
			case ACPI_OBJECT_TIMER:generation->timer=object;break;
			case ACPI_OBJECT_FIRMWARE:generation->firmware=object;break;
			case ACPI_OBJECT_CPU:generation->cpus++;break;
			case ACPI_OBJECT_PCI_ROOT:generation->bridges++;break;
			case ACPI_OBJECT_GIC_MSI:generation->msi_frames++;break;
			case ACPI_OBJECT_UART:
				if(!object->uart.console)break;
				if(console_count==ACPI_CONSOLE_LIMIT){
					log_warn("more than %u serial ports claim the console; 0x%"FMT_H64" is ignored",ACPI_CONSOLE_LIMIT,object->uart.base);
					break;
				}
				consoles[console_count++]=object;
				break;
			case ACPI_OBJECT_MACHINE:generation->machine=object;break;
			case ACPI_OBJECT_AML:generation->aml=object;break;
			default:break;
		}
	}
	if(console_count>1){
		sort_consoles(consoles,console_count);
		log_warn(
			"%u serial ports claim the console; %s",console_count,
			context->select_console?"the platform policy selects one":"SPCR describes the lowest UID"
		);
	}
	for(unsigned i=0;i<console_count;i++){
		if(context->select_console&&!context->select_console(consoles[i],context->policy))continue;
		generation->console=consoles[i];
		break;
	}
	if(!generation->gic||!generation->timer||!generation->firmware||!generation->cpus)return ENODEV;
	return 0;
}

acpi_snapshot*acpi_arm_generate(acpi_description_builder*builder){
	if(!builder)EPRET(EINVAL);
	acpi_snapshot*snapshot=NULL;
	acpi_arm_generation generation={.objects=builder};
	mutex_lock_uninterruptible(&builder->lock);
	int error=builder->sealed?discover(&generation):EINVAL;
	if(error)goto done;
	acpi_table_identity identity;
	acpi_set_default_identity(&identity);
	if(generation.machine){
		memcpy(identity.oem_id,generation.machine->machine.oem_id,sizeof(identity.oem_id));
		memcpy(identity.oem_table_id,generation.machine->machine.oem_table_id,sizeof(identity.oem_table_id));
		if(generation.machine->machine.oem_revision)identity.oem_revision=generation.machine->machine.oem_revision;
	}
	if(!(generation.tables=acpi_set_create(&identity))){
		error=ENOMEM;
		goto done;
	}
	acpi_table_token dsdt;
	if((error=acpi_arm_add_dsdt(&generation,&dsdt)))goto done;
	if((error=acpi_arm_add_fixed(&generation,dsdt)))goto done;
	if((error=acpi_arm_add_madt(&generation)))goto done;
	if((error=acpi_arm_add_mcfg(&generation)))goto done;
	if((error=acpi_arm_add_tables(&generation)))goto done;
	if((error=acpi_arm_add_bgrt(&generation)))goto done;
	snapshot=acpi_set_finish(generation.tables);
	if(!snapshot)error=errno?:EINVAL;
done:
	acpi_set_destroy(generation.tables);
	mutex_unlock(&builder->lock);
	if(error)EPRET(error);
	return snapshot;
}
