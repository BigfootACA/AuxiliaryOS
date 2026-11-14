/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"
#include<ctype.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>

bcd_element*bcd_element_from_node(bcd_object*object,hive_node_h node){
	bcd_element*element;
	char*key,*end;
	unsigned long type;
	if(!object||!node)return errno=EINVAL,NULL;
	for(element=object->element_list;element;element=element->next)
		if(element->node==node)return element;
	if(!(key=hivex_node_name(object->store->hive,node)))return NULL;
	errno=0,type=strtoul(key,&end,16);
	if(errno||end==key||*end||type>UINT32_MAX||!type){free(key);errno=EINVAL;return NULL;}
	if(!(element=calloc(1,sizeof(*element)))){free(key);return NULL;}
	element->object=object,element->node=node,element->type=(uint32_t)type;
	element->class=(bcd_class)((element->type>>28)&0xf);
	element->format=(bcd_format)((element->type>>24)&0xf);
	element->subtype=element->type&0xffffff;
	snprintf(element->key,sizeof(element->key),"%lx",type);
	free(key);
	if(!(element->value=hivex_node_get_value(
		object->store->hive,node,"Element"
	)))goto fail;
	if(hivex_value_type(
		object->store->hive,element->value,
		&element->value_type,&element->value_length
	)<0)goto fail;
	element->next=object->element_list,object->element_list=element;
	return element;
	fail:
	free(element);
	return NULL;
}

int bcd_object_load_elements(bcd_object*object){
	hive_node_h*children;
	if(!object)return -(errno=EINVAL);
	if(object->elements_loaded)return 0;
	if(!(children=hivex_node_children(
		object->store->hive,object->elements
	)))return -1;
	for(size_t i=0;children[i];i++)
		if(!bcd_element_from_node(object,children[i])){free(children);return -1;}
	free(children);
	object->elements_loaded=true;
	return 0;
}

bcd_element**bcd_object_elements(bcd_object*object){
	size_t count=0;
	bcd_element**elements;
	if(!object)return errno=EINVAL,NULL;
	if(bcd_object_load_elements(object)<0)return NULL;
	for(bcd_element*element=object->element_list;element;element=element->next)
		count++;
	if(!(elements=calloc(count+1,sizeof(*elements))))return NULL;
	count=0;
	for(bcd_element*element=object->element_list;element;element=element->next)
		elements[count++]=element;
	return elements;
}

bcd_element*bcd_object_element_by_type(bcd_object*object,uint32_t type){
	if(!object)return errno=EINVAL,NULL;
	if(bcd_object_load_elements(object)<0)return NULL;
	for(bcd_element*element=object->element_list;element;element=element->next)
		if(element->type==type)return element;
	return errno=ENOENT,NULL;
}

bcd_element*bcd_object_element(bcd_object*object,const char*name){
	const bcd_element_type_entry*entry;
	char*end;
	unsigned long type;
	if(!object||!name)return errno=EINVAL,NULL;
	if((entry=bcd_element_type_for_object(object->type,name)))
		return bcd_object_element_by_type(object,entry->type);
	errno=0,type=strtoul(name,&end,16);
	if(errno||end==name||*end||type>UINT32_MAX||!type)
		return errno=ENOENT,NULL;
	return bcd_object_element_by_type(object,(uint32_t)type);
}

bool bcd_object_element_type_parse(bcd_object*object,const char*name,uint32_t*type){
	const bcd_element_type_entry*entry=object?
		bcd_element_type_for_object(object->type,name):NULL;
	if(!entry||!type)return false;
	*type=entry->type;
	return true;
}

