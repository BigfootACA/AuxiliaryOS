/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"value.h"
#include<endian.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>

bool registry_numeric_type(hive_type type){
	return type==hive_t_REG_DWORD||type==hive_t_REG_DWORD_BIG_ENDIAN||
		type==hive_t_REG_QWORD;
}

int registry_base_value(registry_number_base base){
	switch(base){
	case REGISTRY_BASE_OCTAL:return 8;
	case REGISTRY_BASE_DECIMAL:return 10;
	case REGISTRY_BASE_HEXADECIMAL:return 16;
	}
	return 0;
}

char*registry_number_text(
	uint64_t value,registry_number_base base,bool wide
){
	char buffer[40];
	int result;
	if(wide)switch(base){
	case REGISTRY_BASE_OCTAL:
		result=snprintf(buffer,sizeof(buffer),"%llo",
			(unsigned long long)value);
	break;
	case REGISTRY_BASE_DECIMAL:
		result=snprintf(buffer,sizeof(buffer),"%llu",
			(unsigned long long)value);
	break;
	case REGISTRY_BASE_HEXADECIMAL:
		result=snprintf(buffer,sizeof(buffer),"0x%016llx",
			(unsigned long long)value);
	break;
	default:return NULL;
	}else switch(base){
	case REGISTRY_BASE_OCTAL:
		result=snprintf(buffer,sizeof(buffer),"%o",(unsigned)value);
	break;
	case REGISTRY_BASE_DECIMAL:
		result=snprintf(buffer,sizeof(buffer),"%u",(unsigned)value);
	break;
	case REGISTRY_BASE_HEXADECIMAL:
		result=snprintf(buffer,sizeof(buffer),"0x%08x",(unsigned)value);
	break;
	default:return NULL;
	}
	if(result<0||(size_t)result>=sizeof(buffer))return NULL;
	return strdup(buffer);
}

char*registry_binary_text(const void*data,size_t length){
	const uint8_t*bytes=data;
	char*text,*cursor;
	if(!(text=malloc(length*3+1)))return NULL;
	cursor=text;
	for(size_t index=0;index<length;index++){
		if(index)*cursor++=' ';
		cursor+=sprintf(cursor,"%02x",bytes[index]);
	}
	*cursor=0;
	return text;
}

static char*registry_multi_edit_text(hive_h*hive,hive_value_h value){
	size_t length=0,used=0;
	char*data,*quoted,*text;
	if(!(data=hivex_value_value(hive,value,NULL,&length)))return NULL;
	quoted=regedit_multi_text(data,length);
	free(data);
	if(!quoted)return NULL;
	if(!(text=malloc(strlen(quoted)+1))){
		free(quoted);
		return NULL;
	}
	for(const char*cursor=quoted;*cursor;){
		if(*cursor++!='"'){
			free(text),free(quoted);
			return errno=EINVAL,NULL;
		}
		while(*cursor&&*cursor!='"'){
			char character=*cursor++;
			if(character=='\\')switch(*cursor++){
			case 'n':character='\n';break;
			case 'r':character='\r';break;
			case 't':character='\t';break;
			case '\\':character='\\';break;
			case '"':character='"';break;
			default:
				free(text),free(quoted);
				return errno=EINVAL,NULL;
			}
			text[used++]=character;
		}
		if(*cursor++!='"'){
			free(text),free(quoted);
			return errno=EINVAL,NULL;
		}
		text[used++]='\n';
		if(*cursor=='\n')cursor++;
	}
	if(used&&text[used-1]=='\n')used--;
	text[used]=0;
	free(quoted);
	return text;
}

