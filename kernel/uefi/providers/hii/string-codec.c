/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"string-private.h"

typedef enum scsu_command{
	SCSU_QUOTE_FIRST=0x01,
	SCSU_QUOTE_LAST=0x08,
	SCSU_DEFINE_EXTENDED=0x0b,
	SCSU_QUOTE_UNICODE=0x0e,
	SCSU_SWITCH_UNICODE=0x0f,
	SCSU_SELECT_FIRST=0x10,
	SCSU_SELECT_LAST=0x17,
	SCSU_DEFINE_FIRST=0x18,
	SCSU_DEFINE_LAST=0x1f,
	SCSU_UNICODE_SELECT_FIRST=0xe0,
	SCSU_UNICODE_SELECT_LAST=0xe7,
	SCSU_UNICODE_DEFINE_FIRST=0xe8,
	SCSU_UNICODE_DEFINE_LAST=0xef,
	SCSU_UNICODE_QUOTE=0xf0,
	SCSU_UNICODE_DEFINE_EXTENDED=0xf1,
	SCSU_UNICODE_RESERVED=0xf2,
}scsu_command;

static bool window_offset(uint8_t index,uint32_t*offset){
	static const uint16_t special[]={0x00c0,0x0250,0x0370,0x0530,0x3040,0x30a0,0xff60};
	if(index&&index<=0x67)*offset=(uint32_t)index*0x80;
	else if(index>=0x68&&index<=0xa7)*offset=0xe000+((uint32_t)index-0x68)*0x80;
	else if(index>=0xf9)*offset=special[index-0xf9];
	else return false;
	return true;
}

bool efi_hii_character_valid(uint32_t character){
	if(character>0x10ffff)return false;
	if(character>=0xd800&&character<=0xdfff)return false;
	if(character<EFI_HII_RESERVED_CHARACTER_FIRST||character>EFI_HII_RESERVED_CHARACTER_LAST)return true;
	/* Defined display controls are the explicit exception to the private-use exclusion. */
	return (character>=EFI_HII_CONTROL_FONT_BASE&&character<=EFI_HII_CONTROL_FONT_BASE+UINT8_MAX)||
		(character>=EFI_HII_CONTROL_SIZE_BASE&&character<=EFI_HII_CONTROL_SIZE_BASE+UINT8_MAX)||
		(character>=EFI_HII_CONTROL_STYLE_BASE+EFI_HII_CONTROL_BOLD_ON&&
		character<=EFI_HII_CONTROL_STYLE_BASE+EFI_HII_CONTROL_DOUBLE_UNDERLINE_OFF);
}

bool efi_hii_text_unit_valid(const char16*text,size_t at,size_t units,bool pair){
	if(!text||at>=units)return false;
	uint32_t value=text[at];
	if(value<0xd800||value>0xdfff)return efi_hii_character_valid(value);
	if(value>0xdbff)return false;
	if(!pair||at+1>=units)return false;
	uint32_t low=text[at+1];
	if(low<0xdc00||low>0xdfff)return false;
	return efi_hii_character_valid(0x10000+((value-0xd800)<<10)+(low-0xdc00));
}

static efi_status append_unit(char16**text,size_t*capacity,size_t*count,uint32_t value){
	if(!efi_hii_character_valid(value))return EFI_INVALID_PARAMETER;
	size_t needed=*count+(value>0xffff?2:1);
	if(needed>EFI_HII_STRING_UNIT_LIMIT)return EFI_OUT_OF_RESOURCES;
	if(needed>*capacity){
		size_t expanded=MAX(needed,MIN(EFI_HII_STRING_UNIT_LIMIT,MAX(*capacity*2,32)));
		char16*buffer=realloc(*text,expanded*sizeof(*buffer));
		if(!buffer)return EFI_OUT_OF_RESOURCES;
		*text=buffer;
		*capacity=expanded;
	}
	if(value>0xffff){
		value-=0x10000;
		(*text)[(*count)++]=0xd800+(value>>10);
		(*text)[(*count)++]=0xdc00+(value&0x3ff);
	}else (*text)[(*count)++]=(char16)value;
	return EFI_SUCCESS;
}