bcd_element*bcd_object_create_element(bcd_object*object,uint32_t type){
	bcd_element*element;
	hive_node_h node;
	char key[16];
	uint8_t empty=0;
	bool dirty=object&&object->store->dirty;
	bool failed=object&&object->store->failed;
	if(!object||!object->store->write)return errno=EACCES,NULL;
	if(!type)return errno=EINVAL,NULL;
	if(bcd_object_load_elements(object)<0)return NULL;
	if((element=bcd_object_element_by_type(object,type)))return element;
	if(!(node=hivex_node_add_child(
		object->store->hive,object->elements,
		(snprintf(key,sizeof(key),"%x",type),key)
	))){object->store->failed=true;return NULL;}
	if(bcd_set_value(
		object->store,node,"Element",hive_t_REG_BINARY,&empty,0
	)<0)goto fail;
	element=bcd_element_from_node(object,node);
	if(!element)goto fail;
	object->store->dirty=true;
	return element;
	fail:
	{
		int saved=errno;
		if(hivex_node_delete_child(object->store->hive,node)<0)object->store->failed=true;
		else object->store->failed=failed;
		object->store->dirty=dirty,errno=saved;
	}
	return NULL;
}

static int object_set_value(
	bcd_object*object,uint32_t type,hive_type value_type,const void*data,size_t length
){
	bcd_element*element;
	bool dirty,failed;
	int result,saved;
	if(!object||!object->store->write)return -(errno=EACCES);
	if(!type||(length&&!data))return -(errno=EINVAL);
	element=bcd_object_element_by_type(object,type);
	if(element)return bcd_set_value(object->store,element->node,"Element",value_type,data,length);
	if(errno!=ENOENT)return -1;
	dirty=object->store->dirty;
	failed=object->store->failed;
	if(!(element=bcd_object_create_element(object,type)))return -1;
	result=bcd_set_value(object->store,element->node,"Element",value_type,data,length);
	saved=errno;
	if(result==0)return 0;
	if(bcd_object_delete_element(object,element)<0)object->store->failed=true;
	else object->store->failed=failed;
	object->store->dirty=dirty,errno=saved;
	return -1;
}

int bcd_object_set_string(bcd_object*object,uint32_t type,const char*text){
	uint16_t*data=NULL;
	size_t length=0;
	int result,saved;
	if(!object||!object->store->write)return -(errno=EACCES);
	if(bcd_utf8_to_utf16(text?text:"",&data,&length)<0)return -1;
	result=object_set_value(object,type,hive_t_REG_SZ,data,length);
	saved=errno,free(data),errno=saved;
	return result;
}

int bcd_object_set_device_text(bcd_object*object,uint32_t type,const char*text){
	bcd_device device;
	bcd_element*element;
	int result,saved;
	if(!object||!object->store->write)return -(errno=EACCES);
	if(((type>>24)&15)!=BCD_FORMAT_DEVICE)return -(errno=EINVAL);
	if(bcd_device_parse_text(text,&device)<0)return -1;
	element=bcd_object_element_by_type(object,type);
	if(element){
		bcd_device_clear(&device);
		return bcd_element_set_device_text(element,text);
	}
	if(errno!=ENOENT){bcd_device_clear(&device);return -1;}
	result=object_set_value(object,type,hive_t_REG_BINARY,
		device.payload?device.payload:device.raw,device.length);
	saved=errno,bcd_device_clear(&device),errno=saved;
	return result;
}

int bcd_object_delete_element(bcd_object*object,bcd_element*element){
	bcd_element**link;
	if(!object||!element||!object->store->write)return -(errno=EACCES);
	if(hivex_node_delete_child(object->store->hive,element->node)<0){
		object->store->failed=true;
		return -1;
	}
	for(link=&object->element_list;*link;link=&(*link)->next)
		if(*link==element){*link=element->next;break;}
	free(element);
	object->store->dirty=true;
	return 0;
}

const char*bcd_object_key(bcd_object*object){
	return object?object->key:NULL;
}

const bcd_guid*bcd_object_guid(bcd_object*object){
	return object?&object->guid:NULL;
}

const char*bcd_object_alias(bcd_object*object){
	return object?bcd_guid_name(&object->guid):NULL;
}

uint32_t bcd_object_type(bcd_object*object){
	return object?object->type:0;
}

const char*bcd_object_type_name(bcd_object*object){
	const bcd_object_type_entry*entry=object?bcd_object_type_find(object->type):NULL;
	return entry?entry->name:NULL;
}

