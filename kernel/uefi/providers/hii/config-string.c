/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"config-private.h"

int efi_hii_config_hex(char16 character){
	if(character>='0'&&character<='9')return character-'0';
	if(character>='a'&&character<='f')return character-'a'+10;
	if(character>='A'&&character<='F')return character-'A'+10;
	return -1;
}

efi_status efi_hii_config_read(efi_hii_database*state,uintn_t address,char16**out,size_t*units){
	if(!address)return EFI_INVALID_PARAMETER;
	char16*text=NULL;
	size_t capacity=0;
	for(size_t i=0;i<EFI_HII_CONFIG_UNIT_LIMIT;i++){
		if(i==capacity){
			size_t next=MIN(EFI_HII_CONFIG_UNIT_LIMIT,MAX(capacity*2,64));
			char16*copy=realloc(text,next*sizeof(*copy));
			if(!copy){
				free(text);
				return EFI_OUT_OF_RESOURCES;
			}
			text=copy;
			capacity=next;
		}
		if(address>UINTN_MAX-i*sizeof(*text)||mm_copy_from_user(state->domain->mm,text+i,address+i*sizeof(*text),sizeof(*text)))break;
		if(!text[i]){
			*out=text;
			*units=i;
			return EFI_SUCCESS;
		}
	}
	free(text);
	return EFI_INVALID_PARAMETER;
}

efi_status efi_hii_config_append(efi_hii_config_buffer*buffer,const char16*text,size_t units){
	if(units>=EFI_HII_CONFIG_UNIT_LIMIT-buffer->units)return EFI_OUT_OF_RESOURCES;
	size_t needed=buffer->units+units+1;
	if(needed>buffer->capacity){
		size_t capacity=MIN(EFI_HII_CONFIG_UNIT_LIMIT,MAX(needed,MAX(buffer->capacity*2,64)));
		char16*copy=realloc(buffer->text,capacity*sizeof(*copy));
		if(!copy)return EFI_OUT_OF_RESOURCES;
		buffer->text=copy;
		buffer->capacity=capacity;
	}
	if(units)memcpy(buffer->text+buffer->units,text,units*sizeof(*text));
	buffer->units+=units;
	buffer->text[buffer->units]=0;
	return EFI_SUCCESS;
}