char*registry_value_edit_text(
	hive_h*hive,hive_value_h value,hive_type type,registry_number_base base
){
	size_t length=0;
	char*data;
	int32_t dword;
	int64_t qword;
	switch(type){
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:
		return hivex_value_string(hive,value);
	case hive_t_REG_MULTI_SZ:
		return registry_multi_edit_text(hive,value);
	case hive_t_REG_DWORD:
	case hive_t_REG_DWORD_BIG_ENDIAN:
		errno=0,dword=hivex_value_dword(hive,value);
		if(dword<0&&errno)return NULL;
		return registry_number_text((uint32_t)dword,base,false);
	case hive_t_REG_QWORD:
		errno=0,qword=hivex_value_qword(hive,value);
		if(qword<0&&errno)return NULL;
		return registry_number_text((uint64_t)qword,base,true);
	default:
		if(!(data=hivex_value_value(hive,value,NULL,&length)))return NULL;
		char*text=registry_binary_text(data,length);
		free(data);
		return text;
	}
}

int registry_parse_number(
	const char*text,int base,uint64_t*value
){
	char*end;
	unsigned long long number;
	if(!text||!text[0]||text[0]=='-'||!value)return -(errno=EINVAL);
	errno=0,number=strtoull(text,&end,base);
	if(errno||end==text||*end)return -(errno=EINVAL);
	*value=number;
	return 0;
}

static int registry_set_number(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,registry_number_base base,const char*text
){
	uint64_t number;
	if(registry_parse_number(text,registry_base_value(base),&number)<0)return -1;
	switch(type){
	case hive_t_REG_DWORD:{
		uint32_t value;
		if(number>UINT32_MAX)return -(errno=ERANGE);
		value=htole32((uint32_t)number);
		return regedit_set_value(hive,path,name,type,&value,sizeof(value));
	}
	case hive_t_REG_DWORD_BIG_ENDIAN:{
		uint32_t value;
		if(number>UINT32_MAX)return -(errno=ERANGE);
		value=htobe32((uint32_t)number);
		return regedit_set_value(hive,path,name,type,&value,sizeof(value));
	}
	case hive_t_REG_QWORD:{
		uint64_t value=htole64(number);
		return regedit_set_value(hive,path,name,type,&value,sizeof(value));
	}
	default:return -(errno=EINVAL);
	}
}

static int registry_set_multi_text(
	regedit_hive*hive,const char*path,const char*name,const char*text
){
	static const char empty[]={0,0};
	const char*cursor=text;
	char*buffer,*out;
	size_t length=strlen(text);
	if(!length)return regedit_set_value(
		hive,path,name,hive_t_REG_MULTI_SZ,empty,sizeof(empty));
	if(!(buffer=malloc(length*3+8)))return -1;
	out=buffer;
	for(;;){
		const char*end=strchr(cursor,'\n');
		size_t item=end?(size_t)(end-cursor):strlen(cursor);
		*out++='"';
		for(size_t index=0;index<item;index++){
			const char*escape=NULL;
			switch(cursor[index]){
			case '\\':escape="\\\\";break;
			case '"':escape="\\\"";break;
			case '\r':escape="\\r";break;
			case '\t':escape="\\t";break;
			}
			if(escape){
				*out++=escape[0],*out++=escape[1];
			}else *out++=cursor[index];
		}
		*out++='"';
		if(!end)break;
		*out++='\n',cursor=end+1;
	}
	*out=0;
	int result=regedit_set_text(
		hive,path,name,hive_t_REG_MULTI_SZ,buffer);
	int saved=errno;
	free(buffer),errno=saved;
	return result;
}

/* A summary cut short stays valid UTF-8: it ends before a character, not in it. */
static void registry_copy_summary(char*text,size_t size,const char*string){
	size_t length=strlen(string);
	if(length>=size){
		length=size-1;
		while(length&&((unsigned char)string[length]&0xc0)==0x80)length--;
	}
	memcpy(text,string,length),text[length]=0;
}

