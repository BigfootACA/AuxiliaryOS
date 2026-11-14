/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<math.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"network.h"

static const char*const error_names[]={
	[EINVAL]="InvalidArguments",[EACCES]="AccessDenied",
	[ENOENT]="NotFound",[ESTALE]="Stale",[EEXIST]="Conflict",
	[EBUSY]="Busy",[ETIMEDOUT]="Timeout",[EOPNOTSUPP]="NotSupported",
	[ENODEV]="Unavailable",[EAGAIN]="Unavailable",
};

const char*net_error_name(int error){
	if(error<0)error=-error;
	if(error>=0&&(size_t)error<ARRAY_SIZE(error_names)&&error_names[error])
		return error_names[error];
	return "Failed";
}

bool net_ipv4_unicast(uint32_t address){
	return address&&address!=UINT32_MAX&&(address>>24)!=0&&
		(address>>24)!=127&&(address>>28)<0xeU;
}

bool net_ipv4_usable(uint32_t address,unsigned prefix){
	uint32_t mask,network,broadcast;
	if(prefix<1||prefix>32||!net_ipv4_unicast(address))return false;
	mask=prefix==32?UINT32_MAX:UINT32_MAX<<(32-prefix);
	network=address&mask;
	broadcast=network|~mask;
	/* RFC 3021 point-to-point prefixes use both host addresses. */
	if(prefix>=31)return true;
	return address!=network&&address!=broadcast;
}

int net_parse_hardware(const char*text,uint8_t*mac,size_t capacity){
	unsigned values[6];
	char tail;
	if(!text||!mac||capacity<6||
	   sscanf(text,"%2x:%2x:%2x:%2x:%2x:%2x%c",&values[0],&values[1],
		&values[2],&values[3],&values[4],&values[5],&tail)!=6)
		return EINVAL;
	for(size_t i=0;i<6;i++){
		if(values[i]>255)return EINVAL;
		mac[i]=(uint8_t)values[i];
	}
	return 0;
}

int net_format_mac(const uint8_t*mac,size_t length,char*text,size_t size){
	int n;
	if(!mac||!text||length!=6)return EINVAL;
	n=snprintf(text,size,"%02x:%02x:%02x:%02x:%02x:%02x",mac[0],mac[1],
		mac[2],mac[3],mac[4],mac[5]);
	return n<0||(size_t)n>=size?ENOSPC:0;
}

int net_hex_decode(const char*text,uint8_t*out,size_t capacity,size_t*length){
	size_t used=0,size;
	if(length)*length=0;
	if(!text)return EINVAL;
	size=strlen(text);
	if(size&1U)return EINVAL;
	if(size/2>capacity)return E2BIG;
	for(size_t i=0;i<size;i+=2){
		unsigned char high=(unsigned char)text[i];
		unsigned char low=(unsigned char)text[i+1];
		if(high>='0'&&high<='9')high=(unsigned char)(high-'0');
		else if(high>='a'&&high<='f')high=(unsigned char)(high-'a'+10);
		else if(high>='A'&&high<='F')high=(unsigned char)(high-'A'+10);
		else return EINVAL;
		if(low>='0'&&low<='9')low=(unsigned char)(low-'0');
		else if(low>='a'&&low<='f')low=(unsigned char)(low-'a'+10);
		else if(low>='A'&&low<='F')low=(unsigned char)(low-'A'+10);
		else return EINVAL;
		if(out)out[used]=(uint8_t)((high<<4)|low);
		used++;
	}
	if(length)*length=used;
	return 0;
}

char*net_hex_encode(const void*data,size_t length){
	static const char digits[]="0123456789abcdef";
	const uint8_t*bytes=data;
	char*text;
	if(length&&!data)return NULL;
	if(!(text=malloc(length*2+1)))return NULL;
	for(size_t i=0;i<length;i++){
		text[i*2]=digits[bytes[i]>>4];
		text[i*2+1]=digits[bytes[i]&15];
	}
	text[length*2]=0;
	return text;
}

bool net_view_key_allowed(ipcbus_view view,const char*const*keys,size_t count){
	for(size_t i=0;i<ipcbus_view_count(view);i++){
		const char*key=ipcbus_view_key_at(view,i,NULL);
		size_t k;
		if(!key)return false;
		for(k=0;k<count;k++)if(!strcmp(key,keys[k]))break;
		if(k==count)return false;
	}
	return true;
}

