/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"table-private.h"
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/sections.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/mm/memory.h>

typedef struct smbios_builder{
	uint8_t*data;
	size_t size;
	size_t capacity;
}smbios_builder;

static void put16(uint8_t*record,unsigned offset,uint16_t value){
	memcpy(record+offset,&value,sizeof(value));
}

static void put32(uint8_t*record,unsigned offset,uint32_t value){
	memcpy(record+offset,&value,sizeof(value));
}

static void put64(uint8_t*record,unsigned offset,uint64_t value){
	memcpy(record+offset,&value,sizeof(value));
}

static int append(smbios_builder*builder,uint8_t*record,uint8_t type,uint8_t length,uint16_t handle,const char*const*strings,size_t count){
	size_t total=length+1+(count==0);
	for(size_t i=0;i<count;i++)total+=strlen(strings[i])+1;
	if(total>builder->capacity-builder->size)return ENOSPC;
	record[0]=type,record[1]=length;
	put16(record,2,handle);
	memcpy(builder->data+builder->size,record,length);
	builder->size+=length;
	for(size_t i=0;i<count;i++){
		size_t size=strlen(strings[i])+1;
		memcpy(builder->data+builder->size,strings[i],size);
		builder->size+=size;
	}
	builder->data[builder->size++]=0;
	if(!count)builder->data[builder->size++]=0;
	return 0;
}

static const char*system_model(const void*tree){
	int length;
	const char*model;
	if(!tree||(model=fdt_getprop(tree,0,"model",&length))==NULL)return "Unknown";
	if(length<=1||length>256||model[length-1])return "Unknown";
	return model;
}

firmware_table*firmware_table_generate_smbios(void){
	return firmware_table_generate_smbios_fdt(fdt_address);
}

firmware_table*firmware_table_generate_smbios_fdt(const void*tree){
	uint8_t record[64]={0},*data=zalloc(16384);
	firmware_table*table=NULL;
	smbios3_entry entry={0};
	smbios_builder builder={.data=data,.capacity=16384};
	size_t used,count;
	uint64_t memory=0,base,size;
	unsigned cpus=0,enabled=0;
	if(!data)return NULL;
	const char*firmware[]={"AuxiliaryOS","EFI execution environment","Unknown"};
	record[4]=1,record[5]=2,record[8]=3;
	put64(record,10,1ULL<<3); /* Unspecified platform BIOS capabilities. */
	record[19]=1U<<3; /* UEFI supported. */
	record[22]=record[23]=0xFF; /* Unknown embedded-controller revision. */
	if(append(&builder,record,0,26,0,firmware,ARRAY_SIZE(firmware)))goto done;
	memset(record,0,sizeof(record));
	const char*identity[]={"Unknown",system_model(tree)};
	record[4]=1,record[5]=2;
	memset(record+8,0xFF,16); /* No platform UUID was supplied. */
	record[24]=2;
	if(append(&builder,record,1,27,1,identity,ARRAY_SIZE(identity)))goto done;
	memset(record,0,sizeof(record));
	record[4]=1,record[5]=2,record[9]=1,record[13]=2;
	put16(record,11,3);
	if(append(&builder,record,2,15,2,identity,ARRAY_SIZE(identity)))goto done;
	memset(record,0,sizeof(record));
	record[4]=1,record[5]=2;
	record[9]=record[10]=record[11]=record[12]=2;
	if(append(&builder,record,3,22,3,identity,1))goto done;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++)if(cpus_virt_map[i]){
		cpus++;
		if(cpus_virt_map[i]->status==CPU_RUNNING)enabled++;
	}
	memset(record,0,sizeof(record));
	const char*processor[]={"Platform processor","Unknown","ARM64"};
	record[4]=1,record[5]=3,record[6]=0xFE,record[7]=2,record[16]=3;
	record[24]=0x41,record[25]=2;
	put16(record,26,0xFFFF),put16(record,28,0xFFFF),put16(record,30,0xFFFF);
	/* Firmware lacks socket/core topology: logical CPU counts alone are known. */
	record[37]=cpus<255?cpus:255;
	put16(record,38,(1U<<1)|(1U<<2));
	put16(record,40,0x101);
	put16(record,46,MIN(cpus,UINT16_MAX));
	put16(record,48,MIN(enabled,UINT16_MAX));
	if(append(&builder,record,4,50,4,processor,ARRAY_SIZE(processor)))goto done;
	if(tree)for(int i=0;fdt_get_memory((fdt)tree,i,&base,&size);i++){
		if(size>UINT64_MAX-memory)goto done;
		memory+=size;
	}
	if(!memory)memory=mm_get_phy_type_size(MEM_AVAILABLE)+mm_get_phy_type_size(MEM_HEAP)+mm_get_phy_type_size(MEM_KERNEL);
	memset(record,0,sizeof(record));
	record[4]=3,record[5]=3,record[6]=2;
	put32(record,7,0x80000000U);
	put16(record,11,0xFFFE),put16(record,13,1);
	put64(record,15,memory);
	if(append(&builder,record,16,23,16,NULL,0))goto done;
	memset(record,0,sizeof(record));
	const char*location[]={"System memory","Unknown"};
	put16(record,4,16),put16(record,6,0xFFFE),put16(record,8,0xFFFF),put16(record,10,0xFFFF);
	uint64_t mib=memory>>20;
	put16(record,12,mib>=0x7FFF?0x7FFF:mib);
	if(mib>=0x7FFF)put32(record,28,MIN(mib,0x7FFFFFFFULL));
	record[14]=2,record[16]=1,record[17]=2,record[18]=2;
	if(append(&builder,record,17,40,17,location,ARRAY_SIZE(location)))goto done;
	if(tree)for(int i=0;i<256&&fdt_get_memory((fdt)tree,i,&base,&size);i++){
		/* Bootloaders leave empty ranges in /memory; they describe nothing. */
		if(!size)continue;
		if(base>UINT64_MAX-size)goto done;
		memset(record,0,sizeof(record));
		put32(record,4,UINT32_MAX),put32(record,8,UINT32_MAX),put16(record,12,16);
		record[14]=1;
		put64(record,15,base),put64(record,23,base+size-1);
		if(append(&builder,record,19,31,0x100+i,NULL,0))goto done;
	}
	memset(record,0,sizeof(record));
	if(append(&builder,record,32,11,32,NULL,0))goto done;
	if(append(&builder,record,127,4,127,NULL,0))goto done;
	if(smbios_validate_records(data,builder.size,&used,&count))goto done;
	memcpy(entry.anchor,"_SM3_",5);
	entry.length=sizeof(entry);
	entry.major=3,entry.minor=6,entry.revision=1;
	entry.maximum_size=used;
	entry.checksum=0-firmware_checksum(&entry,sizeof(entry));
	table=firmware_table_capture_smbios(&entry,sizeof(entry),data,used);
done:
	free(data);
	if(!table)errno=EINVAL;
	return table;
}
