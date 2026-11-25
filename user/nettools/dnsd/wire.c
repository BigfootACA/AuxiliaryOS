/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<ctype.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"dnsd.h"

#define DNS_HEADER 12U

static uint16_t read_u16(const uint8_t*p){
	return (uint16_t)((uint16_t)p[0]<<8|p[1]);
}

static uint32_t read_u32(const uint8_t*p){
	return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

static void write_u16(uint8_t*p,uint16_t value){
	p[0]=(uint8_t)(value>>8);p[1]=(uint8_t)value;
}

static void write_u32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)(value>>24);p[1]=(uint8_t)(value>>16);
	p[2]=(uint8_t)(value>>8);p[3]=(uint8_t)value;
}

static size_t lower_length(const char*name){
	size_t length=strlen(name);
	if(length&&name[length-1]=='.')length--;
	return length;
}

bool dns_wire_name_equal(const char*a,const char*b){
	size_t al=lower_length(a?:" "),bl=lower_length(b?:" ");
	if(!a||!b||al!=bl)return false;
	for(size_t i=0;i<al;i++)
		if(tolower((unsigned char)a[i])!=tolower((unsigned char)b[i]))
			return false;
	return true;
}

int dns_wire_name(const uint8_t*packet,size_t length,size_t offset,char*out,
	size_t capacity,size_t*next){
	size_t at=offset,outlen=0,hops=0,resume=SIZE_MAX;
	size_t targets[128];
	if(!packet||!out||!capacity||offset>=length)return EINVAL;
	for(;;){
		uint8_t value;
		if(at>=length)return EBADMSG;
		value=packet[at++];
		if(!value){
			if(resume==SIZE_MAX)resume=at;
			out[outlen]=0;
			if(next)*next=resume;
			return 0;
		}
		if((value&0xc0)==0xc0){
			size_t pointer;
			if(at>=length)return EBADMSG;
			pointer=((size_t)(value&0x3f)<<8)|packet[at++];
			if(pointer>=at-2||pointer>=length||hops>=ARRAY_SIZE(targets))
				return EBADMSG;
			for(size_t i=0;i<hops;i++)
				if(targets[i]==pointer)return EBADMSG;
			targets[hops++]=pointer;
			if(resume==SIZE_MAX)resume=at;
			at=pointer;
			continue;
		}
		if(value&0xc0||value>63||at+value>length)return EBADMSG;
		if(outlen+(outlen?1:0)+value+1>=capacity||
		   outlen+(outlen?1:0)+value>253)return ENAMETOOLONG;
		if(outlen)out[outlen++]='.';
		for(size_t i=0;i<value;i++){
			uint8_t byte=packet[at+i];
			if(byte<=0x20||byte>=0x7f||byte=='.')return EBADMSG;
			out[outlen++]=(char)tolower(byte);
		}
		at+=value;
	}
}

int dns_wire_encode_name(const char*name,uint8_t*out,size_t capacity,
	size_t*length){
	const char*at=name;
	size_t used=0,total=0;
	if(!name||!out)return EINVAL;
	if(!strcmp(name,"."))name="";
	if(!*name){
		if(capacity<1)return ENOSPC;
		out[0]=0;
		if(length)*length=1;
		return 0;
	}
	while(*at){
		const char*end=strchr(at,'.');
		size_t label=end?(size_t)(end-at):strlen(at);
		if(!label||label>63||total+label+1>=255||used+label+2>capacity)
			return EINVAL;
		out[used++]=(uint8_t)label;
		memcpy(out+used,at,label);
		for(size_t i=0;i<label;i++)
			if((uint8_t)out[used+i]<=0x20||(uint8_t)out[used+i]>=0x7f)
				return EINVAL;
		used+=label;total+=label+1;
		if(!end)break;
		at=end+1;
		if(!*at)break;
	}
	if(capacity<=used)return ENOSPC;
	out[used++]=0;
	if(length)*length=used;
	return 0;
}

