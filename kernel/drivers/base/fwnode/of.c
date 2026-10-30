/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/fwnode.h>

int fwnode_property_read_u32(const struct fwnode*node,const char*name,uint32_t*value){
	if(!node||!name||!value)return EINVAL;
	if(node->type==FWNODE_ACPI)return acpi_device_property_u32(node->acpi,name,value);
	if(node->type!=FWNODE_OF||!node->of)return ENODEV;
	return of_read_u32(node->of,name,value);
}

int fwnode_property_read_u64(const struct fwnode*node,const char*name,uint64_t*value){
	if(!node||!name||!value)return EINVAL;
	if(node->type==FWNODE_ACPI){
		return acpi_device_property_u64(node->acpi,name,value);
	}
	if(node->type!=FWNODE_OF||!node->of)return ENODEV;
	return of_read_u64(node->of,name,value);
}

int fwnode_property_read_string(
	const struct fwnode*node,const char*name,char*value,size_t size
){
	char*string;
	size_t length;
	if(!node||!name||!value||!size)return EINVAL;
	if(node->type==FWNODE_ACPI)
		return acpi_device_property_string(node->acpi,name,value,size);
	if(node->type!=FWNODE_OF||!node->of)return ENODEV;
	if(!(string=of_read_string(node->of,name,&length)))return ENOENT;
	if(length>=size){
		free(string);
		return ERANGE;
	}
	memcpy(value,string,length);
	value[length]='\0';
	free(string);
	return 0;
}

int fwnode_property_read_u64_array(
	const struct fwnode*node,const char*name,uint64_t*values,size_t capacity,size_t*count
){
	if(!node||!name||!count||(capacity&&!values))return EINVAL;
	if(node->type==FWNODE_ACPI)
		return acpi_device_property_u64_array(node->acpi,name,values,capacity,count);
	return ENOTSUP;
}

int fwnode_get_memory_resource(
	const struct fwnode*node,unsigned index,uint64_t*base,uint64_t*length
){
	if(!node||!base||!length)return EINVAL;
	if(node->type==FWNODE_ACPI)
		return acpi_device_resource_memory(node->acpi,index,base,length);
	if(node->type!=FWNODE_OF||!node->of)return ENODEV;
	return of_address_to_resource(node->of,index,base,length);
}

int fwnode_get_io_resource(
	const struct fwnode*node,unsigned index,uint64_t*base,uint64_t*length
){
	if(!node||!base||!length)return EINVAL;
	if(node->type==FWNODE_ACPI)return acpi_device_resource_io(node->acpi,index,base,length);
	if(node->type!=FWNODE_OF||!node->of)return ENODEV;
	return of_address_to_resource(node->of,index,base,length);
}

int fwnode_get_irq(const struct fwnode*node,unsigned index,unsigned*irq,irq_type*type){
	uint8_t flags;
	if(!node||!irq||!type)return EINVAL;
	if(node->type==FWNODE_ACPI){
		int error=acpi_device_resource_irq(node->acpi,index,irq,&flags);
		if(!error)*type=flags;
		return error;
	}
	if(node->type!=FWNODE_OF||!node->of)return ENODEV;
	return of_irq_get(node->of,(int)index,irq,type);
}
