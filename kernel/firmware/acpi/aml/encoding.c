/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"aml-private.h"

static bool name_first(char value){
	return value=='_'||(value>='A'&&value<='Z');
}

static bool name_character(char value){
	return name_first(value)||(value>='0'&&value<='9');
}

int aml_name_size(const char*name,size_t*size){
	if(!name||!size)return EINVAL;
	size_t length=strnlen(name,AML_NAME_LIMIT);
	if(!length||length==AML_NAME_LIMIT)return EINVAL;
	const char*at=name;
	size_t prefix=0;
	if(*at=='\\')at++,prefix++;
	else while(*at=='^')at++,prefix++;
	unsigned count=0;
	while(*at){
		if(!name_first(*at))return EINVAL;
		for(unsigned i=0;i<4;i++)if(!at[i]||!name_character(at[i]))return EINVAL;
		at+=4;
		count++;
		if(*at&&*at++!='.')return EINVAL;
		if(at[-1]=='.'&&!*at)return EINVAL;
	}
	if(count>UINT8_MAX)return E2BIG;
	if(!count&&name[0]!='\\')return EINVAL;
	*size=prefix+count*4+(count==0?1:count==1?0:count==2?1:2);
	return 0;
}

size_t aml_write_name(uint8_t*output,const char*name){
	uint8_t*start=output;
	const char*at=name;
	if(*at=='\\')*output++=AML_OP_ROOT,at++;
	else while(*at=='^')*output++=AML_OP_PARENT,at++;
	const char*segments=at;
	unsigned count=0;
	for(const char*p=at;*p;p++)if(p==at||p[-1]=='.')count++;
	if(!count)*output++=AML_OP_ZERO;
	else if(count==2)*output++=AML_OP_DUAL_NAME;
	else if(count>2)*output++=AML_OP_MULTI_NAME,*output++=count;
	for(unsigned i=0;i<count;i++){
		memcpy(output,segments,4);
		output+=4;
		segments+=4;
		if(*segments=='.')segments++;
	}
	return output-start;
}

size_t aml_integer_size(uint64_t value){
	if(!value||value==1||value==UINT64_MAX)return 1;
	if(value<=UINT8_MAX)return 2;
	if(value<=UINT16_MAX)return 3;
	if(value<=UINT32_MAX)return 5;
	return 9;
}

size_t aml_write_integer(uint8_t*output,uint64_t value){
	size_t size=aml_integer_size(value);
	if(size==1){
		*output=!value?AML_OP_ZERO:value==1?AML_OP_ONE:AML_OP_ONES;
		return size;
	}
	*output++=size==2?AML_OP_BYTE:size==3?AML_OP_WORD:size==5?AML_OP_DWORD:AML_OP_QWORD;
	for(size_t i=0;i<size-1;i++)*output++=(uint8_t)(value>>(i*8));
	return size;
}

int aml_package_length(size_t body,size_t*size){
	if(!size)return EINVAL;
	for(unsigned bytes=1;bytes<=4;bytes++){
		size_t limit=bytes==1?64:((size_t)1<<(4+(bytes-1)*8));
		if(body<=limit-bytes-1){
			*size=bytes;
			return 0;
		}
	}
	return E2BIG;
}

size_t aml_write_package_length(uint8_t*output,size_t body){
	size_t bytes=0;
	(void)aml_package_length(body,&bytes);
	size_t length=body+bytes;
	if(bytes==1)*output=length;
	else{
		*output++=((bytes-1)<<6)|(length&0xf);
		length>>=4;
		for(size_t i=1;i<bytes;i++){
			*output++=length&0xff;
			length>>=8;
		}
	}
	return bytes;
}
