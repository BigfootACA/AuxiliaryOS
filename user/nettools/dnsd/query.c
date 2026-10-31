/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include"dnsd.h"

static const char*type_name(uint16_t type){
	switch(type){
		case DNS_TYPE_A:return "A";
		case DNS_TYPE_AAAA:return "AAAA";
		case DNS_TYPE_CNAME:return "CNAME";
		case DNS_TYPE_PTR:return "PTR";
		case DNS_TYPE_SRV:return "SRV";
		case DNS_TYPE_TXT:return "TXT";
		case DNS_TYPE_SOA:return "SOA";
		default:return NULL;
	}
}

static uint16_t read_u16(const uint8_t*data){
	return (uint16_t)((uint16_t)data[0]<<8|data[1]);
}

static void write_u16(uint8_t*data,uint16_t value){
	data[0]=(uint8_t)(value>>8);data[1]=(uint8_t)value;
}

static uint16_t random_id(void){
	uint16_t id;
	if(getrandom(&id,sizeof(id),GRND_NONBLOCK)!=(ssize_t)sizeof(id))
		id=(uint16_t)net_now_ms();
	return id;
}

static int inflight_acquire(dnsd*d,uid_t uid){
	unsigned limit=uid==0?DNSD_MAX_INFLIGHT_ROOT:DNSD_MAX_INFLIGHT_UID;
	dnsd_uid_inflight*entry=NULL;
	if(d->inflight>=DNSD_MAX_INFLIGHT)return EAGAIN;
	for(size_t i=0;i<d->nuid_inflight;i++)
		if(d->uid_inflight[i].used&&d->uid_inflight[i].uid==uid){
			entry=&d->uid_inflight[i];
			break;
		}
	if(!entry&&d->nuid_inflight<ARRAY_SIZE(d->uid_inflight)){
		entry=&d->uid_inflight[d->nuid_inflight++];
		entry->used=true;
		entry->uid=uid;
		entry->count=0;
	}
	if(!entry||entry->count>=limit)return EAGAIN;
	entry->count++;
	d->inflight++;
	return 0;
}

static void inflight_release(dnsd*d,uid_t uid){
	for(size_t i=0;i<d->nuid_inflight;i++){
		dnsd_uid_inflight*entry=&d->uid_inflight[i];
		if(!entry->used||entry->uid!=uid||!entry->count)continue;
		entry->count--;
		if(d->inflight)d->inflight--;
		if(!entry->count){
			entry->used=false;
			if(i+1==d->nuid_inflight)d->nuid_inflight--;
		}
		return;
	}
}

static dnsd_link*find_link(dnsd*d,const char*id){
	if(!id)return NULL;
	for(size_t i=0;i<d->nlinks;i++)
		if(!strcmp(d->links[i].id,id))return &d->links[i];
	return NULL;
}

static bool local_exists(dnsd*d,const char*name,uint64_t now){
	static const uint16_t types[]={
		DNS_TYPE_A,DNS_TYPE_AAAA,DNS_TYPE_CNAME,DNS_TYPE_PTR,
		DNS_TYPE_SRV,DNS_TYPE_TXT,DNS_TYPE_SOA,
	};
	dns_local_record records[16];
	bool zone;
	for(size_t i=0;i<ARRAY_SIZE(types);i++){
		size_t count=0;
		if(!dnsd_local_lookup(d,name,types[i],records,
		   ARRAY_SIZE(records),&count,&zone,now)&&count)return true;
	}
	return false;
}

static int make_query(const dns_question*question,uint8_t*out,size_t capacity,
	size_t*length){
	return dns_wire_query(question->name,question->type,question->class_,
		question->id,out,capacity,length);
}