bool net_string_array(ipcbus_view view,netd_strings*out){
	if(!out)return false;
	memset(out,0,sizeof(*out));
	if(!view.at)return true;
	if(ipcbus_view_type(view)!=IPCBUS_TYPE_ARRAY)return false;
	if(!ipcbus_view_count(view))return true;
	out->items=calloc(ipcbus_view_count(view),sizeof(*out->items));
	if(!out->items)return false;
	for(size_t i=0;i<ipcbus_view_count(view);i++){
		const char*text=ipcbus_view_string(ipcbus_view_at(view,i),NULL);
		if(!text||!(out->items[i]=strdup(text))){
			net_strings_free(out);
			errno=EINVAL;
			return false;
		}
		out->count++;
	}
	return true;
}

void net_strings_free(netd_strings*strings){
	if(!strings)return;
	for(size_t i=0;i<strings->count;i++)free(strings->items[i]);
	free(strings->items);
	memset(strings,0,sizeof(*strings));
}

int net_json_write(ipcbus_writer*w,const cJSON*value){
	if(!value)return ipcbus_write_null(w);
	if(cJSON_IsObject(value)){
		ipcbus_write_map_begin(w);
		for(const cJSON*item=value->child;item;item=item->next){
			ipcbus_write_key(w,item->string?: "");
			if(net_json_write(w,item)<0)return -1;
		}
		ipcbus_write_map_end(w);
	}else if(cJSON_IsArray(value)){
		ipcbus_write_array_begin(w);
		for(const cJSON*item=value->child;item;item=item->next)
			if(net_json_write(w,item)<0)return -1;
		ipcbus_write_array_end(w);
	}else if(cJSON_IsString(value))ipcbus_write_string(w,value->valuestring);
	else if(cJSON_IsBool(value))ipcbus_write_bool(w,cJSON_IsTrue(value));
	else if(cJSON_IsNumber(value))ipcbus_write_int(w,(int64_t)value->valuedouble);
	else ipcbus_write_null(w);
	return 0;
}

int net_json_to_bus(const cJSON*value,ipcbus_value**out){
	ipcbus_writer w;
	ipcbus_view root;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	ipcbus_writer_init(&w,NULL,0);
	if((r=net_json_write(&w,value))<0)goto done;
	{
		const void*data;
		size_t length;
		if((r=ipcbus_writer_finish(&w,&data,&length))!=0){r=-r;goto done;}
		root=ipcbus_view_root(data,length,NULL);
		if(!(*out=ipcbus_value_from_view(root)))r=-ENOMEM;
	}
done:
	ipcbus_writer_fini(&w);
	return r<0?-r:0;
}

static cJSON*view_to_json(ipcbus_view value,unsigned depth){
	cJSON*json=NULL;
	if(depth>32)return NULL;
	switch(ipcbus_view_type(value)){
	case IPCBUS_TYPE_NULL:return cJSON_CreateNull();
	case IPCBUS_TYPE_BOOL:{
		bool b;
		return ipcbus_view_bool(value,&b)?cJSON_CreateBool(b):NULL;
	}
	case IPCBUS_TYPE_INTEGER:{
		int64_t i;
		return ipcbus_view_int(value,&i)?cJSON_CreateNumber((double)i):NULL;
	}
	case IPCBUS_TYPE_NUMBER:{
		double d;
		return ipcbus_view_number(value,&d)?cJSON_CreateNumber(d):NULL;
	}
	case IPCBUS_TYPE_STRING:{
		const char*s=ipcbus_view_string(value,NULL);
		return s?cJSON_CreateString(s):NULL;
	}
	case IPCBUS_TYPE_BLOB:{
		const void*data;
		size_t length;
		char*hex;
		if(!(data=ipcbus_view_blob(value,&length))||length>(SIZE_MAX-1)/2)return NULL;
		if(!(hex=malloc(length*2+1)))return NULL;
		for(size_t i=0;i<length;i++)sprintf(hex+i*2,"%02x",((const uint8_t*)data)[i]);
		hex[length*2]=0;
		json=cJSON_CreateString(hex);
		free(hex);
		return json;
	}
	case IPCBUS_TYPE_ARRAY:
		json=cJSON_CreateArray();
		if(!json)return NULL;
		for(size_t i=0;i<ipcbus_view_count(value);i++){
			cJSON*item=view_to_json(ipcbus_view_at(value,i),depth+1);
			if(!item||!cJSON_AddItemToArray(json,item)){
				cJSON_Delete(item);
				cJSON_Delete(json);
				return NULL;
			}
		}
		return json;
	case IPCBUS_TYPE_MAP:
		json=cJSON_CreateObject();
		if(!json)return NULL;
		for(size_t i=0;i<ipcbus_view_count(value);i++){
			const char*key=ipcbus_view_key_at(value,i,NULL);
			cJSON*item=view_to_json(ipcbus_view_at(value,i),depth+1);
			if(!key||!item||!cJSON_AddItemToObject(json,key,item)){
				cJSON_Delete(item);
				cJSON_Delete(json);
				return NULL;
			}
		}
		return json;
	default:return NULL;
	}
}

