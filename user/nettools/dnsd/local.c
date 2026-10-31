/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"dnsd.h"

static uint16_t type_value(const char*text){
	if(!text)return 0;
	if(!strcasecmp(text,"A"))return DNS_TYPE_A;
	if(!strcasecmp(text,"AAAA"))return DNS_TYPE_AAAA;
	if(!strcasecmp(text,"CNAME"))return DNS_TYPE_CNAME;
	if(!strcasecmp(text,"PTR"))return DNS_TYPE_PTR;
	if(!strcasecmp(text,"SRV"))return DNS_TYPE_SRV;
	if(!strcasecmp(text,"TXT"))return DNS_TYPE_TXT;
	return 0;
}

static bool valid_name_text(const char*text){
	uint8_t encoded[256];
	size_t length=0;
	if(!text||!*text)return false;
	return dns_wire_encode_name(text,encoded,sizeof(encoded),&length)==0&&
		length>1;
}

static bool reverse_in_link(const dnsd_link*link,const char*name){
	unsigned bytes[4];
	char tail[16];
	uint32_t address;
	if(!link||!name||sscanf(name,"%u.%u.%u.%u.%15s",&bytes[0],&bytes[1],
	   &bytes[2],&bytes[3],tail)!=5||strcmp(tail,"in-addr.arpa"))return false;
	for(size_t i=0;i<4;i++)if(bytes[i]>255)return false;
	address=(bytes[3]<<24)|(bytes[2]<<16)|(bytes[1]<<8)|bytes[0];
	for(size_t i=0;i<ARRAY_SIZE(link->subnets);i++)
		if(link->subnets[i].prefix&&address>=link->subnets[i].network&&
		   address<=link->subnets[i].broadcast)return true;
	return false;
}

static bool local_record_allowed(dnsd*d,const char*name,uint16_t type,
	const char*link_id,const char*source){
	dnsd_link*link=NULL;
	if(!source||strcmp(source,"dhcp"))return true;
	for(size_t i=0;link_id&&i<d->nlinks;i++)
		if(!strcmp(d->links[i].id,link_id))link=&d->links[i];
	if(!link)return false;
	if(type==DNS_TYPE_PTR)return reverse_in_link(link,name);
	for(size_t i=0;i<link->nlocal_domains;i++){
		size_t score;
		if(dnsd_domain_match(name,link->local_domains[i],&score))return true;
	}
	return false;
}

int dnsd_local_add_json(dnsd*d,const cJSON*record,const char*source,
	const char*link,uint64_t valid_until){
	const char*name=net_json_string(record,"name",NULL);
	const char*type=net_json_string(record,"type",NULL);
	const cJSON*data=cJSON_GetObjectItemCaseSensitive(record,"data");
	cJSON*copy,*item;
	uint16_t value;
	if(!d->local||!valid_name_text(name)||!type||!(value=type_value(type))||
	   !cJSON_IsObject(data))return EINVAL;
	if((copy=cJSON_Duplicate(record,1))==NULL)return ENOMEM;
	item=copy;
	if(!cJSON_AddStringToObject(item,"source",source?:"static")||
	   (link&&!cJSON_AddStringToObject(item,"link",link))||
	   (valid_until&&!cJSON_AddNumberToObject(item,"valid_until_ms",
		(double)valid_until))){}
	cJSON_AddItemToArray(d->local,copy);
	return 0;
}

int dnsd_local_rebuild(dnsd*d){
	cJSON*merged=cJSON_CreateArray();
	if(!merged)return ENOMEM;
	if(cJSON_IsArray(d->static_records))
		for(const cJSON*item=d->static_records->child;item;item=item->next)
			cJSON_AddItemToArray(merged,cJSON_Duplicate(item,1));
	cJSON_Delete(d->local);
	d->local=merged;
	return 0;
}

