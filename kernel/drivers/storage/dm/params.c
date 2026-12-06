/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<ctype.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/storage/device-mapper.h>

static int number(const char*text,size_t length,uint64_t*value){
	char buffer[32],*end;
	int base=10,start=0;
	unsigned long long parsed;
	if(!length||length>=sizeof(buffer)||text[0]=='-')return EINVAL;
	if(length>2&&text[0]=='0'&&(text[1]=='x'||text[1]=='X'))base=16,start=2;
	if(start==(int)length)return EINVAL;
	for(size_t index=(size_t)start;index<length;index++)
		if((base==10&&!isdigit((unsigned char)text[index]))||
			(base==16&&!isxdigit((unsigned char)text[index])))return EINVAL;
	memcpy(buffer,text,length);
	buffer[length]=0;
	errno=0;
	parsed=strtoull(buffer,&end,base);
	if(errno==ERANGE)return ERANGE;
	if(end==buffer||*end)return EINVAL;
	*value=(uint64_t)parsed;
	return 0;
}

static int boolean(const char*text,size_t length,bool*value){
	if(length!=1||(text[0]!='0'&&text[0]!='1'))return EINVAL;
	*value=text[0]=='1';
	return 0;
}

static int field(const char*name,size_t length,const char**value,size_t*value_length){
	const char*equals=memchr(name,'=',length);
	if(!equals||equals==name||equals+1==name+length)return EINVAL;
	*value=equals+1;
	*value_length=(size_t)(name+length-equals-1);
	return 0;
}

int dm_default_key_parse_params(const char*text,size_t size,dm_default_key_params*params){
	static const char*const names[]={"cipher","iv_offset","sector_size","dun_start","wrappedkey","skip"};
	dm_default_key_params parsed={0};
	const char*cursor=text;
	size_t remaining=size;
	uint64_t value;
	int r;
	if(!text||!params||size<2||text[size-1])return EINVAL;
	remaining=size-1;
	for(unsigned index=0;index<sizeof(names)/sizeof(names[0]);index++){
		const char*end=memchr(cursor,',',remaining);
		size_t length=end?(size_t)(end-cursor):remaining;
		const char*field_value;
		size_t field_length;
		if(!length)return EINVAL;
		if((r=field(cursor,length,&field_value,&field_length))!=0)return r;
		{
			const char*equals=memchr(cursor,'=',length);
			if(!equals||(size_t)(equals-cursor)!=strlen(names[index]))return EINVAL;
			if(memcmp(cursor,names[index],(size_t)(equals-cursor)))return EINVAL;
		}
		if(index==0){
			if(field_length!=sizeof("aes-256-xts")-1||
				memcmp(field_value,"aes-256-xts",sizeof("aes-256-xts")-1))return ENOTSUP;
		}else if(index==1){
			if((r=number(field_value,field_length,&parsed.iv_offset))!=0)return r;
		}else if(index==2){
			if((r=number(field_value,field_length,&value))!=0)return r;
			if(value!=512&&value!=1024&&value!=2048&&value!=4096)return EINVAL;
			parsed.sector_size=(uint32_t)value;
		}else if(index==3){
			if((r=number(field_value,field_length,&parsed.dun_start))!=0)return r;
		}else if(index==4){
			if((r=boolean(field_value,field_length,&parsed.wrapped_key))!=0)return r;
		}else if((r=boolean(field_value,field_length,&parsed.skip))!=0)return r;
		if(!end){
			if(index+1!=sizeof(names)/sizeof(names[0]))return EINVAL;
			break;
		}
		if(index+1==sizeof(names)/sizeof(names[0]))return EINVAL;
		cursor=end+1;
		remaining-=length+1;
	}
	*params=parsed;
	return 0;
}
