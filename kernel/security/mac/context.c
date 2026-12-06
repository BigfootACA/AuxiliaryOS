/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "policy-private.h"

static int context_part(char **next,char *part,size_t capacity)
{
	char *start=*next,*end=strchr(start,':');
	size_t length=end?(size_t)(end-start):strlen(start);
	if(!length||length>=capacity)return EINVAL;
	memcpy(part,start,length);part[length]=0;
	*next=end?end+1:start+length;
	return 0;
}

int mac_context_parse(const struct mac_policy *p,const char *text,struct mac_context *out)
{
	if(!text||!text[0]||strnlen(text,MAC_CONTEXT_MAX)==MAC_CONTEXT_MAX)return EINVAL;
	char copy[MAC_CONTEXT_MAX],part[MAC_CONTEXT_MAX],*next=copy;
	memcpy(copy,text,strlen(text)+1);
	for(const unsigned char *c=(const void*)copy;*c;c++)if(*c<0x21||*c>0x7e)return EINVAL;
	struct mac_context value={0};
	if(context_part(&next,part,sizeof(part)))return EINVAL;
	if(!strcmp(part,"system_u"))value.user=0;
	else if(!strcmp(part,"user_u"))value.user=1;
	else if(!strcmp(part,"app_u"))value.user=2;
	else return EINVAL;
	if(context_part(&next,part,sizeof(part)))return EINVAL;
	if(!strcmp(part,"object_r"))value.role=0;
	else if(!strcmp(part,"system_r"))value.role=1;
	else if(!strcmp(part,"user_r"))value.role=2;
	else if(!strcmp(part,"app_r"))value.role=3;
	else return EINVAL;
	if(context_part(&next,part,sizeof(part)))return EINVAL;
	value.type=mac_symbol(p,4,part);
	bool categories=strchr(next,':')!=NULL;
	if(value.type==MAC_NONE||context_part(&next,part,sizeof(part)))return EINVAL;
	if(categories&&!*next)return EINVAL;
	value.level=mac_symbol(p,15,part);
	if(value.level==MAC_NONE)return EINVAL;
	const unsigned char *level=mac_record(p,15,value.level,16);
	uint32_t first=mac_u32(level+4),count=mac_u32(level+8);
	while(*next){
		char *end=strchr(next,',');
		if(end)*end=0;
		uint32_t category=mac_symbol(p,14,next);
		if(category==MAC_NONE||category>=MAC_CATEGORY_MAX)return EINVAL;
		uint64_t bit=1ULL<<(category%64);
		if(value.categories[category/64]&bit)return EINVAL;
		bool found=false;
		for(unsigned i=0;i<count;i++)if(mac_u32(mac_record(p,16,first+i,4))==category)found=true;
		if(!found)return EINVAL;
		value.categories[category/64]|=bit;
		if(!end)break;
		next=end+1;
		if(!*next)return EINVAL;
	}
	*out=value;
	return 0;
}

bool mac_context_key(unsigned kind,const char *key)
{
	if(kind<1||kind>5||!key||!*key)return false;
	if(kind==5&&strpbrk(key,"()|+^$\\"))return false;
	const char *path=key;
	if(kind==3){
		path=strchr(key,':');
		if(!path||path==key)return false;
		path++;
	}
	if(kind!=4&&*path!='/')return false;
	if(kind==4){
		for(;*path;path++)if(*path<=0x20||*path>=0x7f||strchr(":/*?[]",*path))return false;
		return true;
	}
	for(const char *s=key;s<path;s++)if(*s<=0x20||*s>=0x7f||(*s==':'&&s!=path-1)||strchr("/*?[]",*s))return false;
	for(const char *s=path;*s;s++){
		if(*s<=0x20||*s>=0x7f||strchr(":?[]",*s)||(*s=='*'&&kind!=2))return false;
		if(*s=='/'){
			if(s[1]=='/'||(!s[1]&&s!=path))return false;
			if(s[1]=='.'&&(!s[2]||s[2]=='/'||(s[2]=='.'&&(!s[3]||s[3]=='/'))))return false;
		}
	}
	return true;
}
