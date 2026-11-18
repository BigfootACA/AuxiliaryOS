#include "boot-item-form.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int parse_hex(const char*text,size_t minimum,size_t maximum,uint64_t*out){
	uint64_t number=0;
	size_t digits=0;
	if(!text||!out)return -(errno=EINVAL);
	if(text[0]=='0'&&(text[1]=='x'||text[1]=='X'))text+=2;
	for(;*text;text++){
		unsigned digit;
		if(*text>='0'&&*text<='9')digit=(unsigned)(*text-'0');
		else if(*text>='a'&&*text<='f')digit=(unsigned)(*text-'a'+10);
		else if(*text>='A'&&*text<='F')digit=(unsigned)(*text-'A'+10);
		else return -(errno=EINVAL);
		if(++digits>maximum||number>(UINT64_MAX-digit)/16U)return -(errno=EOVERFLOW);
		number=number*16U+digit;
	}
	if(digits<minimum)return -(errno=EINVAL);
	*out=number;
	return 0;
}

int boot_item_parse_region(const char*base,const char*size,boot_config_memory_region*region){
	boot_config_memory_region parsed;
	if(!region)return -(errno=EINVAL);
	if(parse_hex(base,1,16,&parsed.base)<0||parse_hex(size,1,16,&parsed.size)<0||
	   boot_config_memory_region_validate(&parsed)<0)return -errno;
	*region=parsed;
	return 0;
}

int boot_item_parse_region_end(const char*base,const char*end,boot_config_memory_region*region){
	boot_config_memory_region parsed;
	uint64_t limit;
	if(!region)return -(errno=EINVAL);
	if(parse_hex(base,1,16,&parsed.base)<0||parse_hex(end,1,16,&limit)<0)return -errno;
	if(limit<=parsed.base)return -(errno=EINVAL);
	parsed.size=limit-parsed.base;
	*region=parsed;
	return 0;
}

int boot_item_parse_option(const char*text,uint16_t*option){
	uint64_t value;
	if(!text||!option||strlen(text)!=4)return -(errno=EINVAL);
	if(parse_hex(text,4,4,&value)<0)return -errno;
	*option=(uint16_t)value;
	return 0;
}

int boot_item_parse_paths(const char*text,
	char paths[BOOT_CONFIG_PATH_COUNT_MAX][BOOT_CONFIG_PATH_MAX],size_t*count
){
	char (*parsed)[BOOT_CONFIG_PATH_MAX];
	const char*start,*end;
	size_t used=0,length;
	int error;
	if(!text||!paths||!count)return -(errno=EINVAL);
	if(!(parsed=calloc(BOOT_CONFIG_PATH_COUNT_MAX,sizeof(*parsed))))return -(errno=ENOMEM);
	start=text;
	while(*start){
		end=strchr(start,'\n');
		length=end?(size_t)(end-start):strlen(start);
		if(!length){errno=EINVAL;goto fail;}
		if(length>=BOOT_CONFIG_PATH_MAX){errno=ENAMETOOLONG;goto fail;}
		if(used==BOOT_CONFIG_PATH_COUNT_MAX){errno=E2BIG;goto fail;}
		memcpy(parsed[used++],start,length);
		if(!end)break;
		start=end+1;
		if(!*start){errno=EINVAL;goto fail;}
	}
	memcpy(paths,parsed,BOOT_CONFIG_PATH_COUNT_MAX*sizeof(*parsed));
	*count=used;
	free(parsed);
	return 0;
fail:
	error=errno;
	free(parsed);
	return -(errno=error);
}