int dnsd_local_set(dnsd*d,ipcbus_view records,uint64_t now){
	cJSON*array=NULL;
	cJSON*merged=NULL;
	if(net_bus_to_json(records,&array))return EINVAL;
	if(!cJSON_IsArray(array)){
		cJSON_Delete(array);
		return EINVAL;
	}
	if(!(merged=cJSON_CreateArray())){
		cJSON_Delete(array);
		return ENOMEM;
	}
	if(cJSON_IsArray(d->static_records))
		for(const cJSON*item=d->static_records->child;item;item=item->next)
			cJSON_AddItemToArray(merged,cJSON_Duplicate(item,1));
	for(const cJSON*item=array->child;item;item=item->next){
		const cJSON*record=cJSON_GetObjectItemCaseSensitive(item,"record");
		const char*source=net_json_string(item,"source","dhcp");
		const char*link=net_json_string(item,"link",NULL);
		int64_t until=net_json_i64(item,"valid_until_ms",0,0,INT64_MAX);
		cJSON*copy=cJSON_Duplicate(record?record:item,1);
		if(!copy)continue;
		const char*name=net_json_string(copy,"name",NULL);
		const char*type=net_json_string(copy,"type",NULL);
		const cJSON*data=cJSON_GetObjectItemCaseSensitive(copy,"data");
		if(!valid_name_text(name)||!type_value(type)||
		   !cJSON_IsObject(data)){
			cJSON_Delete(copy);
			continue;
		}
		if(!local_record_allowed(d,name,(uint16_t)type_value(type),link,
		   source)){
			cJSON_Delete(copy);
			continue;
		}
		if(!cJSON_GetObjectItemCaseSensitive(copy,"source"))
			cJSON_AddStringToObject(copy,"source",source);
		if(link)cJSON_AddStringToObject(copy,"link",link);
		if(until)cJSON_AddNumberToObject(copy,"valid_until_ms",(double)until);
		cJSON_AddItemToArray(merged,copy);
	}
	cJSON_Delete(d->local);
	d->local=merged;
	cJSON_Delete(array);
	(void)now;
	return 0;
}

int dnsd_local_static_set(dnsd*d,ipcbus_view records){
	cJSON*array=NULL;
	if(net_bus_to_json(records,&array))return EINVAL;
	if(!cJSON_IsArray(array)){
		cJSON_Delete(array);
		return EINVAL;
	}
	for(const cJSON*item=array->child;item;item=item->next){
		const char*name=net_json_string(item,"name",NULL);
		const char*type=net_json_string(item,"type",NULL);
		if(!valid_name_text(name)||!type_value(type)||
		   !cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(item,"data"))){
			cJSON_Delete(array);
			return EINVAL;
		}
	}
	cJSON_Delete(d->static_records);
	d->static_records=array;
	return dnsd_local_rebuild(d);
}

int dnsd_hosts_load(dnsd*d,const char*path){
	char*buffer=malloc(DNSD_HOSTS_LIMIT+1);
	size_t length=0;
	cJSON*array;
	char*line,*save=NULL;
	if(!buffer)return ENOMEM;
	if(net_read_regular(path,buffer,DNSD_HOSTS_LIMIT,&length)<0){
		int r=errno;
		free(buffer);
		if(r==ENOENT)return 0;
		return r;
	}
	buffer[length]=0;
	if(!(array=cJSON_CreateArray())){
		free(buffer);
		return ENOMEM;
	}
	for(line=strtok_r(buffer,"\n",&save);line;line=strtok_r(NULL,"\n",&save)){
		char*comment=strchr(line,'#'),*token,*cursor=line;
		char address[INET6_ADDRSTRLEN];
		uint8_t bytes[16];
		bool v4;
		if(comment)*comment=0;
		while(*cursor==' '||*cursor=='\t')cursor++;
		if(!*cursor)continue;
		token=cursor;
		while(*cursor&&*cursor!=' '&&*cursor!='\t')cursor++;
		if(*cursor)*cursor++=0;
		if(strlen(token)>=sizeof(address))continue;
		strlcpy(address,token,sizeof(address));
		if(inet_pton(AF_INET,address,bytes)==1)v4=true;
		else if(inet_pton(AF_INET6,address,bytes)==1)v4=false;
		else continue;
		for(;;){
			cJSON*item=NULL,*data=NULL;
			while(*cursor==' '||*cursor=='\t')cursor++;
			if(!*cursor)break;
			token=cursor;
			while(*cursor&&*cursor!=' '&&*cursor!='\t')cursor++;
			if(*cursor)*cursor++=0;
			if(strlen(token)>253||!*token)continue;
			if(!(item=cJSON_CreateObject())||!(data=cJSON_CreateObject())){
				cJSON_Delete(item);cJSON_Delete(data);
				continue;
			}
			cJSON_AddStringToObject(item,"name",token);
			cJSON_AddStringToObject(item,"type",v4?"A":"AAAA");
			cJSON_AddNumberToObject(item,"ttl",0);
			cJSON_AddStringToObject(item,"source","hosts");
			cJSON_AddStringToObject(data,"address",address);
			cJSON_AddItemToObject(item,"data",data);
			cJSON_AddItemToArray(array,item);
		}
	}
	cJSON_Delete(d->hosts);
	d->hosts=array;
	free(buffer);
	return 0;
}

