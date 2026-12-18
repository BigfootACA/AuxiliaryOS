/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm RPMh Command DB parser, adapted from Linux cmd-db.c.
 */

#define TAG "qcom-cmd-db"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/soc/qcom/rpmh.h>

#define CMD_DB_MAX_SLAVES 8U
#define CMD_DB_ID_LENGTH  8U
#define CMD_DB_MAGIC_SIZE 4U
#define CMD_DB_FIXED_SIZE (8U+CMD_DB_MAX_SLAVES*16U+8U)

typedef struct __attribute__((packed)) cmd_db_resource_header{
	uint8_t slave_id[2];
	uint8_t header_offset[2];
	uint8_t data_offset[2];
	uint8_t count[2];
	uint8_t version[2];
	uint8_t reserved[6];
}cmd_db_resource_header;

typedef struct __attribute__((packed)) cmd_db_entry{
	uint8_t id[CMD_DB_ID_LENGTH];
	uint8_t priority[8];
	uint8_t address[4];
	uint8_t length[2];
	uint8_t offset[2];
}cmd_db_entry;

typedef struct __attribute__((packed)) cmd_db_header{
	uint8_t version[4];
	uint8_t magic[CMD_DB_MAGIC_SIZE];
	cmd_db_resource_header resources[CMD_DB_MAX_SLAVES];
	uint8_t checksum[4];
	uint8_t reserved[4];
	uint8_t data[];
}cmd_db_header;

static const uint8_t cmd_db_magic[CMD_DB_MAGIC_SIZE]={0xdb,0x30,0x03,0x0c};
static spinlock cmd_db_lock=spinlock_initiator;
static const cmd_db_header*command_db;
static size_t command_db_size;

static uint16_t cmd_db_le16(const uint8_t value[2]){
	return (uint16_t)mmio_read8((void*)(value+0))|
		((uint16_t)mmio_read8((void*)(value+1))<<8);
}

static uint32_t cmd_db_le32(const uint8_t value[4]){
	return (uint32_t)mmio_read8((void*)(value+0))|
		((uint32_t)mmio_read8((void*)(value+1))<<8)|
		((uint32_t)mmio_read8((void*)(value+2))<<16)|
		((uint32_t)mmio_read8((void*)(value+3))<<24);
}

static bool cmd_db_magic_matches(const cmd_db_header*header){
	if(!header)return false;
	for(unsigned i=0;i<CMD_DB_MAGIC_SIZE;i++)
		if(mmio_read8((void*)(header->magic+i))!=cmd_db_magic[i])return false;
	return true;
}

static bool cmd_db_range_valid_for(
	const cmd_db_header*header,size_t size,const void*pointer,size_t length
){
	uintptr_t base=(uintptr_t)header;
	uintptr_t at=(uintptr_t)pointer;
	return header&&at>=base&&length<=size&&at-base<=size-length;

}

static bool cmd_db_range_valid(const void*pointer,size_t length){
	return cmd_db_range_valid_for(command_db,command_db_size,pointer,length);
}

static int cmd_db_validate(const cmd_db_header*header,size_t size){
	const cmd_db_resource_header*resource;
	const cmd_db_entry*entries;
	uint16_t count,header_offset,data_offset,entry_offset,length;
	if(size<CMD_DB_FIXED_SIZE||!cmd_db_magic_matches(header))return EINVAL;
	for(unsigned i=0;i<CMD_DB_MAX_SLAVES;i++){
		resource=&header->resources[i];
		if(!cmd_db_le16(resource->slave_id))break;
		header_offset=cmd_db_le16(resource->header_offset);
		data_offset=cmd_db_le16(resource->data_offset);
		count=cmd_db_le16(resource->count);
		entries=(const cmd_db_entry*)(header->data+header_offset);
			if((size_t)count>SIZE_MAX/sizeof(*entries))return EOVERFLOW;
		if(!cmd_db_range_valid_for(header,size,entries,(size_t)count*sizeof(*entries)))return EOVERFLOW;
		for(unsigned j=0;j<count;j++){
			entry_offset=cmd_db_le16(entries[j].offset);
			length=cmd_db_le16(entries[j].length);
			if((size_t)data_offset>SIZE_MAX-entry_offset)return EOVERFLOW;
			if(!cmd_db_range_valid_for(header,size,header->data+data_offset+entry_offset,length))return EOVERFLOW;
		}
	}
	return 0;
}