static int local_answer(dnsd*d,const dns_question*question,bool zone,
	uint8_t*out,size_t capacity,size_t*length,uint32_t*ttl,char*source,
	size_t source_size,uint64_t now){
	uint8_t query[512];
	dns_local_record*records=NULL;
	size_t query_length=0,count=0;
	bool matched_zone;
	int r;
	if((r=make_query(question,query,sizeof(query),&query_length)))return r;
	if(!(records=malloc(128*sizeof(*records))))return ENOMEM;
	count=0;
	if(!dnsd_local_lookup(d,question->name,question->type,records,
	   128,&count,&matched_zone,now)&&count){
		*ttl=UINT32_MAX;
		for(size_t i=0;i<count;i++)*ttl=MIN(*ttl,records[i].ttl);
		strlcpy(source,records[0].source?:"static",source_size);
		r=dns_wire_answer(query,query_length,records,count,0,out,
			capacity,length);
		free(records);
		return r;
	}
	free(records);
	zone|=matched_zone;
	if(!zone)return ENOENT;
	r=local_exists(d,question->name,now)?0:3;
	*ttl=0;
	strlcpy(source,"local",source_size);
	return dns_wire_answer(query,query_length,NULL,0,(uint8_t)r,out,capacity,
		length);
}

int dnsd_query_packet(dnsd*d,const dns_question*question,const char*link_id,
	uid_t uid,uint8_t*out,size_t capacity,size_t*length,uint32_t*ttl,
	char*source,size_t source_size){
	uint8_t query[512];
	dnsd_link*link;
	size_t query_length=0;
	uint64_t now=net_now_ms();
	int r;
	if(!d||!question||!out||!length||!ttl)return EINVAL;
	if((r=inflight_acquire(d,uid)))return r;
	if(!question->name[0]||question->class_!=DNS_CLASS_IN||
	   !question->type){
		r=EINVAL;
		goto done;
	}
	r=local_answer(d,question,false,out,capacity,length,ttl,source,
		source_size,now);
	if(!r)goto done;
	if(r!=ENOENT)goto done;
	if(link_id){
		if(!(link=find_link(d,link_id))){r=ENOENT;goto done;}
	}else link=dnsd_select_link(d,question->name);
	if((r=make_query(question,query,sizeof(query),&query_length)))goto done;
	if(!link){
		*ttl=0;
		strlcpy(source,"local",source_size);
		r=dns_wire_answer(query,query_length,NULL,0,3,out,capacity,length);
		goto done;
	}
	if(dnsd_cache_lookup(d,question->name,question->type,question->class_,
	   link->scope,d->generation,out,capacity,length)==0){
		write_u16(out,question->id);
		{
			bool negative=false;
			r=dns_wire_ttl(out,*length,&negative,ttl);
			if(r&&r!=-ENODATA)goto done;
			if(r==-ENODATA)*ttl=0;
		}
		strlcpy(source,"cache",source_size);
		r=0;
		goto done;
	}
	r=dnsd_forward(d,link,question->name,question->type,question->class_,out,
		capacity,length,ttl,now);
	if(r)goto done;
	strlcpy(source,"upstream",source_size);
	if(*ttl)(void)dnsd_cache_store(d,question->name,question->type,
		question->class_,link->scope,d->generation,out,*length,now);
done:
	inflight_release(d,uid);
	return r;
}

static void search_add(char names[][DNSD_NAME_MAX],size_t capacity,
	size_t*count,const char*name,const char*suffix){
	char combined[DNSD_NAME_MAX];
	size_t nl=strlen(name),sl=suffix?strlen(suffix):0;
	if(!sl||nl+sl+2>sizeof(combined))return;
	memcpy(combined,name,nl);
	combined[nl]='.';
	memcpy(combined+nl+1,suffix,sl+1);
	if(combined[nl+sl]=='.')combined[nl+sl]=0;
	for(size_t i=0;i<*count;i++)
		if(!strcasecmp(names[i],combined))return;
	if(*count<capacity)strlcpy(names[(*count)++],combined,DNSD_NAME_MAX);
}