int net_bus_to_json(ipcbus_view value,cJSON**out){
	if(!out)return EINVAL;
	*out=NULL;
	if(!(*out=view_to_json(value,0)))return ENOMEM;
	return 0;
}

const char*net_json_string(const cJSON*object,const char*key,
	const char*fallback){
	const cJSON*item=cJSON_GetObjectItemCaseSensitive(object,key);
	return cJSON_IsString(item)?item->valuestring:fallback;
}

int net_json_int(const cJSON*object,const char*key,int fallback,int min,
	int max){
	const cJSON*item=cJSON_GetObjectItemCaseSensitive(object,key);
	double number;
	if(!cJSON_IsNumber(item))return fallback;
	number=item->valuedouble;
	if(!isfinite(number)||number<(double)min||number>(double)max||
	   number!=(double)(int)number)return fallback;
	return (int)number;
}

int64_t net_json_i64(const cJSON*object,const char*key,int64_t fallback,
	int64_t min,int64_t max){
	const cJSON*item=cJSON_GetObjectItemCaseSensitive(object,key);
	double number;
	int64_t value;
	if(!cJSON_IsNumber(item))return fallback;
	number=item->valuedouble;
	if(!isfinite(number)||number<(double)min||number>(double)max)
		return fallback;
	/* INT64_MAX rounds to 2^63, which cannot be converted to int64_t. */
	if(number < -0x1p63||number >= 0x1p63)return fallback;
	value=(int64_t)number;
	if((double)value!=number||value<min||value>max)return fallback;
	return value;
}

bool net_json_bool(const cJSON*object,const char*key,bool fallback){
	const cJSON*item=cJSON_GetObjectItemCaseSensitive(object,key);
	return cJSON_IsBool(item)?cJSON_IsTrue(item):fallback;
}

cJSON*net_json_load(const char*text,size_t length){
	if(!text||!length||length>256U*1024U){errno=EINVAL;return NULL;}
	cJSON*root=cJSON_ParseWithLength(text,length);
	if(!root)errno=EINVAL;
	return root;
}

char*net_json_print(const cJSON*value,size_t*length){
	char*text=cJSON_PrintUnformatted(value);
	if(!text)return NULL;
	if(length)*length=strlen(text);
	return text;
}

static int result_status(ipcbus_result*result){
	if(result->status<0)return -result->status;
	if(result->flags&IPCBUS_MSGF_ERROR)return EIO;
	return 0;
}

int net_bus_call(int bus,const char*path,const char*name,
	const ipcbus_value*args,ipcbus_value**result){
	ipcbus_result answer={0};
	int r;
	if(ipcbus_call_method(bus,path,name,args,&answer)<0)return errno;
	r=result_status(&answer);
	if(!r&&result){
		if(!(*result=ipcbus_value_from_view(answer.value)))r=ENOMEM;
	}
	ipcbus_result_release(bus,&answer);
	return r;
}

int net_bus_call_writer(int bus,const char*path,const char*name,
	ipcbus_writer*w,ipcbus_value**result){
	ipcbus_result answer={0};
	int r;
	if(ipcbus_call_method_writer(bus,path,name,w,&answer)<0)return errno;
	r=result_status(&answer);
	if(!r&&result){
		if(!(*result=ipcbus_value_from_view(answer.value)))r=ENOMEM;
	}
	ipcbus_result_release(bus,&answer);
	return r;
}

int net_bus_publish(int channel,const cJSON*value){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=net_json_write(&w,value);
	if(!r)r=ipcbus_send_channel_writer(channel,&w);
	ipcbus_writer_fini(&w);
	return r<0?errno:0;
}

int net_bus_chmod(int handle,mode_t mode){
	if(handle<0)return EINVAL;
	return ipcbus_chmod(handle,mode);
}

int net_bus_property(int bus,const char*path,const char*name,
	const cJSON*value){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=net_json_write(&w,value);
	if(!r)r=ipcbus_create_property_writer(bus,path,name,
		IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	if(r>=0&&ipcbus_chmod(r,0444)<0)r=-1;
	return r;
}

int net_bus_property_writer(int bus,const char*path,const char*name,
	ipcbus_writer*w){
	int r=ipcbus_create_property_writer(bus,path,name,IPCBUS_PROP_READONLY,
		w,NULL,NULL);
	if(r>=0&&ipcbus_chmod(r,0444)<0)r=-1;
	return r;
}