static int cmd_db_map_legacy(
	device_mem*resource,const cmd_db_header**header,void**mapping,size_t*database_size
){
	memory_map item;
	mem_type type = MEM_RESERVED;
	memory_map_flags flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED};
	uint64_t physical,size,aligned,delta,total;
	if(unlikely(!resource||!header||!mapping||!database_size||resource->length<8U))return EINVAL;
	physical=mmio_read32((void*)(uintptr_t)resource->base);
	size=mmio_read32((void*)(uintptr_t)(resource->base+4U));
	if(!physical||size<CMD_DB_FIXED_SIZE||size>16U*1024U*1024U||physical>UINTN_MAX)return EINVAL;
	aligned=physical&~(uint64_t)(PAGE_SIZE-1U);
	delta=physical-aligned;
	if(size>SIZE_MAX-delta)return EOVERFLOW;
	total=delta+size;
	if(total>SIZE_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
	total=round_up((size_t)total,PAGE_SIZE);
	if(aligned>UINTN_MAX||total>SIZE_MAX)return ERANGE;
	/* Match an existing MMIO mapping to avoid cache attribute conflict. */
	if (mm_lookup_phy_map_item(&item, aligned) && item.type == MEM_MMIO &&
	    aligned >= item.base && aligned - item.base <= item.size &&
	    total <= item.size - (aligned - item.base)) {
		type = MEM_MMIO;
		flags.num = MEM_FLAG_RW;
	}
	*mapping = vmap_phys((uintn_t)aligned, (size_t)total, type, flags);
	if(!*mapping)return errno?:ENOMEM;
	*header=(const cmd_db_header*)((uint8_t*)*mapping+(size_t)delta);
	*database_size=(size_t)size;
	return 0;
}

static int cmd_db_lookup(
	const char*name,
	const cmd_db_entry**entry,
	const cmd_db_resource_header**resource
){
	uint8_t id[CMD_DB_ID_LENGTH]={0};
	const cmd_db_resource_header*header;
	const cmd_db_entry*entries;
	size_t length;
	uint16_t count,offset;
	if(unlikely(!name||!*name))return EINVAL;
	length=strnlen(name,sizeof(id)+1U);
	if(length>sizeof(id))return ENAMETOOLONG;
	memcpy(id,name,length);
	if(!command_db)return EPROBE_DEFER;
	if(!cmd_db_magic_matches(command_db))
		return EINVAL;
	for(unsigned i=0;i<CMD_DB_MAX_SLAVES;i++){
		header=&command_db->resources[i];
		if(!cmd_db_le16(header->slave_id))break;
		offset=cmd_db_le16(header->header_offset);
		count=cmd_db_le16(header->count);
		entries=(const cmd_db_entry*)(command_db->data+offset);
		if(!cmd_db_range_valid(entries,(size_t)count*sizeof(*entries)))
			return EOVERFLOW;
		for(unsigned j=0;j<count;j++)if(memcmp(entries[j].id,id,sizeof(id))==0){
			if(entry)*entry=&entries[j];
			if(resource)*resource=header;
			return 0;
		}
	}
	return ENODEV;
}

int qcom_cmd_db_ready(void){
	int r;
	spinlock_lock(&cmd_db_lock);
	r=!command_db?EPROBE_DEFER:(!cmd_db_magic_matches(command_db)?EINVAL:0);
	spinlock_unlock(&cmd_db_lock);
	return r;
}

int qcom_cmd_db_read_addr(const char*resource,uint32_t*address){
	const cmd_db_entry*entry;
	int r;
	if(unlikely(!address))RET(EINVAL);
	*address=0;
	spinlock_lock(&cmd_db_lock);
	r=cmd_db_lookup(resource,&entry,NULL);
	if(!r)*address=cmd_db_le32(entry->address);
	spinlock_unlock(&cmd_db_lock);
	return r;
}