char*bcd_object_description(bcd_object*object){
	bcd_element*element;
	if(!object)return errno=EINVAL,NULL;
	element=bcd_object_element_by_type(object,0x12000004);
	return element?bcd_element_string(element):NULL;
}

int bcd_object_set_description(bcd_object*object,const char*description){
	return bcd_object_set_string(object,0x12000004,description);
}

uint32_t bcd_element_type(bcd_element*element){
	return element?element->type:0;
}

const char*bcd_element_key(bcd_element*element){
	return element?element->key:NULL;
}

const char*bcd_element_name(bcd_element*element){
	const bcd_element_type_entry*entry=element?
		bcd_element_type_for_value(element->object->type,element->type):NULL;
	return entry?entry->name:NULL;
}

bcd_format bcd_element_format(bcd_element*element){
	return element?element->format:0;
}

bcd_class bcd_element_class(bcd_element*element){
	return element?element->class:0;
}

uint32_t bcd_element_subtype(bcd_element*element){
	return element?element->subtype:0;
}

void*bcd_element_data(bcd_element*element,size_t*length){
	char*data;
	if(!element)return errno=EINVAL,NULL;
	data=hivex_value_value(
		element->object->store->hive,element->value,NULL,length
	);
	return data;
}

char*bcd_element_string(bcd_element*element){
	if(!element)return errno=EINVAL,NULL;
	return hivex_value_string(element->object->store->hive,element->value);
}

char**bcd_element_strings(bcd_element*element){
	char**strings;
	size_t count=0;
	if(!element)return errno=EINVAL,NULL;
	strings=hivex_value_multiple_strings(
		element->object->store->hive,element->value
	);
	if(!strings)return NULL;
	while(strings[count])count++;
	while(count&&!strings[count-1][0])free(strings[--count]),strings[count]=NULL;
	return strings;
}

char*bcd_element_guid_list_text(bcd_element*element){
	char**strings;
	char*text,*output;
	size_t count=0,length=1;
	if(!element)return errno=EINVAL,NULL;
	if(!(strings=bcd_element_strings(element)))return NULL;
	while(strings[count]){
		bcd_guid guid;
		if(!bcd_guid_parse(strings[count++],&guid)){
			while(count)free(strings[--count]);
			free(strings),errno=EINVAL;
			return NULL;
		}
		length+=strlen(strings[count-1])+(count>1);
	}
	if(!(output=malloc(length)))goto fail;
	text=output;
	for(size_t index=0;index<count;index++){
		size_t size=strlen(strings[index]);
		if(index)*text++='\n';
		memcpy(text,strings[index],size),text+=size;
	}
	*text=0;
	for(size_t index=0;index<count;index++)free(strings[index]);
	free(strings);
	return output;
	fail:
	output=NULL;
	for(size_t index=0;index<count;index++)free(strings[index]);
	free(strings);
	return output;
}

uint64_t bcd_element_number(bcd_element*element,uint64_t fallback){
	uint64_t value=0;
	uint8_t*data;
	size_t length=0;
	if(!element)return fallback;
	if(element->value_type==hive_t_REG_DWORD)
		value=(uint32_t)hivex_value_dword(
			element->object->store->hive,element->value
		);
	else if(element->value_type==hive_t_REG_QWORD)
		value=(uint64_t)hivex_value_qword(
			element->object->store->hive,element->value
		);
	else if(element->value_type==hive_t_REG_DWORD_BIG_ENDIAN){
		uint32_t dword=(uint32_t)hivex_value_dword(
			element->object->store->hive,element->value
		);
		value=(uint32_t)__builtin_bswap32(dword);
	}else if(element->value_type==hive_t_REG_BINARY&&
		(data=bcd_element_data(element,&length))){
		for(size_t i=0;i<length&&i<8;i++)
			value|=(uint64_t)data[i]<<(i*8);
		free(data);
	}else return fallback;
	return value;
}

