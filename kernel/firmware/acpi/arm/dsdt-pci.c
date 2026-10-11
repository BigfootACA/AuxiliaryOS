/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"generate-private.h"

static int resource_windows(acpi_arm_generation*generation,aml_node*dev,const acpi_object_description*root,acpi_object_token token){
	acpi_resources*resources=acpi_resources_create(65536);
	if(!resources)return ENOMEM;
	int error=acpi_resources_address(
		resources,ACPI_RESOURCE_BUS,true,root->pci_root.first_bus,root->pci_root.last_bus,0,
		(unsigned)root->pci_root.last_bus-root->pci_root.first_bus+1,0
	);
	unsigned windows=0;
	for(unsigned i=0;!error&&i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind!=ACPI_OBJECT_PCI_WINDOW||object->pci_window.parent!=token)continue;
		if(object->pci_window.cpu<object->pci_window.bus){
			error=ENOTSUP;
			break;
		}
		acpi_resource_address_type type=object->pci_window.type==ACPI_PCI_IO?ACPI_RESOURCE_IO:ACPI_RESOURCE_MEMORY;
		uint8_t flags=object->pci_window.type==ACPI_PCI_IO?3:object->pci_window.type==ACPI_PCI_PREFETCH?7:1;
		error=acpi_resources_address(
			resources,type,true,object->pci_window.bus,object->pci_window.bus+object->pci_window.size-1,
			object->pci_window.cpu-object->pci_window.bus,object->pci_window.size,flags
		);
		windows++;
	}
	if(!error&&!windows)error=ENODEV;
	if(!error)error=acpi_arm_aml_resources(dev,resources);
	acpi_resources_destroy(resources);
	return error;
}

static int interrupt_routes(acpi_arm_generation*generation,aml_node*dev,acpi_object_token token){
	aml_node*package=NULL;
	for(unsigned i=0;i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		if(object->kind!=ACPI_OBJECT_PCI_ROUTE||object->pci_route.parent!=token)continue;
		if(!package){
			aml_node*name=aml_name(dev,"_PRT");
			if(!name||!(package=aml_package(name)))return errno?:ENOMEM;
		}
		aml_node*entry=aml_package(package);
		if(
			!entry||!aml_integer(entry,((uint32_t)object->pci_route.slot<<16)|UINT16_MAX)||
			!aml_integer(entry,object->pci_route.pin)||!aml_integer(entry,0)||!aml_integer(entry,object->pci_route.gsi)
		)return errno?:ENOMEM;
	}
	return 0;
}

int acpi_arm_dsdt_pci(acpi_arm_generation*generation,aml_node*scope,const acpi_object_description*object,acpi_object_token token){
	aml_node*dev=aml_device(scope,object->name);
	if(!dev)return errno?:ENOMEM;
	int error=acpi_arm_aml_string(dev,"_HID","PNP0A08");
	if(!error)error=acpi_arm_aml_string(dev,"_CID","PNP0A03");
	if(!error)error=acpi_arm_aml_integer(dev,"_UID",object->uid);
	if(!error)error=acpi_arm_aml_integer(dev,"_SEG",object->pci_root.segment);
	if(!error)error=acpi_arm_aml_integer(dev,"_BBN",object->pci_root.first_bus);
	if(!error)error=acpi_arm_aml_integer(dev,"_CCA",object->pci_root.coherent?1:0);
	if(!error)error=resource_windows(generation,dev,object,token);
	if(!error)error=interrupt_routes(generation,dev,token);
	return error;
}