int qcom_cmd_db_read_aux_data(
	const char*resource,
	const void**data,
	size_t*length
){
	const cmd_db_resource_header*header;
	const cmd_db_entry*entry;
	const void*pointer;
	uint16_t size;
	int r;
	if(unlikely(!data))RET(EINVAL);
	*data=NULL;
	if(length)*length=0;
	spinlock_lock(&cmd_db_lock);
	r=cmd_db_lookup(resource,&entry,&header);
	if(!r){
		size=cmd_db_le16(entry->length);
		pointer=command_db->data+cmd_db_le16(header->data_offset)+
			cmd_db_le16(entry->offset);
		if(!cmd_db_range_valid(pointer,size))r=EOVERFLOW;
		else{
			*data=pointer;
			if(length)*length=size;
		}
	}
	spinlock_unlock(&cmd_db_lock);
	return r;
}

int qcom_cmd_db_read_slave_id(
	const char*resource,
	qcom_cmd_db_hw_type*type
){
	uint32_t address;
	int r;
	if(unlikely(!type))RET(EINVAL);
	*type=QCOM_CMD_DB_HW_INVALID;
	if((r=qcom_cmd_db_read_addr(resource,&address))!=0)return r;
	*type=(qcom_cmd_db_hw_type)((address>>16)&7U);
	return *type>=QCOM_CMD_DB_HW_ARC&&*type<=QCOM_CMD_DB_HW_BCM?0:ENODEV;
}

bool qcom_cmd_db_match_resource_addr(uint32_t first,uint32_t second){
	if(first==second)return true;
	return ((first >> 16) & 7U) == QCOM_CMD_DB_HW_VRM &&
		((first >> 4) & 0xffffU) == ((second >> 4) & 0xffffU);
}

/* Test-only state ownership; production probes must not call these. */
const void*qcom_cmd_db_test_snapshot(size_t*size){
	const void*database;
	spinlock_lock(&cmd_db_lock);
	database=command_db;
	if(size)*size=command_db_size;
	spinlock_unlock(&cmd_db_lock);
	return database;
}

bool qcom_cmd_db_test_restore(
	const void*owned,const void*database,size_t size
){
	bool restored=false;
	spinlock_lock(&cmd_db_lock);
	if (!owned || command_db == owned) {
		command_db=database;
		command_db_size=size;
		restored=true;
	}
	spinlock_unlock(&cmd_db_lock);
	return restored;
}

static int cmd_db_probe(device*dev){
	const cmd_db_header*header;
	void*mapping=NULL;
	size_t database_size;
	int r;
	if (unlikely(!dev || !dev->res))
		RET(ENOENT);
	if(dev->res->length<CMD_DB_FIXED_SIZE){
		if((r=cmd_db_map_legacy(dev->res,&header,&mapping,&database_size))!=0)return r;
	}else{
		if(dev->res->length>SIZE_MAX)return EOVERFLOW;
		header=(const cmd_db_header*)(uintptr_t)dev->res->base;
		database_size=(size_t)dev->res->length;
	}
	if((r=cmd_db_validate(header,database_size))!=0){
		if(mapping)vfree(mapping);
		return r;
	}
	spinlock_lock(&cmd_db_lock);
	if(command_db&&command_db!=header){
		spinlock_unlock(&cmd_db_lock);
		if(mapping)vfree(mapping);
		RET(EEXIST);
	}
	command_db=header;
	command_db_size=database_size;
	spinlock_unlock(&cmd_db_lock);
	dev_info(dev,"Qualcomm Command DB v%u ready",cmd_db_le32(header->version));
	return 0;
}

static const of_match cmd_db_of_match[]={
	{"qcom,cmd-db",NULL},
	{NULL,NULL},
};

static driver cmd_db_driver={
	.id="qcom-cmd-db",
	.name="Qualcomm Command DB",
	.type=DRIVER_GENERIC,
	.data_size=0,
	.probe=cmd_db_probe,
	.of=(of_match*)cmd_db_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(cmd_db_driver);
