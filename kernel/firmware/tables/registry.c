/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"table-private.h"
#include<libfdt.h>
#include<kernel/mm/memory.h>

static spinlock table_lock=spinlock_initiator;
static firmware_table*sources[FIRMWARE_TABLE_FORMAT_COUNT];
static uint64_t table_generation;

firmware_table*firmware_table_new(firmware_table_format format,size_t size){
	firmware_table*table;
	size_t limit=format==FIRMWARE_TABLE_FDT?FIRMWARE_TABLE_FDT_MAX_SIZE:FIRMWARE_TABLE_MAX_SIZE;
	if((unsigned)format>=ARRAY_SIZE(sources)||!size||size>limit)EPRET(EINVAL);
	if(!(table=kvzalloc(sizeof(*table)+size)))return NULL;
	table->refs=1;
	table->format=format;
	table->size=size;
	return table;
}

firmware_table*firmware_table_ref(firmware_table*table){
	if(table)__atomic_add_fetch(&table->refs,1,__ATOMIC_RELAXED);
	return table;
}

void firmware_table_unref(firmware_table*table){
	if(table&&!__atomic_sub_fetch(&table->refs,1,__ATOMIC_ACQ_REL))kvfree(table);
}

firmware_table*firmware_table_get(firmware_table_format format){
	firmware_table*result;
	if((unsigned)format>=ARRAY_SIZE(sources))EPRET(EINVAL);
	spinlock_lock(&table_lock);
	result=firmware_table_ref(sources[format]);
	spinlock_unlock(&table_lock);
	return result;
}

int firmware_table_publish(firmware_table*table){
	if(!table||(unsigned)table->format>=ARRAY_SIZE(sources))return EINVAL;
	spinlock_lock(&table_lock);
	if(sources[table->format]){
		spinlock_unlock(&table_lock);
		return EEXIST;
	}
	sources[table->format]=firmware_table_ref(table);
	table_generation++;
	spinlock_unlock(&table_lock);
	return 0;
}

int firmware_table_replace(firmware_table*table){
	firmware_table*old;
	if(!table||(unsigned)table->format>=ARRAY_SIZE(sources))return EINVAL;
	spinlock_lock(&table_lock);
	old=sources[table->format];
	sources[table->format]=firmware_table_ref(table);
	table_generation++;
	spinlock_unlock(&table_lock);
	firmware_table_unref(old);
	return 0;
}

int firmware_table_remove(firmware_table_format format){
	firmware_table*old;
	if((unsigned)format>=ARRAY_SIZE(sources))return EINVAL;
	spinlock_lock(&table_lock);
	old=sources[format],sources[format]=NULL;
	table_generation++;
	spinlock_unlock(&table_lock);
	firmware_table_unref(old);
	return 0;
}

uint64_t firmware_table_generation(void){
	uint64_t generation;
	spinlock_lock(&table_lock);
	generation=table_generation;
	spinlock_unlock(&table_lock);
	return generation;
}

firmware_table_format firmware_table_kind(const firmware_table*table){
	return table?table->format:(firmware_table_format)-1;
}

size_t firmware_table_size(const firmware_table*table){
	return table?table->size:0;
}

const void*firmware_table_data(const firmware_table*table){
	return table?table->bytes:NULL;
}

uint8_t firmware_checksum(const void*buffer,size_t size){
	const uint8_t*bytes=buffer;
	uint8_t sum=0;
	for(size_t i=0;i<size;i++)sum+=bytes[i];
	return sum;
}

firmware_table*firmware_table_capture_fdt(const void*data,size_t size){
	firmware_table*table;
	if(!data||size<sizeof(struct fdt_header)||size>FIRMWARE_TABLE_FDT_MAX_SIZE)EPRET(EINVAL);
	if(fdt_check_full(data,size))EPRET(EINVAL);
	size=fdt_totalsize(data);
	if(!(table=firmware_table_new(FIRMWARE_TABLE_FDT,size)))return NULL;
	memcpy(table->bytes,data,size);
	return table;
}

int firmware_table_materialize(const firmware_table*table,void*buffer,size_t size,uint64_t physical){
	if(!table||!buffer)return EINVAL;
	if(size<table->size)return ENOSPC;
	if(physical>UINT64_MAX-table->size)return EOVERFLOW;
	if(table->format==FIRMWARE_TABLE_SMBIOS2&&physical+table->payload+table->payload_size>0x100000000ULL)return EOVERFLOW;
	memcpy(buffer,table->bytes,table->size);
	if(table->format==FIRMWARE_TABLE_SMBIOS3){
		smbios3_entry*entry=buffer;
		entry->address=physical+table->payload;
		entry->checksum=0;
		entry->checksum=0-firmware_checksum(entry,entry->length);
	}else if(table->format==FIRMWARE_TABLE_SMBIOS2){
		smbios2_entry*entry=buffer;
		entry->address=physical+table->payload;
		entry->intermediate_checksum=0;
		entry->intermediate_checksum=0-firmware_checksum(entry->intermediate,15);
		entry->checksum=0;
		entry->checksum=0-firmware_checksum(entry,entry->length);
	}
	return 0;
}