int dns_wire_question(const uint8_t*packet,size_t length,dns_question*question){
	size_t next;
	int r;
	if(!packet||!question||length<DNS_HEADER)return EBADMSG;
	question->id=read_u16(packet);
	question->flags=read_u16(packet+2);
	if(question->flags&0x8000U||read_u16(packet+4)!=1)return EBADMSG;
	if(((question->flags>>11)&15U)!=0)return ENOTSUP;
	if((r=dns_wire_name(packet,length,DNS_HEADER,question->name,
	   sizeof(question->name),&next)))return r;
	if(next+4>length)return EBADMSG;
	question->type=read_u16(packet+next);
	question->class_=read_u16(packet+next+2);
	question->question_end=next+4;
	if(question->type==251||question->type==252||question->type==DNS_TYPE_OPT)
		return ENOTSUP;
	return 0;
}

int dns_wire_udp_size(const uint8_t*packet,size_t length,size_t*maximum){
	dns_question question;
	char owner[DNSD_NAME_MAX];
	size_t at;
	bool seen=false;
	int r;
	if(!maximum)return EINVAL;
	if((r=dns_wire_question(packet,length,&question)))return r;
	*maximum=512;
	at=question.question_end;
	for(size_t section=0;section<3;section++){
		uint16_t count=read_u16(packet+6+section*2);
		for(uint16_t i=0;i<count;i++){
			uint16_t type,size,bytes;
			size_t end;
			if((r=dns_wire_name(packet,length,at,owner,sizeof(owner),&at)))
				return r;
			if(at>length||length-at<10)return EBADMSG;
			type=read_u16(packet+at);size=read_u16(packet+at+2);
			bytes=read_u16(packet+at+8);
			at+=10;
			if(bytes>length-at)return EBADMSG;
			end=at+bytes;
			if(type==DNS_TYPE_OPT){
				if(section!=2||seen||owner[0])return EBADMSG;
				seen=true;
				*maximum=MIN(size,1232U);
				while(at<end){
					uint16_t option;
					if(end-at<4)return EBADMSG;
					option=read_u16(packet+at+2);
					at+=4;
					if(option>end-at)return EBADMSG;
					at+=option;
				}
			}
			at=end;
		}
	}
	return at==length?0:EBADMSG;
}

static int validate_rdata(const uint8_t*packet,size_t length,uint16_t type,
	const uint8_t*data,size_t data_length){
	char name[DNSD_NAME_MAX];
	size_t next;
	if(data_length>length||data< packet||data+data_length>packet+length)
		return EBADMSG;
	switch(type){
		case DNS_TYPE_CNAME:
		case DNS_TYPE_PTR:
		case 2:
			if(dns_wire_name(packet,length,(size_t)(data-packet),name,
			   sizeof(name),&next)||next!=(size_t)(data-packet)+data_length)
				return EBADMSG;
			return 0;
		case DNS_TYPE_MX:
			if(data_length<3||dns_wire_name(packet,length,
			   (size_t)(data-packet)+2,name,sizeof(name),&next)||
			   next!=(size_t)(data-packet)+data_length)return EBADMSG;
			return 0;
		case DNS_TYPE_SRV:
			if(data_length<7||dns_wire_name(packet,length,
			   (size_t)(data-packet)+6,name,sizeof(name),&next)||
			   next!=(size_t)(data-packet)+data_length)return EBADMSG;
			return 0;
		case DNS_TYPE_SOA:{
			size_t at=(size_t)(data-packet);
			if(dns_wire_name(packet,length,at,name,sizeof(name),&next))
				return EBADMSG;
			at=next;
			if(dns_wire_name(packet,length,at,name,sizeof(name),&next))
				return EBADMSG;
			if(next+20!=(size_t)(data-packet)+data_length)return EBADMSG;
			return 0;
		}
		case DNS_TYPE_TXT:{
			size_t at=0;
			while(at<data_length){
				size_t part=data[at++];
				if(part>data_length-at)return EBADMSG;
				at+=part;
			}
			return 0;
		}
		default:return 0;
	}
}