bool bcd_element_guid(bcd_element*element,bcd_guid*guid){
	char*text;
	bool result=false;
	if(!element||!guid)return false;
	if(!(text=bcd_element_string(element)))return false;
	if(text[0]=='{'&&strlen(text)==38)result=bcd_guid_parse(text,guid);
	free(text);
	return result;
}

bcd_device*bcd_element_device(bcd_element*element){
	bcd_device*device;
	void*data;
	size_t length;
	if(!element||element->value_type!=hive_t_REG_BINARY)return errno=EINVAL,NULL;
	if(!(data=bcd_element_data(element,&length)))return NULL;
	if(!(device=malloc(sizeof(*device)))){
		free(data);
		return NULL;
	}
	if(!bcd_device_parse(data,length,device)){
		free(data),free(device);
		return errno=EINVAL,NULL;
	}
	free(data);
	return device;
}

int bcd_element_set_binary(bcd_element*element,const void*data,size_t length){
	if(!element)return -(errno=EINVAL);
	return bcd_set_value(
		element->object->store,element->node,"Element",
		hive_t_REG_BINARY,data,length
	);
}

int bcd_element_set_string(bcd_element*element,const char*text){
	uint16_t*data=NULL;
	size_t length=0;
	int result,saved;
	if(!element)return -(errno=EINVAL);
	if(bcd_utf8_to_utf16(text?text:"",&data,&length)<0)return -1;
	result=bcd_set_value(
		element->object->store,element->node,"Element",
		hive_t_REG_SZ,data,length
	);
	saved=errno,free(data),errno=saved;
	return result;
}

static int encode_strings(
	const char*const*strings,size_t count,uint16_t**output,size_t*length
){
	uint16_t**parts=NULL;
	uint16_t*data=NULL;
	size_t*lengths=NULL,total=2,used=0;
	int result=-1,saved;
	if(count&&!strings)return -(errno=EINVAL);
	if(count&&(!(parts=calloc(count,sizeof(*parts)))||
		!(lengths=calloc(count,sizeof(*lengths)))))goto done;
	for(size_t i=0;i<count;i++){
		if(bcd_utf8_to_utf16(strings[i],&parts[i],&lengths[i])<0)goto done;
		total+=lengths[i];
	}
	if(!(data=malloc(total)))goto done;
	for(size_t i=0;i<count;i++){
		memcpy((uint8_t*)data+used,parts[i],lengths[i]);
		used+=lengths[i];
	}
	data[used/2]=0;
	*output=data,*length=total,data=NULL,result=0;
	done:
	saved=errno;
	if(parts)for(size_t i=0;i<count;i++)free(parts[i]);
	free(parts),free(lengths),free(data),errno=saved;
	return result;
}

int bcd_element_set_strings(
	bcd_element*element,const char*const*strings,size_t count
){
	uint16_t*data=NULL;
	size_t length=0;
	int result,saved;
	if(!element)return -(errno=EINVAL);
	if(encode_strings(strings,count,&data,&length)<0)return -1;
	result=bcd_set_value(element->object->store,element->node,"Element",hive_t_REG_MULTI_SZ,data,length);
	saved=errno,free(data),errno=saved;
	return result;
}

int bcd_object_set_strings(
	bcd_object*object,uint32_t type,const char*const*strings,size_t count
){
	uint16_t*data=NULL;
	size_t length=0;
	int result,saved;
	if(!object||!object->store->write)return -(errno=EACCES);
	if(encode_strings(strings,count,&data,&length)<0)return -1;
	result=object_set_value(object,type,hive_t_REG_MULTI_SZ,data,length);
	saved=errno,free(data),errno=saved;
	return result;
}

int bcd_element_set_number(bcd_element*element,uint64_t value){
	uint8_t data[8]={0};
	hive_type type=hive_t_REG_BINARY;
	size_t length=8;
	if(!element)return -(errno=EINVAL);
	if(element->format==BCD_FORMAT_BOOLEAN)length=1;
	for(size_t i=0;i<length;i++)data[i]=(uint8_t)(value>>(i*8));
	return bcd_set_value(
		element->object->store,element->node,"Element",type,data,length
	);
}