static bool local_expired(const cJSON*item,uint64_t now){
	int64_t until=net_json_i64(item,"valid_until_ms",0,0,INT64_MAX);
	return until&&(uint64_t)until<=now;
}

static bool matches(const cJSON*item,const char*name,uint16_t type,
	dns_local_record*out,uint64_t now){
	const char*item_name=net_json_string(item,"name",NULL);
	const char*item_type=net_json_string(item,"type",NULL);
	const cJSON*data=cJSON_GetObjectItemCaseSensitive(item,"data");
	if(!item_name||!dns_wire_name_equal(item_name,name)||
	   type_value(item_type)!=type||!cJSON_IsObject(data)||
	   local_expired(item,now))return false;
	out->name=item_name;
	out->type=type;
	out->class_=DNS_CLASS_IN;
	out->ttl=(uint32_t)net_json_i64(item,"ttl",0,0,UINT32_MAX);
	out->data=data;
	out->source=net_json_string(item,"source","static");
	out->link=net_json_string(item,"link",NULL);
	out->valid_until_ms=(uint64_t)net_json_i64(item,"valid_until_ms",0,0,
		INT64_MAX);
	return true;
}

static void local_pass(dnsd*d,const char*name,uint16_t type,
	dns_local_record*records,size_t capacity,size_t*used,bool static_only,
	uint64_t now){
	if(!cJSON_IsArray(d->local))return;
	for(const cJSON*item=d->local->child;item&&*used<capacity;
	   item=item->next){
		dns_local_record record;
		bool is_static=!strcmp(net_json_string(item,"source","static"),
			"static");
		if(is_static!=static_only)continue;
		if(matches(item,name,type,&record,now))records[(*used)++]=record;
	}
}

int dnsd_local_lookup(dnsd*d,const char*name,uint16_t type,
	dns_local_record*records,size_t capacity,size_t*count,bool*zone,
	uint64_t now){
	size_t used=0;
	if(!d||!name||!records||!count)return EINVAL;
	*zone=false;
	for(size_t i=0;i<d->nlinks;i++)
		for(size_t j=0;j<d->links[i].nlocal_domains;j++){
			size_t score;
			if(dnsd_domain_match(name,d->links[i].local_domains[j],&score))
				*zone=true;
		}
	local_pass(d,name,type,records,capacity,&used,true,now);
	if(cJSON_IsArray(d->hosts))for(const cJSON*item=d->hosts->child;item;
	   item=item->next){
		dns_local_record record;
		if(used>=capacity)break;
		if(matches(item,name,type,&record,now)){
			records[used++]=record;
		}
	}
	local_pass(d,name,type,records,capacity,&used,false,now);
	*count=used;
	return used?0:ENOENT;
}