int dns_wire_records(const uint8_t*packet,size_t length,dns_rr*records,
	size_t capacity,size_t*count){
	uint16_t questions,answers,authority,additional;
	size_t at=DNS_HEADER,total,used=0;
	char name[DNSD_NAME_MAX];
	int r;
	if(!packet||!records||!count||length<DNS_HEADER)return EBADMSG;
	questions=read_u16(packet+4);
	answers=read_u16(packet+6);
	authority=read_u16(packet+8);
	additional=read_u16(packet+10);
	for(uint16_t i=0;i<questions;i++){
		if((r=dns_wire_name(packet,length,at,name,sizeof(name),&at)))
			return r;
		if(at+4>length)return EBADMSG;
		at+=4;
	}
	total=(size_t)answers+authority+additional;
	if(total>capacity)return ENOSPC;
	for(size_t i=0;i<total;i++){
		dns_rr*rr=&records[used];
		uint16_t data_length;
		if((r=dns_wire_name(packet,length,at,rr->owner,sizeof(rr->owner),
		   &at)))return r;
		if(at+10>length)return EBADMSG;
		rr->type=read_u16(packet+at);
		rr->class_=read_u16(packet+at+2);
		rr->ttl_at=(uint8_t*)packet+at+4;
		rr->ttl=read_u32(packet+at+4);
		data_length=read_u16(packet+at+8);
		at+=10;
		if(at+data_length>length)return EBADMSG;
		rr->data=packet+at;
		rr->length=data_length;
		rr->next=at+data_length;
		if(validate_rdata(packet,length,rr->type,rr->data,rr->length))
			return EBADMSG;
		at=rr->next;
		used++;
	}
	*count=used;
	return 0;
}

int dns_wire_response(const uint8_t*query,size_t query_length,
	const uint8_t*response,size_t length,dns_question*question){
	dns_question asked;
	char name[DNSD_NAME_MAX];
	size_t next;
	int r;
	if((r=dns_wire_question(query,query_length,&asked)))return r;
	if(!response||length<DNS_HEADER)return EBADMSG;
	if(!(read_u16(response+2)&0x8000U)||
	   ((read_u16(response+2)>>11)&15U)!=0||read_u16(response+4)!=1||
	   read_u16(response)!=asked.id)return EBADMSG;
	if((r=dns_wire_name(response,length,DNS_HEADER,name,sizeof(name),
	   &next)))return r;
	if(next+4>length||!dns_wire_name_equal(name,asked.name)||
	   read_u16(response+next)!=asked.type||
	   read_u16(response+next+2)!=asked.class_)return EBADMSG;
	if(question)*question=asked;
	return 0;
}

int dns_wire_tcp_frame(const uint8_t*data,size_t length,size_t maximum,
	size_t*frame){
	size_t size;
	if(!data||!frame||length<2)return EAGAIN;
	size=((size_t)data[0]<<8)|data[1];
	if(!size||size>maximum)return EBADMSG;
	if(length<size+2)return EAGAIN;
	*frame=size+2;
	return 0;
}

static int soa_minimum(const uint8_t*packet,size_t length,const dns_rr*rr,
	uint32_t*minimum){
	char name[DNSD_NAME_MAX];
	size_t offset,next;
	if(!rr||rr->type!=DNS_TYPE_SOA)return EINVAL;
	if(rr->data<packet||(size_t)(rr->data-packet)>length)return EBADMSG;
	offset=(size_t)(rr->data-packet);
	if(dns_wire_name(packet,length,offset,name,sizeof(name),&next))
		return EBADMSG;
	if(next>offset+rr->length||
	   dns_wire_name(packet,length,next,name,sizeof(name),&next))
		return EBADMSG;
	if(next+20!=offset+rr->length)return EBADMSG;
	*minimum=read_u32(packet+next+16);
	return 0;
}

int dns_wire_ttl(const uint8_t*packet,size_t length,bool*negative,
	uint32_t*ttl){
	uint16_t answers=read_u16(packet+6);
	dns_rr*records;
	size_t count=0;
	uint32_t best=UINT32_MAX,soa=UINT32_MAX;
	bool have_answer=false;
	int r;
	if(!(records=malloc(128*sizeof(*records))))return ENOMEM;
	if((r=dns_wire_records(packet,length,records,128,&count))){
		free(records);
		return r;
	}
	for(size_t i=0;i<count;i++){
		if(i<answers){
			have_answer=true;
			if(records[i].ttl<best)best=records[i].ttl;
		}else if(records[i].type==DNS_TYPE_SOA){
			uint32_t minimum;
			if(!soa_minimum(packet,length,&records[i],&minimum)){
				uint32_t value=MIN(records[i].ttl,minimum);
				if(value<soa)soa=value;
			}
		}
	}
	if(have_answer){
		*negative=false;
		*ttl=best;
		free(records);
		return best?0:-ENODATA;
	}
	if(soa!=UINT32_MAX){
		*negative=true;
		*ttl=soa;
		free(records);
		return soa?0:-ENODATA;
	}
	free(records);
	return -ENODATA;
}

