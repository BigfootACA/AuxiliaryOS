/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<acpi.h>
#include<acpica/osl.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/firmware/acpi-input.h>

static int property_error(ACPI_STATUS status){
	switch(status){
		case AE_OK:return 0;
		case AE_NOT_FOUND:return ENOENT;
		case AE_NO_MEMORY:return ENOMEM;
		case AE_BAD_PARAMETER:return EINVAL;
		case AE_TYPE:return EPROTO;
		case AE_BUFFER_OVERFLOW:return ERANGE;
		default:return EIO;
	}
}

static ACPI_OBJECT*find_property(ACPI_OBJECT*package,const char*name){
	ACPI_OBJECT*key;
	if(!package||package->Type!=ACPI_TYPE_PACKAGE)return NULL;
	if(package->Package.Count>=2){
		key=&package->Package.Elements[0];
		if(key->Type==ACPI_TYPE_STRING&&key->String.Pointer&&
			strlen(key->String.Pointer)==key->String.Length&&
			!strcmp(key->String.Pointer,name))
			return &package->Package.Elements[1];
	}
	for(UINT32 i=0;i<package->Package.Count;i++){
		ACPI_OBJECT*found=find_property(&package->Package.Elements[i],name);
		if(found)return found;
	}
	return NULL;
}

static ACPI_OBJECT*property_value(acpi_device*dev,const char*name,ACPI_BUFFER*buffer){
	ACPI_OBJECT*dsd,*value=NULL;
	ACPI_STATUS status;
	if(!dev||!dev->handle||!name||!buffer)return NULL;
	buffer->Length=ACPI_ALLOCATE_BUFFER;
	buffer->Pointer=NULL;
	status=AcpiEvaluateObject(dev->handle,"_DSD",NULL,buffer);
	if(ACPI_FAILURE(status))return NULL;
	dsd=buffer->Pointer;
	if(!dsd||dsd->Type!=ACPI_TYPE_PACKAGE)goto fail;
	value=find_property(dsd,name);
	if(value)return value;
	fail:
	AcpiOsFree(buffer->Pointer);
	buffer->Pointer=NULL;
	buffer->Length=0;
	return NULL;
}

int acpi_device_property_u64(acpi_device*dev,const char*name,uint64_t*value){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*object;
	int error;
	if(!value)return EINVAL;
	if(!(object=property_value(dev,name,&buffer)))return ENOENT;
	if(object->Type!=ACPI_TYPE_INTEGER)error=EPROTO;
	else{
		*value=object->Integer.Value;
		error=0;
	}
	AcpiOsFree(buffer.Pointer);
	return error;
}

int acpi_device_property_u32(acpi_device*dev,const char*name,uint32_t*value){
	uint64_t wide;
	int error;
	if(!value)return EINVAL;
	if((error=acpi_device_property_u64(dev,name,&wide)))return error;
	if(wide>UINT32_MAX)return ERANGE;
	*value=(uint32_t)wide;
	return 0;
}

int acpi_device_property_type(acpi_device*dev,const char*name,enum acpi_property_type*type){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*object;
	if(!type)return EINVAL;
	if(!(object=property_value(dev,name,&buffer)))return ENOENT;
	if(object->Type==ACPI_TYPE_INTEGER)*type=ACPI_PROPERTY_INTEGER;
	else if(object->Type==ACPI_TYPE_STRING)*type=ACPI_PROPERTY_STRING;
	else if(object->Type==ACPI_TYPE_PACKAGE)*type=ACPI_PROPERTY_ARRAY;
	else if(object->Type==ACPI_TYPE_LOCAL_REFERENCE)*type=ACPI_PROPERTY_REFERENCE;
	else *type=ACPI_PROPERTY_UNKNOWN;
	AcpiOsFree(buffer.Pointer);
	return 0;
}

int acpi_device_property_u64_array(
	acpi_device*dev,const char*name,uint64_t*values,size_t capacity,size_t*count
){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*object;
	size_t total;
	if(!count||(capacity&&!values))return EINVAL;
	if(!(object=property_value(dev,name,&buffer)))return ENOENT;
	if(object->Type!=ACPI_TYPE_PACKAGE){
		AcpiOsFree(buffer.Pointer);
		return EPROTO;
	}
	total=object->Package.Count;
	for(size_t i=0;i<total;i++)if(object->Package.Elements[i].Type!=ACPI_TYPE_INTEGER){
		AcpiOsFree(buffer.Pointer);
		return EPROTO;
	}
	if(total>capacity){
		AcpiOsFree(buffer.Pointer);
		return total>UINT32_MAX?ERANGE:ENOSPC;
	}
	for(size_t i=0;i<total;i++)values[i]=object->Package.Elements[i].Integer.Value;
	*count=total;
	AcpiOsFree(buffer.Pointer);
	return 0;
}

int acpi_device_property_string(
	acpi_device*dev,const char*name,char*value,size_t size
){
	ACPI_BUFFER buffer={0};
	ACPI_OBJECT*object;
	int error=0;
	if(!value||!size)return EINVAL;
	if(!(object=property_value(dev,name,&buffer)))return ENOENT;
	if(object->Type!=ACPI_TYPE_STRING||!object->String.Pointer)error=EPROTO;
	else if(object->String.Length>=size)error=ERANGE;
	else{
		memcpy(value,object->String.Pointer,object->String.Length);
		value[object->String.Length]='\0';
	}
	AcpiOsFree(buffer.Pointer);
	return error;
}

int acpi_device_resource_memory(
	acpi_device*dev,unsigned index,uint64_t*base,uint64_t*length
){
	if(!dev||!base||!length)return EINVAL;
	for(unsigned i=0;i<dev->resource_count;i++){
		const struct acpi_input_resource*resource=&dev->resource[i];
		if(resource->kind!=ACPI_INPUT_RESOURCE_MEMORY)continue;
		if(index--)continue;
		*base=resource->base;
		*length=resource->length;
		return 0;
	}
	return ENOENT;
}

int acpi_device_resource_io(
	acpi_device*dev,unsigned index,uint64_t*base,uint64_t*length
){
	if(!dev||!base||!length)return EINVAL;
	for(unsigned i=0;i<dev->resource_count;i++){
		const struct acpi_input_resource*resource=&dev->resource[i];
		if(resource->kind!=ACPI_INPUT_RESOURCE_IO)continue;
		if(index--)continue;
		*base=resource->base;
		*length=resource->length;
		return 0;
	}
	return ENOENT;
}

int acpi_device_resource_irq(
	acpi_device*dev,unsigned index,unsigned*irq,uint8_t*flags
){
	if(!dev||!irq)return EINVAL;
	for(unsigned i=0;i<dev->resource_count;i++){
		const struct acpi_input_resource*resource=&dev->resource[i];
		if(resource->kind!=ACPI_INPUT_RESOURCE_IRQ)continue;
		if(index--)continue;
		*irq=resource->irq;
		if(flags)*flags=resource->flags;
		return 0;
	}
	return ENOENT;
}
