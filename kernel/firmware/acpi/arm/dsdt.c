/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"generate-private.h"

int acpi_arm_aml_integer(aml_node*parent,const char*name,uint64_t value){
	aml_node*node=aml_name(parent,name);
	return node&&aml_integer(node,value)?0:errno?:ENOMEM;
}

int acpi_arm_aml_string(aml_node*parent,const char*name,const char*value){
	aml_node*node=aml_name(parent,name);
	return node&&aml_string(node,value)?0:errno?:ENOMEM;
}

int acpi_arm_aml_resources(aml_node*parent,acpi_resources*resources){
	int error=acpi_resources_finish(resources);
	if(error)return error;
	size_t size=0;
	const void*data=acpi_resources_data(resources,&size);
	aml_node*node=aml_name(parent,"_CRS");
	return data&&node&&aml_buffer(node,data,size)?0:errno?:ENOMEM;
}

static int uart_device(aml_node*scope,const acpi_object_description*object){
	if(object->uart.type==ACPI_SERIAL_GENI)return 0;
	aml_node*dev=aml_device(scope,object->name);
	if(!dev)return errno?:ENOMEM;
	int error=acpi_arm_aml_string(dev,"_HID","ARMH0011");
	if(!error)error=acpi_arm_aml_integer(dev,"_UID",object->uid);
	if(!error)error=acpi_arm_aml_integer(dev,"_STA",15);
	if(error)return error;
	acpi_resources*resources=acpi_resources_create(128);
	if(!resources)return ENOMEM;
	if(object->uart.base<=UINT32_MAX&&object->uart.size<=UINT32_MAX&&object->uart.base+object->uart.size-1<=UINT32_MAX)
		error=acpi_resources_memory32(resources,object->uart.base,object->uart.size,true);
	else error=acpi_resources_address(
		resources,ACPI_RESOURCE_MEMORY,false,object->uart.base,object->uart.base+object->uart.size-1,0,object->uart.size,1
	);
	if(!error)error=acpi_resources_interrupt(
		resources,object->uart.gsi,object->uart.edge?ACPI_RESOURCE_IRQ_EDGE:ACPI_RESOURCE_IRQ_LEVEL,ACPI_RESOURCE_IRQ_HIGH,false
	);
	if(!error)error=acpi_arm_aml_resources(dev,resources);
	acpi_resources_destroy(resources);
	return error;
}

static int cpu_device(aml_node*scope,const acpi_object_description*object){
	aml_node*dev=aml_device(scope,object->name);
	if(!dev)return errno?:ENOMEM;
	int error=acpi_arm_aml_string(dev,"_HID","ACPI0007");
	if(!error)error=acpi_arm_aml_integer(dev,"_UID",object->uid);
	if(!error)error=acpi_arm_aml_integer(dev,"_STA",object->cpu.enabled?15:0);
	return error;
}

int acpi_arm_add_dsdt(acpi_arm_generation*generation,acpi_table_token*token){
	aml_tree*tree=aml_tree_create(1024U*1024U);
	if(!tree)return ENOMEM;
	aml_node*scope=aml_scope(aml_tree_root(tree),"\\_SB_");
	int error=scope?0:errno?:ENOMEM;
	void*bytes=NULL;
	if(!error&&generation->aml&&!aml_raw(scope,generation->aml->aml.data,generation->aml->aml.size))error=errno?:ENOMEM;
	bool processors=generation->aml&&generation->aml->aml.processors;
	for(unsigned i=0;!error&&i<generation->objects->count;i++){
		const acpi_object_description*object=&generation->objects->entries[i]->object;
		switch(object->kind){
			case ACPI_OBJECT_CPU:if(!processors)error=cpu_device(scope,object);break;
			case ACPI_OBJECT_UART:error=uart_device(scope,object);break;
			case ACPI_OBJECT_PCI_ROOT:if(!object->pci_root.described)error=acpi_arm_dsdt_pci(generation,scope,object,i+1);break;
			default:break;
		}
	}
	if(error)goto done;
	size_t size=0;
	error=aml_tree_emit(tree,NULL,&size);
	if(error!=ENOSPC)goto done;
	if(!(bytes=malloc(size))){
		error=ENOMEM;
		goto done;
	}
	if((error=aml_tree_emit(tree,bytes,&size)))goto done;
	error=acpi_set_add_table(generation->tables,"DSDT",2,bytes,size,token);
done:
	free(bytes);
	aml_tree_destroy(tree);
	return error;
}