efi_status efi_hii_scsu_decode(
	const uint8_t*bytes,size_t size,const char16*windows,char16**out,size_t*units,size_t*used,size_t*allocation
){
	if(!bytes||!windows||!out||!units||!used)return EFI_INVALID_PARAMETER;
	uint32_t dynamic[8];
	for(unsigned i=0;i<ARRAY_SIZE(dynamic);i++)dynamic[i]=windows[8+i];
	bool unicode=false;
	unsigned window=0;
	size_t at=0,count=0,capacity=0;
	char16*text=NULL;
	efi_status status=EFI_INVALID_PARAMETER;
	while(at<size){
		uint8_t byte=bytes[at++];
		uint32_t value=0;
		if(unicode){
			if(byte>=SCSU_UNICODE_SELECT_FIRST&&byte<=SCSU_UNICODE_SELECT_LAST){
				window=byte-SCSU_UNICODE_SELECT_FIRST;
				unicode=false;
				continue;
			}
			if(byte>=SCSU_UNICODE_DEFINE_FIRST&&byte<=SCSU_UNICODE_DEFINE_LAST){
				window=byte-SCSU_UNICODE_DEFINE_FIRST;
				if(at==size||!window_offset(bytes[at++],&dynamic[window]))goto fail;
				unicode=false;
				continue;
			}
			if(byte==SCSU_UNICODE_RESERVED)goto fail;
			if(byte==SCSU_UNICODE_DEFINE_EXTENDED)goto extended;
			if(byte==SCSU_UNICODE_QUOTE)goto quoted;
			if(at==size)goto fail;
			value=(uint32_t)byte<<8|bytes[at++];
		}else{
			if(byte==EFI_HII_CONTROL_ESCAPE){
				if(at==size)goto fail;
				uint8_t control=bytes[at++];
				if(control==EFI_HII_CONTROL_FONT||control==EFI_HII_CONTROL_SIZE){
					if(at==size)goto fail;
					value=(control==EFI_HII_CONTROL_FONT?EFI_HII_CONTROL_FONT_BASE:EFI_HII_CONTROL_SIZE_BASE)+bytes[at++];
				}else if(control>=EFI_HII_CONTROL_BOLD_ON&&control<=EFI_HII_CONTROL_DOUBLE_UNDERLINE_OFF)
					value=EFI_HII_CONTROL_STYLE_BASE+control;
				else goto fail;
			}else if(byte>=0x80)value=dynamic[window]+byte-0x80;
			else if(byte>=0x20||!byte||byte=='\t'||byte=='\n'||byte=='\r')value=byte;
			else if(byte>=SCSU_QUOTE_FIRST&&byte<=SCSU_QUOTE_LAST){
				if(at==size)goto fail;
				unsigned selected=byte-SCSU_QUOTE_FIRST;
				byte=bytes[at++];
				value=byte<0x80?windows[selected]+byte:dynamic[selected]+byte-0x80;
			}else if(byte>=SCSU_SELECT_FIRST&&byte<=SCSU_SELECT_LAST){
				window=byte-SCSU_SELECT_FIRST;
				continue;
			}else if(byte>=SCSU_DEFINE_FIRST&&byte<=SCSU_DEFINE_LAST){
				window=byte-SCSU_DEFINE_FIRST;
				if(at==size||!window_offset(bytes[at++],&dynamic[window]))goto fail;
				continue;
			}else if(byte==SCSU_SWITCH_UNICODE){
				unicode=true;
				continue;
			}else if(byte==SCSU_DEFINE_EXTENDED){
extended:
				if(size-at<2)goto fail;
				window=bytes[at]>>5;
				dynamic[window]=0x10000+(((uint32_t)(bytes[at]&0x1f)<<8)|bytes[at+1])*0x80;
				at+=2;
				unicode=false;
				continue;
			}else if(byte==SCSU_QUOTE_UNICODE){
quoted:
				if(size-at<2)goto fail;
				value=(uint32_t)bytes[at]<<8|bytes[at+1];
				at+=2;
			}else goto fail;
		}
		status=append_unit(&text,&capacity,&count,value);
		if(status!=EFI_SUCCESS)goto fail;
		if(!value){
			*out=text;
			*units=count;
			*used=at;
			if(allocation)*allocation=capacity*sizeof(char16);
			return EFI_SUCCESS;
		}
		status=EFI_INVALID_PARAMETER;
	}
fail:
	free(text);
	return status;
}

efi_status efi_hii_ucs2_decode(const uint8_t*bytes,size_t size,char16**out,size_t*units,size_t*used){
	if(!bytes||!out||!units||!used)return EFI_INVALID_PARAMETER;
	size_t count=0;
	while(sizeof(char16)<=size-count*sizeof(char16)){
		char16 character;
		memcpy(&character,bytes+count*sizeof(character),sizeof(character));
		if(!efi_hii_character_valid(character))return EFI_INVALID_PARAMETER;
		if(++count>EFI_HII_STRING_UNIT_LIMIT)return EFI_OUT_OF_RESOURCES;
		if(!character){
			char16*text=malloc(count*sizeof(*text));
			if(!text)return EFI_OUT_OF_RESOURCES;
			memcpy(text,bytes,count*sizeof(*text));
			*out=text;
			*units=count;
			*used=count*sizeof(*text);
			return EFI_SUCCESS;
		}
	}
	return EFI_INVALID_PARAMETER;
}