int dns_wire_rcode(const uint8_t*packet,size_t length,uint16_t*rcode){
	dns_rr*records;
	size_t count=0;
	uint16_t result;
	int r;
	if(!packet||!rcode||length<4)return EBADMSG;
	if(!(records=malloc(128*sizeof(*records))))return ENOMEM;
	if((r=dns_wire_records(packet,length,records,128,&count))){
		free(records);
		return r;
	}
	result=(uint16_t)(packet[3]&15U);
	for(size_t i=0;i<count;i++)
		if(records[i].type==DNS_TYPE_OPT){
			result=(uint16_t)(
				(uint16_t)((records[i].ttl>>24)&0xffU)<<4|
				(packet[3]&15U)
			);
			break;
		}
	free(records);
	*rcode=result;
	return 0;
}

int dns_wire_age(uint8_t*packet,size_t length,uint64_t elapsed_ms){
	dns_rr*records;
	size_t count=0;
	int r;
	if(!(records=malloc(128*sizeof(*records))))return ENOMEM;
	if((r=dns_wire_records(packet,length,records,128,&count))){
		free(records);
		return r;
	}
	for(size_t i=0;i<count;i++){
		if(records[i].type==DNS_TYPE_OPT)continue;
		uint32_t seconds=(uint32_t)MIN(elapsed_ms/1000U,UINT32_MAX);
		uint32_t value=records[i].ttl>seconds?records[i].ttl-seconds:0;
		write_u32(records[i].ttl_at,value);
	}
	free(records);
	return 0;
}

int dns_wire_limit(uint8_t*packet,size_t length,uint32_t maximum){
	dns_rr*records;
	size_t count=0;
	int r;
	if(!(records=malloc(128*sizeof(*records))))return ENOMEM;
	if((r=dns_wire_records(packet,length,records,128,&count))){
		free(records);
		return r;
	}
	for(size_t i=0;i<count;i++){
		if(records[i].type==DNS_TYPE_OPT)continue;
		if(records[i].ttl>maximum)write_u32(records[i].ttl_at,maximum);
	}
	free(records);
	return 0;
}

int dns_wire_truncate(uint8_t*packet,size_t length,size_t maximum,
	size_t*out_length){
	size_t at=DNS_HEADER,next=0;
	char name[DNSD_NAME_MAX];
	uint16_t qdcount;
	int r;
	if(!packet||!out_length)return EINVAL;
	if(length<DNS_HEADER)return EBADMSG;
	qdcount=read_u16(packet+4);
	if(qdcount!=1)return EBADMSG;
	r=dns_wire_name(packet,length,at,name,sizeof(name),&next);
	if(r)return r;
	at=next;
	if(at+4>length)return EBADMSG;
	at+=4;
	if(at>maximum)return ENOSPC;
	memset(packet+6,0,6);
	packet[2]|=0x02;
	*out_length=at;
	return 0;
}

int dns_wire_query(const char*name,uint16_t type,uint16_t class_,uint16_t id,
	uint8_t*out,size_t capacity,size_t*length){
	size_t used=DNS_HEADER,encoded;
	if(!out||capacity<DNS_HEADER+6)return ENOSPC;
	memset(out,0,DNS_HEADER);
	write_u16(out,id);
	write_u16(out+2,0x0100U);
	write_u16(out+4,1);
	if(dns_wire_encode_name(name,out+used,capacity-used,&encoded))return EINVAL;
	used+=encoded;
	if(used+4>capacity)return ENOSPC;
	write_u16(out+used,type);write_u16(out+used+2,class_);used+=4;
	*length=used;
	return 0;
}

int dns_wire_query_edns(const char*name,uint16_t type,uint16_t class_,
	uint16_t size,uint16_t id,uint8_t*out,size_t capacity,size_t*length){
	size_t used;
	int r;
	if(!out||size<512)return EINVAL;
	if((r=dns_wire_query(name,type,class_,id,out,capacity,&used)))return r;
	if(capacity-used<11)return ENOSPC;
	out[used++]=0;
	write_u16(out+used,DNS_TYPE_OPT);used+=2;
	write_u16(out+used,size);used+=2;
	write_u32(out+used,0);used+=4;
	write_u16(out+used,0);used+=2;
	write_u16(out+10,1);
	*length=used;
	return 0;
}