int dnsd_query(dnsd*d,const char*name,uint16_t type,uint16_t class_,
	const char*link_id,bool search,uid_t uid,uint8_t*out,size_t capacity,
	size_t*length,uint32_t*ttl,char*source,size_t source_size,
	uint64_t generation){
	char absolute[DNSD_NAME_MAX],candidates[DNSD_MAX_SEARCH+1][DNSD_NAME_MAX];
	size_t candidate_count=0,length_used,total=0;
	bool absolute_first=false,trailing=false;
	dnsd_link*link=find_link(d,link_id);
	dns_question question;
	int r=ENOENT;
	(void)generation;
	if(!d||!name||!*name||!out||!length)return EINVAL;
	length_used=strlen(name);
	if(length_used>=sizeof(absolute))return ENAMETOOLONG;
	trailing=name[length_used-1]=='.';
	strlcpy(absolute,name,sizeof(absolute));
	if(trailing)absolute[length_used-1]=0;
	if(!absolute[0]||strlen(absolute)>253)return EINVAL;
	for(const char*at=absolute;*at;at++)
		if(*at=='.'&&at[1])total++;
	absolute_first=trailing||total>=(d->ndots?:1);
	if(absolute_first&&candidate_count<ARRAY_SIZE(candidates))
		strlcpy(candidates[candidate_count++],absolute,DNSD_NAME_MAX);
	if(search&&!trailing){
		if(link)
			for(size_t i=0;i<link->nsearch;i++)
				search_add(candidates,ARRAY_SIZE(candidates),&candidate_count,
					absolute,link->search[i]);
		for(size_t i=0;i<d->nlinks;i++)
			for(size_t j=0;j<d->links[i].nsearch;j++)
				search_add(candidates,ARRAY_SIZE(candidates),&candidate_count,
					absolute,d->links[i].search[j]);
	}
	if(!absolute_first&&candidate_count<ARRAY_SIZE(candidates))
		strlcpy(candidates[candidate_count++],absolute,DNSD_NAME_MAX);
	if(!candidate_count)return EINVAL;
	memset(&question,0,sizeof(question));
	question.id=random_id();
	question.flags=0x0100;
	question.type=type;
	question.class_=class_;
	for(size_t i=0;i<candidate_count;i++){
		strlcpy(question.name,candidates[i],sizeof(question.name));
		r=dnsd_query_packet(d,&question,link_id,uid,out,capacity,length,ttl,
			source,source_size);
		if(r)continue;
		if((out[3]&15U)==0||(out[3]&15U)==3)break;
	}
	return r;
}

static cJSON*record_data(const uint8_t*packet,size_t length,
	const dns_rr*rr){
	cJSON*data=cJSON_CreateObject();
	char name[DNSD_NAME_MAX];
	if(!data)return NULL;
	switch(rr->type){
		case DNS_TYPE_A:{
			char text[INET_ADDRSTRLEN];
			if(rr->length!=4||!inet_ntop(AF_INET,rr->data,text,
			   sizeof(text)))goto invalid;
			cJSON_AddStringToObject(data,"address",text);
			break;
		}
		case DNS_TYPE_AAAA:{
			char text[INET6_ADDRSTRLEN];
			if(rr->length!=16||!inet_ntop(AF_INET6,rr->data,text,
			   sizeof(text)))goto invalid;
			cJSON_AddStringToObject(data,"address",text);
			break;
		}
		case DNS_TYPE_CNAME:
		case DNS_TYPE_PTR:
			if(dns_wire_name(packet,length,(size_t)(rr->data-packet),name,
			   sizeof(name),NULL))goto invalid;
			cJSON_AddStringToObject(data,"target",name);
			break;
		case DNS_TYPE_SRV:
			if(rr->length<7||dns_wire_name(packet,length,
			   (size_t)(rr->data-packet)+6,name,sizeof(name),NULL))goto invalid;
			cJSON_AddNumberToObject(data,"priority",read_u16(rr->data));
			cJSON_AddNumberToObject(data,"weight",read_u16(rr->data+2));
			cJSON_AddNumberToObject(data,"port",read_u16(rr->data+4));
			cJSON_AddStringToObject(data,"target",name);
			break;
		case DNS_TYPE_TXT:{
			cJSON*strings=cJSON_CreateArray();
			size_t at=0;
			if(!strings)goto invalid;
			while(at<rr->length){
				size_t part=rr->data[at++];
				char*hex;
				if(part>rr->length-at){cJSON_Delete(strings);goto invalid;}
				hex=net_hex_encode(rr->data+at,part);
				if(!hex||!cJSON_AddItemToArray(strings,cJSON_CreateString(hex))){
					free(hex);cJSON_Delete(strings);goto invalid;
				}
				free(hex);
				at+=part;
			}
			cJSON_AddItemToObject(data,"strings",strings);
			break;
		}
		default:cJSON_Delete(data);return NULL;
	}
	return data;
invalid:
	cJSON_Delete(data);
	return NULL;
}

