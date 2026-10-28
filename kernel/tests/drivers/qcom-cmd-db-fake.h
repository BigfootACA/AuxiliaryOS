/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Test-only Command DB image builder. Resources are names of up to eight
 * bytes with an ARC-style address, as used by the RPMh consumers.
 */

#ifndef KERNEL_TESTS_DRIVERS_QCOM_CMD_DB_FAKE_H
#define KERNEL_TESTS_DRIVERS_QCOM_CMD_DB_FAKE_H

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>

#define QCOM_CMD_DB_FAKE_FIXED_SIZE (8U+8U*16U+8U)
#define QCOM_CMD_DB_FAKE_ENTRY_SIZE 24U
#define QCOM_CMD_DB_FAKE_MAX_ENTRIES 16U

typedef struct qcom_cmd_db_fake_entry{
	const char*name;
	uint32_t address;
	const void*data;
	size_t length;
}qcom_cmd_db_fake_entry;

typedef struct __attribute__((packed)) qcom_cmd_db_fake_resource{
	uint8_t slave_id[2];
	uint8_t header_offset[2];
	uint8_t data_offset[2];
	uint8_t count[2];
	uint8_t version[2];
	uint8_t reserved[6];
}qcom_cmd_db_fake_resource;

typedef struct __attribute__((packed)) qcom_cmd_db_fake_record{
	uint8_t id[8];
	uint8_t priority[8];
	uint8_t address[4];
	uint8_t length[2];
	uint8_t offset[2];
}qcom_cmd_db_fake_record;

typedef struct __attribute__((packed)) qcom_cmd_db_fake_header{
	uint8_t version[4];
	uint8_t magic[4];
	qcom_cmd_db_fake_resource resources[8];
	uint8_t checksum[4];
	uint8_t reserved[4];
	uint8_t data[];
}qcom_cmd_db_fake_header;

static inline void qcom_cmd_db_fake_put16(uint8_t value[2],uint16_t number){
	value[0]=(uint8_t)number;
	value[1]=(uint8_t)(number>>8);
}

static inline void qcom_cmd_db_fake_put32(uint8_t value[4],uint32_t number){
	value[0]=(uint8_t)number;
	value[1]=(uint8_t)(number>>8);
	value[2]=(uint8_t)(number>>16);
	value[3]=(uint8_t)(number>>24);
}

/* Build one ARC resource; storage must outlive the probe using it. */
static inline int qcom_cmd_db_fake_build(
	uint8_t*storage,size_t size,
	const qcom_cmd_db_fake_entry*entries,size_t count
){
	static const uint8_t magic[4]={0xdb,0x30,0x03,0x0c};
	qcom_cmd_db_fake_header*header=(qcom_cmd_db_fake_header*)storage;
	qcom_cmd_db_fake_resource*resource=NULL;
	qcom_cmd_db_fake_record*table=NULL;
	size_t data_offset,used=0;
	if(!storage||!entries||!count||count>QCOM_CMD_DB_FAKE_MAX_ENTRIES)
		return EINVAL;
	data_offset=QCOM_CMD_DB_FAKE_ENTRY_SIZE*count;
	if(size<QCOM_CMD_DB_FAKE_FIXED_SIZE+data_offset)return ENOSPC;
	memset(storage,0,size);
	memcpy(header->magic,magic,sizeof(magic));
	qcom_cmd_db_fake_put32(header->version,1);
	resource=&header->resources[0];
	qcom_cmd_db_fake_put16(resource->slave_id,3);
	qcom_cmd_db_fake_put16(resource->header_offset,0);
	qcom_cmd_db_fake_put16(resource->data_offset,(uint16_t)data_offset);
	qcom_cmd_db_fake_put16(resource->count,(uint16_t)count);
	qcom_cmd_db_fake_put16(resource->version,1);
	table=(qcom_cmd_db_fake_record*)header->data;
	for(size_t i=0;i<count;i++){
		qcom_cmd_db_fake_record*record=&table[i];
		size_t length=strlen(entries[i].name);
		if(!length||length>sizeof(record->id)||
		   data_offset+used+entries[i].length>
		   size-QCOM_CMD_DB_FAKE_FIXED_SIZE)return EOVERFLOW;
		memcpy(record->id,entries[i].name,length);
		qcom_cmd_db_fake_put32(record->address,entries[i].address);
		qcom_cmd_db_fake_put16(record->length,(uint16_t)entries[i].length);
		qcom_cmd_db_fake_put16(record->offset,(uint16_t)used);
		if(entries[i].length)
			memcpy(header->data+data_offset+used,entries[i].data,
			       entries[i].length);
		used+=entries[i].length;
	}
	return 0;
}

#endif
