/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include"zipfs-name.h"

bool zipfs_utf8_valid(const char*text,size_t length){
	size_t at=0;
	while(at<length){
		uint8_t lead=(uint8_t)text[at++];
		uint32_t value;
		size_t continuation,minimum;
		if(lead<0x80U)continue;
		if(lead>=0xc2U&&lead<=0xdfU)value=lead&0x1fU,continuation=1U,minimum=0x80U;
		else if(lead>=0xe0U&&lead<=0xefU)value=lead&0x0fU,continuation=2U,minimum=0x800U;
		else if(lead>=0xf0U&&lead<=0xf4U)value=lead&0x07U,continuation=3U,minimum=0x10000U;
		else return false;
		if(length-at<continuation)return false;
		for(size_t index=0;index<continuation;index++){
			uint8_t next=(uint8_t)text[at++];
			if((next&0xc0U)!=0x80U)return false;
			value=value<<6|(next&0x3fU);
		}
		if(value<minimum||value>0x10ffffU||(value>=0xd800U&&value<=0xdfffU))return false;
	}
	return true;
}

int zipfs_name_normalize(
	const char*name,size_t length,char*out,size_t capacity,bool*directory
){
	size_t component=0;
	bool is_directory;
	if(!name||!out||!capacity||!directory)return EINVAL;
	if(!length||name[0]=='/'||!zipfs_utf8_valid(name,length))return EINVAL;
	is_directory=name[length-1U]=='/';
	if(is_directory)length--;
	if(!length||length>=capacity)return length>=capacity?ENAMETOOLONG:EINVAL;
	for(size_t index=0;index<length;index++){
		uint8_t value=(uint8_t)name[index];
		if(value<' ')return EINVAL;
		if(value==0x7fU)return EINVAL;
		if(value=='/'){
			if(!component||
				(component==1U&&name[index-1U]=='.')||
				(component==2U&&name[index-2U]=='.'&&name[index-1U]=='.'))return EINVAL;
			component=0;
			continue;
		}
		if(++component>=ZIPFS_NAME_MAX)return ENAMETOOLONG;
	}
	if(!component||(component==1U&&name[length-1U]=='.')||
		(component==2U&&name[length-2U]=='.'&&name[length-1U]=='.'))return EINVAL;
	/* Reject a leading "./" and any component that only contains dots. */
	if(length>=2U&&name[0]=='.'&&name[1]=='/')return EINVAL;
	for(size_t index=0;index<length;){
		size_t finish=index;
		while(finish<length&&name[finish]!='/')finish++;
		if(finish-index>=ZIPFS_NAME_MAX)return ENAMETOOLONG;
		index=finish+1U;
	}
	memcpy(out,name,length);
	out[length]=0;
	*directory=is_directory;
	return 0;
}