static int append_record(uint8_t*out,size_t capacity,size_t*at,
	const dns_local_record*record){
	uint8_t*data;
	size_t encoded,data_length=0;
	int result=0;
	if(!record||!record->data)return EINVAL;
	if(!(data=malloc(DNSD_PACKET_MAX)))return ENOMEM;
	switch(record->type){
		case DNS_TYPE_A:{
			struct in_addr address;
			const char*text=net_json_string(record->data,"address",NULL);
			if(!text||inet_pton(AF_INET,text,&address)!=1){result=EINVAL;goto done;}
			memcpy(data,&address,4);data_length=4;
			break;
		}
		case DNS_TYPE_AAAA:{
			struct in6_addr address;
			const char*text=net_json_string(record->data,"address",NULL);
			if(!text||inet_pton(AF_INET6,text,&address)!=1){result=EINVAL;goto done;}
			memcpy(data,&address,16);data_length=16;
			break;
		}
		case DNS_TYPE_CNAME:
		case DNS_TYPE_PTR:{
			const char*text=net_json_string(record->data,"target",NULL);
			if(dns_wire_encode_name(text,data,DNSD_PACKET_MAX,&data_length))
				{result=EINVAL;goto done;}
			break;
		}
		case DNS_TYPE_SRV:{
			const char*target=net_json_string(record->data,"target",NULL);
			if(!target){result=EINVAL;goto done;}
			write_u16(data,(uint16_t)net_json_int(record->data,"priority",0,
				0,65535));
			write_u16(data+2,(uint16_t)net_json_int(record->data,"weight",0,
				0,65535));
			write_u16(data+4,(uint16_t)net_json_int(record->data,"port",0,
				0,65535));
			if(dns_wire_encode_name(target,data+6,DNSD_PACKET_MAX-6,&encoded))
				{result=EINVAL;goto done;}
			data_length=6+encoded;
			break;
		}
		case DNS_TYPE_TXT:{
			const cJSON*strings=cJSON_GetObjectItemCaseSensitive(record->data,
				"strings");
			if(!cJSON_IsArray(strings)){result=EINVAL;goto done;}
			for(const cJSON*item=strings->child;item;item=item->next){
				size_t length;
				if(!cJSON_IsString(item)||(length=strlen(item->valuestring))>255||
				   data_length+1+length>DNSD_PACKET_MAX){
					result=EINVAL;goto done;
				}
				data[data_length++]=(uint8_t)length;
				memcpy(data+data_length,item->valuestring,length);
				data_length+=length;
			}
			break;
		}
		default:result=EINVAL;goto done;
	}
	if(dns_wire_encode_name(record->name,out+*at,capacity-*at,&encoded))
		{result=ENOSPC;goto done;}
	*at+=encoded;
	if(*at+10+data_length>capacity){result=ENOSPC;goto done;}
	write_u16(out+*at,record->type);
	write_u16(out+*at+2,record->class_);
	write_u32(out+*at+4,record->ttl);
	write_u16(out+*at+8,(uint16_t)data_length);
	*at+=10;
	memcpy(out+*at,data,data_length);
	*at+=data_length;
done:
	free(data);
	return result;
}

int dns_wire_answer(const uint8_t*query,size_t query_length,
	const dns_local_record*records,size_t count,uint8_t rcode,uint8_t*out,
	size_t capacity,size_t*length){
	dns_question question;
	size_t at=DNS_HEADER,used=0;
	int r;
	if((r=dns_wire_question(query,query_length,&question)))return r;
	if(capacity<question.question_end)return ENOSPC;
	memset(out,0,DNS_HEADER);
	write_u16(out,question.id);
	write_u16(out+2,(uint16_t)(0x8400U|(question.flags&0x0100U)|rcode));
	write_u16(out+4,1);
	memcpy(out+at,query+at,question.question_end-at);
	at=question.question_end;
	for(size_t i=0;i<count;i++){
		if(records[i].class_!=question.class_||records[i].type!=question.type)
			continue;
		if(append_record(out,capacity,&at,&records[i]))continue;
		used++;
	}
	write_u16(out+6,(uint16_t)used);
	*length=at;
	return 0;
}
