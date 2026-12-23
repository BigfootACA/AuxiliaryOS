/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"table-private.h"

static int record_end(const uint8_t*bytes,size_t size,size_t start,size_t*end,unsigned*strings){
	const smbios_record*record;
	size_t at;
	unsigned count=0;
	if(size-start<sizeof(*record))return EINVAL;
	record=(const void*)(bytes+start);
	if(record->length<sizeof(*record)||record->length>size-start)return EINVAL;
	at=start+record->length;
	if(size-at<2)return EINVAL;
	if(!bytes[at]){
		if(bytes[at+1])return EINVAL;
		*end=at+2;
		*strings=0;
		return 0;
	}
	while(at<size){
		const uint8_t*zero=memchr(bytes+at,0,size-at);
		if(!zero||zero==bytes+size-1)return EINVAL;
		count++;
		at=zero-bytes+1;
		if(!bytes[at]){
			*end=at+1;
			*strings=count;
			return 0;
		}
	}
	return EINVAL;
}

static bool valid_strings(const uint8_t*record,unsigned count){
	static const uint8_t type0[]={4,5,8};
	static const uint8_t type1[]={4,5,6,7,25,26};
	static const uint8_t type2[]={4,5,6,7,8,10};
	static const uint8_t type3[]={4,6,7,8};
	static const uint8_t type4[]={4,7,16,32,33,34};
	static const uint8_t type17[]={16,17,23,24,25,26,43};
	const uint8_t*offsets=NULL;
	size_t length=0;
	switch(record[0]){
		case 0:offsets=type0,length=sizeof(type0);break;
		case 1:offsets=type1,length=sizeof(type1);break;
		case 2:offsets=type2,length=sizeof(type2);break;
		case 3:offsets=type3,length=sizeof(type3);break;
		case 4:offsets=type4,length=sizeof(type4);break;
		case 17:offsets=type17,length=sizeof(type17);break;
	}
	for(size_t i=0;i<length;i++)if(offsets[i]<record[1]&&record[offsets[i]]>count)return false;
	return true;
}

static bool handle_present(const uint8_t*bitmap,uint16_t handle){
	return (bitmap[handle/8]&(1U<<(handle%8)))!=0;
}

static bool valid_reference(const uint8_t*record,unsigned offset,const uint8_t*handles){
	uint16_t handle;
	if(offset+2>record[1])return true;
	memcpy(&handle,record+offset,2);
	return handle==0xFFFF||handle==0xFFFE||handle_present(handles,handle);
}

int smbios_validate_records(const void*data,size_t size,size_t*used,size_t*count){
	const uint8_t*bytes=data;
	uint8_t*handles;
	size_t at=0,end,n=0;
	unsigned strings;
	int r=EINVAL;
	if(!data||!used||!count||!size||size>FIRMWARE_TABLE_MAX_SIZE)return EINVAL;
	if(!(handles=zalloc(8192)))return ENOMEM;
	while(at<size){
		const smbios_record*record=(const void*)(bytes+at);
		if(record_end(bytes,size,at,&end,&strings))goto done;
		if(!valid_strings(bytes+at,strings)||handle_present(handles,record->handle))goto done;
		handles[record->handle/8]|=1U<<(record->handle%8);
		n++;
		at=end;
		if(record->type==127)break;
	}
	if(!n||at>size||bytes[at-2]||bytes[at-1])goto done;
	/* An explicit terminator bounds SMBIOS3's maximum-size field. */
	size_t final=0;
	for(size_t start=0;start<at;){
		const uint8_t*record=bytes+start;
		if(record_end(bytes,at,start,&end,&strings))goto done;
		final=start;
		if(record[0]==2&&!valid_reference(record,11,handles))goto done;
		if(record[0]==4)for(unsigned offset=26;offset<=30;offset+=2)if(!valid_reference(record,offset,handles))goto done;
		if(record[0]==16&&!valid_reference(record,11,handles))goto done;
		if(record[0]==17&&(!valid_reference(record,4,handles)||!valid_reference(record,6,handles)))goto done;
		if(record[0]==19&&!valid_reference(record,12,handles))goto done;
		if(record[0]==20&&(!valid_reference(record,12,handles)||!valid_reference(record,14,handles)))goto done;
		start=end;
	}
	if(bytes[final]!=127)goto done;
	*used=at;
	*count=n;
	r=0;
done:
	free(handles);
	return r;
}

firmware_table*firmware_table_capture_smbios(const void*entry,size_t entry_size,const void*data,size_t size){
	firmware_table*table;
	firmware_table_format format;
	size_t length,limit,used,count;
	int r;
	if(!entry||!data||entry_size<sizeof(smbios3_entry)||!size)EPRET(EINVAL);
	if(!memcmp(entry,"_SM3_",5)){
		const smbios3_entry*header=entry;
		format=FIRMWARE_TABLE_SMBIOS3;
		length=header->length;
		if(length<sizeof(*header)||length>entry_size||firmware_checksum(entry,length)||header->reserved)EPRET(EINVAL);
		limit=header->maximum_size;
	}else if(entry_size>=sizeof(smbios2_entry)&&!memcmp(entry,"_SM_",4)){
		const smbios2_entry*header=entry;
		format=FIRMWARE_TABLE_SMBIOS2;
		length=header->length;
		if(length<sizeof(*header)||length>entry_size||firmware_checksum(entry,length))EPRET(EINVAL);
		if(memcmp(header->intermediate,"_DMI_",5)||firmware_checksum(header->intermediate,15))EPRET(EINVAL);
		limit=header->table_length;
	}else EPRET(EINVAL);
	if(!limit||limit>size||limit>FIRMWARE_TABLE_MAX_SIZE-64||length>64)EPRET(EINVAL);
	if((r=smbios_validate_records(data,limit,&used,&count)))EPRET(r);
	if(format==FIRMWARE_TABLE_SMBIOS2&&(((const smbios2_entry*)entry)->structures!=count||used!=limit))EPRET(EINVAL);
	size_t payload=round_up(length,16);
	if(!(table=firmware_table_new(format,payload+used)))return NULL;
	table->payload=payload;
	table->payload_size=used;
	memcpy(table->bytes,entry,length);
	memcpy(table->bytes+payload,data,used);
	if(format==FIRMWARE_TABLE_SMBIOS3)((smbios3_entry*)table->bytes)->maximum_size=used;
	return table;
}

uint8_t smbios_chassis_type(void){
	firmware_table*table=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	uint8_t chassis=0;
	if(!table&&!(table=firmware_table_get(FIRMWARE_TABLE_SMBIOS2)))return 0;
	const uint8_t*bytes=table->bytes+table->payload;
	for(size_t at=0,end;at<table->payload_size;at=end){
		unsigned strings;
		if(record_end(bytes,table->payload_size,at,&end,&strings))break;
		if(bytes[at]!=3||bytes[at+1]<=5)continue;
		/* The high bit reports a chassis lock. */
		chassis=bytes[at+5]&0x7F;
		break;
	}
	firmware_table_unref(table);
	return chassis;
}