void registry_value_summary(
	hive_h*hive,hive_value_h value,hive_type type,
	char*text,size_t size
){
	char*string=NULL;
	if(!value){text[0]=0;return;}
	switch(type){
	case hive_t_REG_SZ:
	case hive_t_REG_EXPAND_SZ:
	case hive_t_REG_LINK:
		text[0]=0;
		if((string=hivex_value_string(hive,value)))
			registry_copy_summary(text,size,string);
		free(string);
	break;
	case hive_t_REG_DWORD:
		snprintf(text,size,"0x%08x",(uint32_t)hivex_value_dword(hive,value));
	break;
	case hive_t_REG_QWORD:
		snprintf(text,size,"0x%016llx",(unsigned long long)hivex_value_qword(hive,value));
	break;
	default:{
		size_t length=0,used=0;
		char*data=hivex_value_value(hive,value,NULL,&length);
		text[0]=0;
		for(size_t i=0;data&&i<length&&i<12;i++)
			used+=(size_t)snprintf(text+used,size>used?size-used:0,
				"%s%02x",i?" ":"",(uint8_t)data[i]);
		free(data);
		if(length>12&&used<size)snprintf(text+used,size-used," ...");
	}break;
	}
}

int registry_value_write(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,registry_number_base base,const char*text
){
	if(registry_numeric_type(type))
		return registry_set_number(hive,path,name,type,base,text);
	if(type==hive_t_REG_MULTI_SZ)
		return registry_set_multi_text(hive,path,name,text);
	return regedit_set_text(hive,path,name,type,text);
}

int registry_value_store(
	regedit_hive*hive,const char*path,const char*old_name,const char*name,
	hive_type type,registry_number_base base,const char*text
){
	regedit_data data={0};
	hive_node_h node;
	bool moved;
	int result,saved;
	if(!hive||!path||!name||(!old_name&&!text))return -(errno=EINVAL);
	if(!(node=regedit_node(hive,path,false)))return -1;
	if(old_name&&!hivex_node_get_value(hive->hive,node,old_name))
		return -(errno=ENOENT);
	/* Value names are compared without case, as hivex stores them. */
	moved=old_name&&strcasecmp(name,old_name);
	if((!old_name||moved)&&hivex_node_get_value(hive->hive,node,name))
		return -(errno=EEXIST);
	if(old_name&&text){
		/* Text that was not touched is not written back: the bytes stay. */
		hive_value_h value=hivex_node_get_value(hive->hive,node,old_name);
		hive_type stored;
		char*current;
		if(hivex_value_type(hive->hive,value,&stored,NULL)<0)return -1;
		current=registry_value_edit_text(hive->hive,value,stored,base);
		if(current&&stored==type&&!strcmp(current,text))text=NULL;
		free(current);
	}
	if(text){
		if(registry_value_write(hive,path,name,type,base,text)<0)return -1;
		return moved?regedit_delete_value(hive,path,old_name):0;
	}
	if(!strcmp(name,old_name))return 0;
	if(regedit_get_value(hive,path,old_name,&data)<0)return -1;
	/* A change of case only replaces the value itself: delete it first. */
	if(!moved)result=regedit_delete_value(hive,path,old_name);
	else result=0;
	if(!result)result=regedit_set_value(
		hive,path,name,data.type,data.data,data.length);
	if(!result&&moved)result=regedit_delete_value(hive,path,old_name);
	saved=errno,regedit_data_free(&data),errno=saved;
	return result;
}

bool registry_value_editable(
	const char*file,const char*path,const char*name,registry_number_base base
){
	regedit_hive hive={0};
	regedit_data before={0},after={0};
	hive_node_h node;
	hive_value_h value;
	hive_type type;
	char*text=NULL;
	bool editable=false;
	/* Written into a copy in memory only: nothing here is committed. */
	if(regedit_open(&hive,file,true)<0)return false;
	if((node=regedit_node(&hive,path,false))&&
		(value=hivex_node_get_value(hive.hive,node,name))&&
		!hivex_value_type(hive.hive,value,&type,NULL)&&
		(text=registry_value_edit_text(hive.hive,value,type,base))&&
		!regedit_get_value(&hive,path,name,&before)&&
		!registry_value_write(&hive,path,name,type,base,text)&&
		!regedit_get_value(&hive,path,name,&after))
		editable=before.type==after.type&&before.length==after.length&&
			(!before.length||!memcmp(before.data,after.data,before.length));
	free(text);
	regedit_data_free(&before),regedit_data_free(&after);
	regedit_close(&hive);
	return editable;
}
