/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/firmware/efi-path.h>

int efi_utf8_to_utf16(const char*source,char16*destination,size_t capacity,size_t*units){
	size_t count=0;
	if(!source||!units)return EINVAL;
	const uint8_t*at=(const void*)source;
	while(*at){
		uint32_t code=*at++,minimum=0;
		unsigned continuation=0;
		if(code>=0xF0&&code<=0xF4)continuation=3,minimum=0x10000,code&=7;
		else if(code>=0xE0&&code<=0xEF)continuation=2,minimum=0x800,code&=15;
		else if(code>=0xC2&&code<=0xDF)continuation=1,minimum=0x80,code&=31;
		else if(code>=0x80)return EILSEQ;
		for(unsigned i=0;i<continuation;i++){
			if((*at&0xC0)!=0x80)return EILSEQ;
			code=(code<<6)|(*at++&63);
		}
		if(code<minimum||code>0x10FFFF||(code>=0xD800&&code<=0xDFFF))return EILSEQ;
		size_t needed=code>=0x10000?2:1;
		if(destination&&needed>capacity-MIN(count,capacity))return ENOSPC;
		if(destination){
			if(needed==2){
				code-=0x10000;
				destination[count++]=0xD800+(code>>10);
				destination[count++]=0xDC00+(code&1023);
			}else destination[count++]=code;
		}else count+=needed;
	}
	if(destination){
		if(count>=capacity)return ENOSPC;
		destination[count]=0;
	}
	*units=count;
	return 0;
}

int efi_path_validate_node(const void*data,size_t size){
	efi_device_path_protocol node;
	if(!data||size<sizeof(node))return EINVAL;
	memcpy(&node,data,sizeof(node));
	if(node.length!=size||size>UINT16_MAX)return EINVAL;
	if(node.type==DEVICE_PATH_TYPE_END)return size==sizeof(node)&&
		(node.sub_type==DEVICE_PATH_SUB_TYPE_END||node.sub_type==DEVICE_PATH_SUB_TYPE_INSTANCE_END)?0:EINVAL;
	if(!node.type||node.type>5||!node.sub_type)return EINVAL;
	if(node.type==1&&node.sub_type==1&&size!=6)return EINVAL;
	if(node.type==2&&node.sub_type==1&&size!=12)return EINVAL;
	if(node.type==4&&node.sub_type==4){
		if(size<6||size%2)return EINVAL;
		for(size_t offset=sizeof(node);offset<size;offset+=sizeof(char16)){
			char16 value;
			memcpy(&value,(const uint8_t*)data+offset,sizeof(value));
			if(!value)return offset+sizeof(value)==size?0:EINVAL;
		}
		return EINVAL;
	}
	return 0;
}

int efi_path_validate(const void*path,size_t limit,size_t*size,bool*multiple){
	const uint8_t*bytes=path;
	size_t offset=0;
	bool instance=false,multi=false;
	if(!path||!size||limit<sizeof(efi_device_path_protocol))return EINVAL;
	limit=MIN(limit,(size_t)EFI_PATH_MAX_BYTES);
	while(offset<limit){
		efi_device_path_protocol node;
		if(limit-offset<sizeof(node))return EINVAL;
		memcpy(&node,bytes+offset,sizeof(node));
		if(node.length<sizeof(node)||node.length>limit-offset)return EINVAL;
		if(efi_path_validate_node(bytes+offset,node.length))return EINVAL;
		if(node.type==DEVICE_PATH_TYPE_END){
			if(node.length!=sizeof(node))return EINVAL;
			if(node.sub_type==DEVICE_PATH_SUB_TYPE_END){
				if(!instance&&offset)return EINVAL;
				*size=offset+sizeof(node);
				if(multiple)*multiple=multi;
				return 0;
			}
			if(node.sub_type!=DEVICE_PATH_SUB_TYPE_INSTANCE_END||!instance)return EINVAL;
			instance=false,multi=true;
		}else{
			if(node.type==4&&node.sub_type==4){
				uint16_t terminator;
				if(node.length<6||node.length%2)return EINVAL;
				memcpy(&terminator,bytes+offset+node.length-2,2);
				if(terminator)return EINVAL;
			}
			instance=true;
		}
		offset+=node.length;
	}
	return EINVAL;
}

int efi_path_file(const char*path,uint64_t base,uint64_t size,void**result,size_t*length){
	size_t units;
	int r;
	if(!path||!result||!length||!size||base>UINT64_MAX-size)return EINVAL;
	if((r=efi_utf8_to_utf16(path,NULL,0,&units)))return r;
	size_t file_size=sizeof(efi_device_path_protocol)+(units+1)*sizeof(char16);
	if(file_size>UINT16_MAX)return ENAMETOOLONG;
	size_t total=sizeof(memmap_device_path)+file_size+sizeof(efi_device_path_protocol);
	uint8_t*bytes=zalloc(total);
	if(!bytes)return ENOMEM;
	memmap_device_path*memory=(void*)bytes;
	memory->header=(efi_device_path_protocol){DEVICE_PATH_TYPE_HARDWARE_DEVICE,DEVICE_PATH_SUB_TYPE_MEMORY,sizeof(*memory)};
	memory->type=efi_loader_code;
	memory->starting.uintn=base;
	memory->ending.uintn=base+size-1;
	efi_device_path_protocol*file=(void*)(bytes+sizeof(*memory));
	*file=(efi_device_path_protocol){4,4,file_size};
	char16*name=(void*)(file+1);
	r=efi_utf8_to_utf16(path,name,units+1,&units);
	if(r){
		free(bytes);
		return r;
	}
	for(size_t i=0;i<units;i++)if(name[i]=='/')name[i]='\\';
	efi_device_path_protocol*end=(void*)(bytes+total-sizeof(*end));
	*end=(efi_device_path_protocol){DEVICE_PATH_TYPE_END,DEVICE_PATH_SUB_TYPE_END,sizeof(*end)};
	*result=bytes;
	*length=total;
	return 0;
}

int efi_load_options(char*const argv[],char16**result,size_t*length){
	size_t bytes=0,at=0,units=0;
	if(!result||!length)return EINVAL;
	*result=NULL,*length=0;
	if(!argv||!argv[0]||!argv[1])return 0;
	for(size_t i=1;argv[i];i++){
		size_t size=strlen(argv[i]);
		if(bytes>EFI_PATH_MAX_BYTES-3||size>(EFI_PATH_MAX_BYTES-bytes-3)/2)return E2BIG;
		bytes+=size*2+3;
		if(bytes>EFI_PATH_MAX_BYTES)return E2BIG;
	}
	char*text=malloc(bytes+1);
	if(!text)return ENOMEM;
	for(size_t i=1;argv[i];i++){
		const char*arg=argv[i];
		bool quote=!*arg||strpbrk(arg," \t\"")!=NULL;
		if(i>1)text[at++]=' ';
		if(quote)text[at++]='"';
		for(;*arg;arg++){
			if(*arg=='"'||*arg=='\\')text[at++]='\\';
			text[at++]=*arg;
		}
		if(quote)text[at++]='"';
	}
	text[at]=0;
	int r=efi_utf8_to_utf16(text,NULL,0,&units);
	char16*options=NULL;
	if(!r&&!(options=malloc((units+1)*sizeof(char16))))r=ENOMEM;
	if(!r)r=efi_utf8_to_utf16(text,options,units+1,&units);
	free(text);
	if(r){
		free(options);
		return r;
	}
	*result=options;
	*length=(units+1)*sizeof(char16);
	return 0;
}
