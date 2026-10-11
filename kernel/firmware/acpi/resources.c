/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/firmware/acpi-resource.h>

#define ACPI_RESOURCE_CAPACITY_LIMIT 65536U

typedef enum acpi_resource_descriptor{
	ACPI_DESCRIPTOR_END=0x79,
	ACPI_DESCRIPTOR_MEMORY32_FIXED=0x86,
	ACPI_DESCRIPTOR_WORD_ADDRESS=0x88,
	ACPI_DESCRIPTOR_EXTENDED_IRQ=0x89,
	ACPI_DESCRIPTOR_QWORD_ADDRESS=0x8a,
}acpi_resource_descriptor;

typedef enum acpi_resource_flags{
	ACPI_DESCRIPTOR_CONSUMER=1U,
	ACPI_DESCRIPTOR_MIN_FIXED=1U<<2,
	ACPI_DESCRIPTOR_MAX_FIXED=1U<<3,
	ACPI_DESCRIPTOR_IRQ_EDGE=1U<<1,
	ACPI_DESCRIPTOR_IRQ_LOW=1U<<2,
	ACPI_DESCRIPTOR_IRQ_SHARED=1U<<3,
}acpi_resource_flags;

struct acpi_resources{
	size_t size;
	size_t capacity;
	bool sealed;
	uint8_t bytes[];
};

static void write_le(uint8_t*buffer,uint64_t value,unsigned size){
	for(unsigned i=0;i<size;i++)buffer[i]=(uint8_t)(value>>(i*8));
}

static int append(acpi_resources*resources,const void*data,size_t size){
	if(!resources||!data||!size)return EINVAL;
	if(resources->sealed)return EBUSY;
	if(size>resources->capacity-resources->size)return ENOSPC;
	memcpy(resources->bytes+resources->size,data,size);
	resources->size+=size;
	return 0;
}

acpi_resources*acpi_resources_create(size_t capacity){
	if(capacity<2||capacity>ACPI_RESOURCE_CAPACITY_LIMIT)EPRET(EINVAL);
	acpi_resources*resources=zalloc(sizeof(*resources)+capacity);
	if(resources)resources->capacity=capacity;
	return resources;
}

void acpi_resources_destroy(acpi_resources*resources){
	free(resources);
}

int acpi_resources_memory32(acpi_resources*resources,uint32_t base,uint32_t size,bool writable){
	if(!size||base>UINT32_MAX-(size-1))return EINVAL;
	uint8_t descriptor[12]={ACPI_DESCRIPTOR_MEMORY32_FIXED,9,0,0};
	descriptor[3]=writable?1:0;
	write_le(descriptor+4,base,4);
	write_le(descriptor+8,size,4);
	return append(resources,descriptor,sizeof(descriptor));
}

int acpi_resources_address(
	acpi_resources*resources,acpi_resource_address_type type,bool producer,
	uint64_t minimum,uint64_t maximum,uint64_t translation,uint64_t length,uint8_t type_flags
){
	if((unsigned)type>ACPI_RESOURCE_BUS||minimum>maximum||!length||length-1!=maximum-minimum)return EINVAL;
	if(translation>UINT64_MAX-maximum)return EOVERFLOW;
	if(type==ACPI_RESOURCE_BUS&&(maximum>UINT8_MAX||translation||type_flags))return EINVAL;
	if(type==ACPI_RESOURCE_MEMORY&&(type_flags&0xc0))return EINVAL;
	if(type==ACPI_RESOURCE_IO&&((type_flags&~0x33)||!(type_flags&3)))return EINVAL;
	/* ASL defines WordBusNumber; use its standard descriptor for PCI buses. */
	if(type==ACPI_RESOURCE_BUS){
		uint8_t descriptor[16]={ACPI_DESCRIPTOR_WORD_ADDRESS,13,0,ACPI_RESOURCE_BUS};
		descriptor[4]=ACPI_DESCRIPTOR_MIN_FIXED|ACPI_DESCRIPTOR_MAX_FIXED|(producer?0:ACPI_DESCRIPTOR_CONSUMER);
		write_le(descriptor+8,minimum,2);
		write_le(descriptor+10,maximum,2);
		write_le(descriptor+12,translation,2);
		write_le(descriptor+14,length,2);
		return append(resources,descriptor,sizeof(descriptor));
	}
	uint8_t descriptor[46]={ACPI_DESCRIPTOR_QWORD_ADDRESS,43,0,0};
	descriptor[3]=type;
	descriptor[4]=ACPI_DESCRIPTOR_MIN_FIXED|ACPI_DESCRIPTOR_MAX_FIXED|(producer?0:ACPI_DESCRIPTOR_CONSUMER);
	descriptor[5]=type_flags;
	write_le(descriptor+14,minimum,8);
	write_le(descriptor+22,maximum,8);
	write_le(descriptor+30,translation,8);
	write_le(descriptor+38,length,8);
	return append(resources,descriptor,sizeof(descriptor));
}

int acpi_resources_interrupt(
	acpi_resources*resources,uint32_t gsi,acpi_resource_interrupt_mode mode,
	acpi_resource_interrupt_polarity polarity,bool shared
){
	if((unsigned)mode>ACPI_RESOURCE_IRQ_EDGE||(unsigned)polarity>ACPI_RESOURCE_IRQ_LOW)return EINVAL;
	uint8_t descriptor[9]={ACPI_DESCRIPTOR_EXTENDED_IRQ,6,0,ACPI_DESCRIPTOR_CONSUMER,1};
	if(mode==ACPI_RESOURCE_IRQ_EDGE)descriptor[3]|=ACPI_DESCRIPTOR_IRQ_EDGE;
	if(polarity==ACPI_RESOURCE_IRQ_LOW)descriptor[3]|=ACPI_DESCRIPTOR_IRQ_LOW;
	if(shared)descriptor[3]|=ACPI_DESCRIPTOR_IRQ_SHARED;
	write_le(descriptor+5,gsi,4);
	return append(resources,descriptor,sizeof(descriptor));
}

int acpi_resources_finish(acpi_resources*resources){
	if(!resources)return EINVAL;
	if(resources->sealed)return EALREADY;
	const uint8_t end[]={ACPI_DESCRIPTOR_END,0};
	int error=append(resources,end,sizeof(end));
	if(!error)resources->sealed=true;
	return error;
}

const void*acpi_resources_data(const acpi_resources*resources,size_t*size){
	if(!resources||!size||!resources->sealed)EPRET(EINVAL);
	*size=resources->size;
	return resources->bytes;
}
