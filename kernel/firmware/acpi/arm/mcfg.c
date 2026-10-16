/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"generate-private.h"

/* Tables a platform provider built whole, such as IORT or PPTT. */
int acpi_arm_add_tables(acpi_arm_generation*generation){
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind!=ACPI_OBJECT_TABLE)continue;
		acpi_table_token token;
		int error=acpi_set_add_table(
			generation->tables,object->table.signature,object->table.revision,object->table.data,object->table.size,&token
		);
		if(error)return error;
	}
	return 0;
}

int acpi_arm_add_mcfg(acpi_arm_generation*generation){
	if(!generation->bridges)return 0;
	size_t size=8+generation->bridges*sizeof(acpi_mcfg_entry);
	uint8_t*payload=zalloc(size);
	if(!payload)return ENOMEM;
	acpi_mcfg_entry*entries=(void*)(payload+8);
	unsigned count=0;
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind!=ACPI_OBJECT_PCI_ROOT)continue;
		acpi_mcfg_entry*entry=entries+count++;
		entry->base=object->pci_root.ecam-((uint64_t)object->pci_root.first_bus<<20);
		entry->segment=object->pci_root.segment;
		entry->first_bus=object->pci_root.first_bus;
		entry->last_bus=object->pci_root.last_bus;
	}
	acpi_table_token token;
	int error=acpi_set_add_table(generation->tables,"MCFG",1,payload,size,&token);
	free(payload);
	return error;
}
