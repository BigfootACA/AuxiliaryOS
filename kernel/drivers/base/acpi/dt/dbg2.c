/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* DBG2 revision 1 from the ports the serial and USB drivers recorded. */

#include"acpi-dt.h"
#include<stdlib.h>

#define DBG2_INFO_SIZE 22U
#define DBG2_GAS_SIZE 12U
#define DBG2_BASE_OFFSET(count) DBG2_INFO_SIZE
#define DBG2_SIZE_OFFSET(count) (DBG2_INFO_SIZE+(count)*DBG2_GAS_SIZE)
#define DBG2_NAME_OFFSET(count) (DBG2_SIZE_OFFSET(count)+(count)*4U)
#define DBG2_ENTRY_SIZE(count,name) (DBG2_NAME_OFFSET(count)+(name))
#define DBG2_TABLE_PAYLOAD 8U

static void put16(uint8_t*at,uint16_t value){
	at[0]=(uint8_t)value;
	at[1]=(uint8_t)(value>>8);
}

static void put32(uint8_t*at,uint32_t value){
	for(int i=0;i<4;i++)at[i]=(uint8_t)(value>>(i*8));
}

/* Namespace strings drop each segment's '_' padding, as ASL spells them. */
static size_t copy_name(char*out,const char*name){
	size_t used=0;
	while(*name=='\\'||*name=='^'){
		if(out)out[used]=*name;
		used++;
		name++;
	}
	while(*name){
		size_t length;
		for(length=0;name[length]&&name[length]!='.';length++);
		size_t trimmed=length;
		while(trimmed>1&&name[trimmed-1]=='_')trimmed--;
		if(out)memcpy(out+used,name,trimmed);
		used+=trimmed;
		name+=length;
		if(*name=='.'){
			if(out)out[used]='.';
			used++;
			name++;
		}
	}
	if(out)out[used]=0;
	return used+1;
}

static size_t emit_entry(uint8_t*at,const acpi_dt_dbg2_port*port){
	size_t name_size=copy_name(NULL,port->name);
	size_t oem=DBG2_ENTRY_SIZE(port->windows,name_size);
	at[0]=1;
	put16(at+1,(uint16_t)(oem+port->oem_size));
	at[3]=(uint8_t)port->windows;
	put16(at+4,(uint16_t)name_size);
	put16(at+6,(uint16_t)DBG2_NAME_OFFSET(port->windows));
	put16(at+8,port->oem_size);
	put16(at+10,port->oem_size?(uint16_t)oem:0);
	put16(at+12,port->type);
	put16(at+14,port->subtype);
	put16(at+18,(uint16_t)DBG2_BASE_OFFSET(port->windows));
	put16(at+20,(uint16_t)DBG2_SIZE_OFFSET(port->windows));
	for(size_t i=0;i<port->windows;i++){
		uint8_t*gas=at+DBG2_BASE_OFFSET(port->windows)+i*DBG2_GAS_SIZE;
		gas[0]=0;
		gas[1]=32;
		gas[2]=0;
		gas[3]=3;
		for(int b=0;b<8;b++)gas[4+b]=(uint8_t)(port->base[i]>>(b*8));
		put32(at+DBG2_SIZE_OFFSET(port->windows)+i*4,port->size[i]);
	}
	copy_name((char*)at+DBG2_NAME_OFFSET(port->windows),port->name);
	if(port->oem_size)memcpy(at+oem,port->oem_data,port->oem_size);
	return oem+port->oem_size;
}

int acpi_dt_build_dbg2(acpi_dt_context*context,acpi_dt_table*table){
	const acpi_dt_dbg2_ports*ports=&context->dbg2;
	if(!ports->count)return ENODEV;
	size_t length=DBG2_TABLE_PAYLOAD;
	for(size_t i=0;i<ports->count;i++){
		const acpi_dt_dbg2_port*port=ports->entries+i;
		if(!port->windows||port->windows>DBG2_MAX_WINDOWS||!port->name||(port->oem_size&&!port->oem_data))return EINVAL;
		size_t entry=DBG2_ENTRY_SIZE(port->windows,copy_name(NULL,port->name))+port->oem_size;
		if(entry>UINT16_MAX)return E2BIG;
		length+=entry;
	}
	uint8_t*bytes=calloc(1,length);
	if(!bytes)return ENOMEM;
	put32(bytes,36+DBG2_TABLE_PAYLOAD);
	put32(bytes+4,(uint32_t)ports->count);
	uint8_t*at=bytes+DBG2_TABLE_PAYLOAD;
	for(size_t i=0;i<ports->count;i++)at+=emit_entry(at,ports->entries+i);
	memcpy(table->signature,"DBG2",4);
	table->revision=1;
	table->data=bytes;
	table->size=length;
	return 0;
}