int dnsd_canonical(const uint8_t*packet,size_t length,char*name,size_t size){
	dns_rr*records;
	size_t count=0;
	uint16_t answers;
	char target[DNSD_NAME_MAX];
	if(length<12||!name||!size)return EINVAL;
	answers=read_u16(packet+6);
	if(!(records=malloc(128*sizeof(*records))))return ENOMEM;
	if(dns_wire_records(packet,length,records,128,&count)){
		free(records);
		return EINVAL;
	}
	for(size_t i=0;i<count&&i<answers;i++){
		if(records[i].type!=DNS_TYPE_CNAME)continue;
		if(dns_wire_name(packet,length,(size_t)(records[i].data-packet),
		   target,sizeof(target),NULL)){free(records);return EINVAL;}
		strlcpy(name,target,size);
		free(records);
		return 0;
	}
	free(records);
	return ENOENT;
}

cJSON*dnsd_resolve_json(dnsd*d,const char*name,uint16_t type,
	const uint8_t*packet,size_t length,const char*source,uint64_t now){
	cJSON*root=NULL,*records=NULL,*canonical=NULL;
	dns_rr*rr;
	size_t count=0;
	uint16_t answers;
	uint32_t expires=UINT32_MAX;
	char target[DNSD_NAME_MAX];
	if(!d||!packet||length<12)return NULL;
	if(!(rr=malloc(128*sizeof(*rr))))return NULL;
	if(dns_wire_records(packet,length,rr,128,&count)){free(rr);return NULL;}
	answers=read_u16(packet+6);
	if(!(root=cJSON_CreateObject())||!(records=cJSON_CreateArray()))goto fail;
	cJSON_AddNumberToObject(root,"rcode",packet[3]&15U);
	if(!strcmp(source?:"upstream","cache")||!strcmp(source?:"upstream",
	   "upstream")){
		if(!dnsd_canonical(packet,length,target,sizeof(target))&&
		   strcmp(type_name(type)?:"","CNAME"))
			canonical=cJSON_CreateString(target);
	}
	for(size_t i=0;i<count&&i<answers;i++){
		cJSON*item=cJSON_CreateObject(),*data;
		const char*type_text=type_name(rr[i].type);
		if(!item)goto fail;
		if(!type_text||!(data=record_data(packet,length,&rr[i]))){
			cJSON_Delete(item);
			continue;
		}
		cJSON_AddStringToObject(item,"name",rr[i].owner);
		cJSON_AddStringToObject(item,"type",type_text);
		cJSON_AddNumberToObject(item,"ttl",rr[i].ttl);
		cJSON_AddItemToObject(item,"data",data);
		cJSON_AddItemToArray(records,item);
		expires=MIN(expires,rr[i].ttl);
	}
	if(expires!=UINT32_MAX)cJSON_AddNumberToObject(root,"expires_ms",
		(double)(now+(uint64_t)expires*1000U));
	cJSON_AddStringToObject(root,"source",source?:"upstream");
	cJSON_AddNumberToObject(root,"config_generation",(double)d->generation);
	cJSON_AddItemToObject(root,"records",records);
	if(canonical&&!cJSON_AddItemToObject(root,"canonical",canonical))
		cJSON_Delete(canonical);
	free(rr);
	(void)name;(void)type;
	return root;
fail:
	free(rr);
	cJSON_Delete(canonical);
	cJSON_Delete(records);
	cJSON_Delete(root);
	return NULL;
}