efi_status efi_hii_config_emit(efi_hii_database*state,const char16*text,size_t units,uintn_t output){
	if(!efi_hii_output(state,output,sizeof(uintn_t))||units>=EFI_HII_CONFIG_UNIT_LIMIT)return EFI_INVALID_PARAMETER;
	uintn_t pool=0;
	efi_status status=efi_domain_allocate_pool(state->domain,efi_bs_data,(units+1)*sizeof(*text),&pool);
	if(status!=EFI_SUCCESS)return status;
	if((units&&mm_copy_to_user(state->domain->mm,pool,text,units*sizeof(*text)))||
		mm_copy_to_user(state->domain->mm,pool+units*sizeof(*text),L"",sizeof(*text))||
		mm_copy_to_user(state->domain->mm,output,&pool,sizeof(pool))){
		(void)efi_domain_free_pool(state->domain,pool);
		return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}

efi_status efi_hii_config_progress(efi_hii_database*state,uintn_t output,uintn_t original,size_t index){
	if(!efi_hii_output(state,output,sizeof(uintn_t))||original>UINTN_MAX-index*sizeof(char16))return EFI_INVALID_PARAMETER;
	uintn_t progress=original+index*sizeof(char16);
	if(mm_copy_to_user(state->domain->mm,output,&progress,sizeof(progress)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static bool prefix(const char16*text,size_t units,size_t start,const char16*key){
	size_t length=wcslen(key);
	return start<=units&&length<=units-start&&!memcmp(text+start,key,length*sizeof(*text));
}

static efi_status field(const char16*text,size_t units,size_t*at,const char16*key,size_t*start,size_t*length){
	if(!prefix(text,units,*at,key))return EFI_INVALID_PARAMETER;
	*at+=wcslen(key);
	*start=*at;
	while(*at<units&&text[*at]!='&'){
		if(efi_hii_config_hex(text[*at])<0)return EFI_INVALID_PARAMETER;
		(*at)++;
	}
	*length=*at-*start;
	return EFI_SUCCESS;
}

static uint8_t byte(const char16*text){
	return (efi_hii_config_hex(text[0])<<4)|efi_hii_config_hex(text[1]);
}

void efi_hii_config_header_free(efi_hii_config_header*header){
	free(header->name);
	free(header->path);
	memzero(header,sizeof(*header));
}

efi_status efi_hii_config_header_read(const char16*text,size_t units,size_t start,efi_hii_config_header*header,size_t*error){
	memzero(header,sizeof(*header));
	size_t at=start,first=0,length=0;
	*error=start?start-1:0;
	efi_status status=field(text,units,&at,L"GUID=",&first,&length);
	if(status!=EFI_SUCCESS||length!=sizeof(efi_guid)*2)return EFI_INVALID_PARAMETER;
	for(size_t i=0;i<sizeof(efi_guid);i++)((uint8_t*)&header->guid)[i]=byte(text+first+i*2);
	*error=at;
	status=field(text,units,&at,L"&NAME=",&first,&length);
	if(status!=EFI_SUCCESS||length%4)return EFI_INVALID_PARAMETER;
	header->name=calloc(length/4+1,sizeof(char16));
	if(!header->name)return EFI_OUT_OF_RESOURCES;
	for(size_t i=0;i<length/4;i++){
		unsigned value=0;
		for(unsigned j=0;j<4;j++)value=value*16+efi_hii_config_hex(text[first+i*4+j]);
		if(!value)return EFI_INVALID_PARAMETER;
		header->name[i]=value;
	}
	*error=at;
	status=field(text,units,&at,L"&PATH=",&first,&length);
	if(status!=EFI_SUCCESS||!length||length%2||length/2>EFI_PATH_MAX_BYTES)return EFI_INVALID_PARAMETER;
	header->path_size=length/2;
	header->path=malloc(header->path_size);
	if(!header->path)return EFI_OUT_OF_RESOURCES;
	for(size_t i=0;i<header->path_size;i++)header->path[i]=byte(text+first+i*2);
	size_t checked=0;
	if(efi_path_validate(header->path,header->path_size,&checked,NULL)||checked!=header->path_size)return EFI_INVALID_PARAMETER;
	header->body=header->content=at;
	if(prefix(text,units,at,L"&ALTCFG=")){
		*error=at;
		status=field(text,units,&at,L"&ALTCFG=",&first,&length);
		if(status!=EFI_SUCCESS||length!=4)return EFI_INVALID_PARAMETER;
		for(unsigned i=0;i<4;i++)header->alt=header->alt*16+efi_hii_config_hex(text[first+i]);
		header->alternate=true;
		header->content=at;
	}
	header->end=at;
	while(header->end<units&&!prefix(text,units,header->end,L"&GUID="))header->end++;
	return EFI_SUCCESS;
}

static efi_status number(const char16*text,size_t units,size_t*at,const char16*key,size_t*out){
	size_t start,length;
	efi_status status=field(text,units,at,key,&start,&length);
	if(status!=EFI_SUCCESS||!length)return EFI_INVALID_PARAMETER;
	size_t value=0;
	for(size_t i=0;i<length;i++){
		unsigned digit=efi_hii_config_hex(text[start+i]);
		if(value>(SIZE_MAX-digit)/16)return EFI_INVALID_PARAMETER;
		value=value*16+digit;
	}
	*out=value;
	return EFI_SUCCESS;
}

efi_status efi_hii_config_range_read(const char16*text,size_t units,size_t start,bool response,efi_hii_config_range*range){
	size_t at=start;
	memzero(range,sizeof(*range));
	range->start=start;
	efi_status status=number(text,units,&at,start?L"&OFFSET=":L"OFFSET=",&range->offset);
	if(status!=EFI_SUCCESS)return status;
	status=number(text,units,&at,L"&WIDTH=",&range->width);
	if(status!=EFI_SUCCESS||!range->width||range->offset>SIZE_MAX-range->width)return EFI_INVALID_PARAMETER;
	if(response){
		status=field(text,units,&at,L"&VALUE=",&range->value,&range->digits);
		if(status!=EFI_SUCCESS||!range->digits)return EFI_INVALID_PARAMETER;
		/* Leading zeroes may exceed the numeric width, but never discard nonzero bits. */
		if(range->width<=SIZE_MAX/2&&range->digits>range->width*2){
			for(size_t i=0;i<range->digits-range->width*2;i++)if(text[range->value+i]!='0')return EFI_INVALID_PARAMETER;
		}
	}
	range->end=at;
	return EFI_SUCCESS;
}

efi_status efi_hii_config_body(const char16*text,const efi_hii_config_header*header,bool response,size_t*error){
	size_t at=header->content;
	while(at<header->end){
		*error=at;
		if(prefix(text,header->end,at,L"&OFFSET=")){
			efi_hii_config_range range;
			efi_status status=efi_hii_config_range_read(text,header->end,at,response,&range);
			if(status!=EFI_SUCCESS)return status;
			at=range.end;
			continue;
		}
		if(text[at++]!='&'||at==header->end)return EFI_INVALID_PARAMETER;
		char16 c=text[at];
		if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'))return EFI_INVALID_PARAMETER;
		size_t name=at;
		while(at<header->end){
			c=text[at];
			if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'))break;
			at++;
		}
		static const char16*reserved[]={L"GUID",L"NAME",L"PATH",L"ALTCFG",L"OFFSET",L"WIDTH",L"VALUE"};
		for(size_t i=0;i<ARRAY_SIZE(reserved);i++)
			if(at-name==wcslen(reserved[i])&&!memcmp(text+name,reserved[i],(at-name)*sizeof(char16)))return EFI_INVALID_PARAMETER;
		if(response){
			if(at==header->end||text[at++]!='=')return EFI_INVALID_PARAMETER;
			size_t value=at;
			while(at<header->end&&efi_hii_config_hex(text[at])>=0)at++;
			if(at==value)return EFI_INVALID_PARAMETER;
		}
		if(at<header->end&&text[at]!='&')return EFI_INVALID_PARAMETER;
	}
	return EFI_SUCCESS;
}
