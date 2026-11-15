/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef EFI_BOOT_VARIABLE_H
#define EFI_BOOT_VARIABLE_H
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<errno.h>

#define EFI_BOOT_DATA_MAX (64U*1024U)
#define EFI_LOAD_OPTION_ACTIVE 0x00000001U
#define EFI_LOAD_OPTION_FORCE_RECONNECT 0x00000002U
#define EFI_LOAD_OPTION_HIDDEN 0x00000008U
#define EFI_LOAD_OPTION_CATEGORY 0x00001f00U
#define EFI_LOAD_OPTION_CATEGORY_BOOT 0x00000000U
#define EFI_LOAD_OPTION_CATEGORY_APP 0x00000100U
#define EFI_LOAD_OPTION_MASK (EFI_LOAD_OPTION_ACTIVE|EFI_LOAD_OPTION_FORCE_RECONNECT|\
	EFI_LOAD_OPTION_HIDDEN|EFI_LOAD_OPTION_CATEGORY)

static inline bool efi_boot_indexed(const char*name,const char*prefix){
	size_t length=strlen(prefix);
	if(strncmp(name,prefix,length)||strlen(name)!=length+4)return false;
	for(size_t i=length;i<length+4;i++)
		if(!((name[i]>='0'&&name[i]<='9')||(name[i]>='A'&&name[i]<='F')))return false;
	return true;
}

static inline int efi_boot_variable_name(const char*name,const void*guid,bool writing){
	static const uint8_t global[16]={0x61,0xdf,0xe4,0x8b,0xca,0x93,0xd2,0x11,
		0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c};
	if(!name||!guid)return -EINVAL;
	if(memcmp(guid,global,sizeof(global)))return -EACCES;
	if(strcmp(name,"BootOrder")&&strcmp(name,"DriverOrder")&&strcmp(name,"BootNext")&&
		strcmp(name,"Timeout")&&strcmp(name,"OsIndications")&&(writing||strcmp(name,"BootCurrent"))&&
		!efi_boot_indexed(name,"Boot")&&!efi_boot_indexed(name,"Driver"))return -EACCES;
	return 0;
}

static inline int efi_boot_variable_policy(const char*name,const void*guid,uint32_t attrs,size_t size){
	int r=efi_boot_variable_name(name,guid,true);
	if(r)return r;
	if(size>EFI_BOOT_DATA_MAX||attrs&~0x7fU)return -EINVAL;
	if(attrs&0x38U)return -EACCES;
	if(!size&&!(attrs&0x40U))return attrs==0||attrs==7?0:-EINVAL;
	return (attrs&~0x40U)==7?0:-EINVAL;
}

static inline uint16_t efi_boot_u16(const uint8_t*data){
	return (uint16_t)data[0]|((uint16_t)data[1]<<8);
}

/* Validate the complete value, including the old bytes of an append. */
static inline int efi_boot_variable_payload(const char*name,const void*bytes,size_t size){
	const uint8_t*data=bytes;
	if(!data||size>EFI_BOOT_DATA_MAX)return -EINVAL;
	if(!strcmp(name,"BootOrder")||!strcmp(name,"DriverOrder"))return size%2?-EINVAL:0;
	if(!strcmp(name,"BootNext")||!strcmp(name,"Timeout"))return size==2?0:-EINVAL;
	if(!strcmp(name,"OsIndications"))return size==8?0:-EINVAL;
	if(size<12)return -EINVAL;
	uint32_t attributes=(uint32_t)efi_boot_u16(data)|((uint32_t)efi_boot_u16(data+2)<<16);
	uint32_t category=attributes&EFI_LOAD_OPTION_CATEGORY;
	if(attributes&~EFI_LOAD_OPTION_MASK)return -EINVAL;
	if(efi_boot_indexed(name,"Boot")&&category!=EFI_LOAD_OPTION_CATEGORY_BOOT&&
		category!=EFI_LOAD_OPTION_CATEGORY_APP)return -EINVAL;
	size_t path=efi_boot_u16(data+4),offset=6;
	while(offset+2<=size&&efi_boot_u16(data+offset))offset+=2;
	if(offset+2>size)return -EINVAL;
	offset+=2;
	if(path<4||path>size-offset)return -EINVAL;
	size_t end=offset+path;
	while(end-offset>=4){
		size_t length=efi_boot_u16(data+offset+2);
		if(length<4||length>end-offset)return -EINVAL;
		if(data[offset]==0x7f){
			if(length!=4)return -EINVAL;
			if(data[offset+1]==0xff)return offset+4==end?0:-EINVAL;
			if(data[offset+1]!=1||offset+4==end)return -EINVAL;
		}
		offset+=length;
	}
	return -EINVAL;
}
#endif