int bcd_element_set_guid(bcd_element*element,const bcd_guid*guid){
	char text[40];
	if(!element||!guid)return -(errno=EINVAL);
	if(!bcd_guid_format(guid,text,sizeof(text)))return -1;
	return bcd_element_set_string(element,text);
}

static int encode_guids(
	const bcd_guid*guids,size_t count,uint16_t**data,size_t*length
){
	char**strings;
	int result,saved;
	if(count&&!guids)return -(errno=EINVAL);
	if(!(strings=calloc(count+1,sizeof(*strings))))return -1;
	for(size_t i=0;i<count;i++){
		char text[40];
		bcd_guid_format(&guids[i],text,sizeof(text));
		if(!(strings[i]=strdup(text))){result=-1;goto done;}
	}
	result=encode_strings((const char*const*)strings,count,data,length);
	done:
	saved=errno;
	for(size_t i=0;i<count;i++)free(strings[i]);
	free(strings),errno=saved;
	return result;
}

int bcd_element_set_guid_list(bcd_element*element,const bcd_guid*guids,size_t count){
	uint16_t*data=NULL;
	size_t length=0;
	int result,saved;
	if(!element)return -(errno=EINVAL);
	if(encode_guids(guids,count,&data,&length)<0)return -1;
	result=bcd_set_value(element->object->store,element->node,"Element",hive_t_REG_MULTI_SZ,data,length);
	saved=errno,free(data),errno=saved;
	return result;
}

int bcd_object_set_guid_list(bcd_object*object,uint32_t type,const bcd_guid*guids,size_t count){
	uint16_t*data=NULL;
	size_t length=0;
	int result,saved;
	if(!object||!object->store->write)return -(errno=EACCES);
	if(encode_guids(guids,count,&data,&length)<0)return -1;
	result=object_set_value(object,type,hive_t_REG_MULTI_SZ,data,length);
	saved=errno,free(data),errno=saved;
	return result;
}

int bcd_object_set_guid_list_text(
	bcd_object*object,uint32_t type,const char*text
){
	bcd_guid*guids=NULL;
	size_t count=0;
	int result=-1,saved;
	if(!object||!text)return -(errno=EINVAL);
	while(*text){
		bcd_guid guid;
		bcd_guid*next;
		const char*start;
		char*token;
		while(*text&&(isspace((unsigned char)*text)||*text==','))text++;
		if(!*text)break;
		start=text;
		while(*text&&!isspace((unsigned char)*text)&&*text!=',')text++;
		if(!(token=strndup(start,(size_t)(text-start))))goto done;
		bool valid=bcd_guid_parse(token,&guid);
		free(token);
		if(!valid){errno=EINVAL;goto done;}
		if(!(next=realloc(guids,(count+1)*sizeof(*next))))goto done;
		guids=next,guids[count++]=guid;
	}
	result=bcd_object_set_guid_list(object,type,guids,count);
	done:
	saved=errno,free(guids),errno=saved;
	return result;
}

bool bcd_object_boolean(bcd_object*object,uint32_t type,bool fallback){
	bcd_element*element;
	bool value;
	int saved=errno;
	if(!(element=bcd_object_element_by_type(object,type)))value=fallback;
	else value=bcd_element_number(element,fallback)!=0;
	errno=saved;
	return value;
}

int bcd_object_set_boolean(bcd_object*object,uint32_t type,bool value){
	bcd_element*element;
	if(!object||!object->store->write)return -(errno=EACCES);
	if(!(element=bcd_object_element_by_type(object,type))&&
		!(element=bcd_object_create_element(object,type)))return -1;
	return bcd_element_set_number(element,value?1:0);
}

int bcd_element_set_device(bcd_element*element,const bcd_device*device){
	if(!element||!device)return -(errno=EINVAL);
	return bcd_element_set_binary(element,device->payload?device->payload:device->raw,
		device->length);
}
