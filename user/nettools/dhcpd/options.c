/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"dhcpd.h"

#define OPTION_PAD 0U
#define OPTION_LIST_MAX 8U

static uint32_t read_be32(const uint8_t*data){
	return (uint32_t)data[0]<<24|(uint32_t)data[1]<<16|
		(uint32_t)data[2]<<8|data[3];
}

static int scalar(const dhcp_packet*packet,uint8_t code,size_t expected,
	const uint8_t**value){
	const uint8_t*found=NULL;
	for(size_t i=0;i<packet->count;i++){
		const dhcp_option*o=&packet->options[i];
		if(o->code!=code)continue;
		if(o->length!=expected)return EBADMSG;
		if(found)return EBADMSG;
		found=o->data;
	}
	if(value)*value=found;
	return found?0:ENOENT;
}

static int text(const dhcp_packet*packet,uint8_t code,
	const dhcp_option**option){
	const dhcp_option*found=NULL;
	for(size_t i=0;i<packet->count;i++){
		const dhcp_option*o=&packet->options[i];
		if(o->code!=code)continue;
		if(found)return EBADMSG;
		found=o;
	}
	if(option)*option=found;
	return found?0:ENOENT;
}

static bool has_option(const dhcp_packet*packet,uint8_t code){
	for(size_t i=0;i<packet->count;i++)
		if(packet->options[i].code==code)return true;
	return false;
}

bool dhcp_address_unicast(uint32_t address){
	return address!=0&&address!=UINT32_MAX&&(address>>24)!=0&&
		(address>>24)!=127&&(address>>28)<0xeU;
}

bool dhcp_address_usable(uint32_t address,unsigned prefix){
	uint32_t mask,network,broadcast;
	if(prefix<1||prefix>32||!dhcp_address_unicast(address))return false;
	mask=prefix==32?UINT32_MAX:UINT32_MAX<<(32-prefix);
	network=address&mask;
	broadcast=network|~mask;
	if(prefix==31)return true;
	return address!=network&&(prefix==32||address!=broadcast);
}

static void format_v4(uint32_t address,char*out,size_t size){
	snprintf(out,size,"%u.%u.%u.%u",address>>24,(address>>16)&255,
		(address>>8)&255,address&255);
}

static unsigned mask_prefix(uint32_t mask){
	unsigned prefix=0;
	bool zero=false;
	for(int bit=31;bit>=0;bit--){
		bool set=mask&(1U<<bit);
		if(zero&&set)return 33;
		if(set)prefix++;
		else zero=true;
	}
	return prefix;
}

static bool domain_valid(const uint8_t*data,size_t length,char*out,
	size_t size){
	if(!length||length>=size||length>253)return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=data[i];
		if(!c||!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
		   (c>='0'&&c<='9')||c=='-'||c=='.'||c=='_'))return false;
	}
	if(data[0]=='.'||data[length-1]=='.')return false;
	memmove(out,data,length);out[length]=0;
	return true;
}

static int addresses(const dhcp_packet*packet,uint8_t code,
	char out[][INET_ADDRSTRLEN],size_t capacity,size_t*length){
	uint8_t data[OPTION_LIST_MAX*4];
	size_t used=0,count=0;
	*length=0;
	for(size_t i=0;i<packet->count;i++){
		const dhcp_option*o=&packet->options[i];
		if(o->code!=code)continue;
		if(o->length%4||used+o->length>sizeof(data))return EBADMSG;
		memcpy(data+used,o->data,o->length);used+=o->length;
	}
	if(used/4>capacity)return ENOSPC;
	for(size_t at=0;at<used;at+=4){
		uint32_t address=read_be32(data+at);
		if(!dhcp_address_unicast(address))return EBADMSG;
		format_v4(address,out[count++],INET_ADDRSTRLEN);
	}
	*length=count;
	return 0;
}

static int decode_name(const uint8_t*data,size_t length,size_t*offset,
	char*out,size_t size){
	uint8_t visited[(DHCPD_PACKET_MAX+7U)/8U]={0};
	size_t at=*offset,next=0,used=0,labels=0;
	bool jumped=false;
	while(at<length){
		uint8_t label=data[at];
		if((label&0xc0U)==0xc0U){
			size_t target;
			if(at+1>=length)return EBADMSG;
			target=(size_t)(label&0x3fU)<<8|data[at+1];
			if(target>=length||(visited[target/8]&(1U<<(target&7))))
				return EBADMSG;
			visited[target/8]|=1U<<(target&7);
			if(!jumped)next=at+2;
			jumped=true;
			at=target;
			continue;
		}
		if(label&0xc0U)return EBADMSG;
		at++;
		if(!label){
			if(!used)return ENOENT;
			out[used]=0;
			if(!domain_valid((const uint8_t*)out,used,out,size))
				return EBADMSG;
			*offset=jumped?next:at;
			return 0;
		}
		if(label>63||at+label>length||used+label+2>size||
		   used+label>253||++labels>128)return EBADMSG;
		if(used)out[used++]='.';
		memcpy(out+used,data+at,label);used+=label;at+=label;
	}
	return EBADMSG;
}

static int search_domains(const dhcp_packet*packet,char out[][256],
	size_t capacity,size_t*length){
	uint8_t*data;
	size_t used=0,at=0,count=0;
	int r=0;
	*length=0;
	for(size_t i=0;i<packet->count;i++){
		const dhcp_option*o=&packet->options[i];
		if(o->code!=119)continue;
		if(!o->length||used+o->length>DHCPD_PACKET_MAX)return EBADMSG;
		used+=o->length;
	}
	if(!used)return 0;
	if(!(data=malloc(used)))return ENOMEM;
	used=0;
	for(size_t i=0;i<packet->count;i++){
		const dhcp_option*o=&packet->options[i];
		if(o->code!=119)continue;
		memcpy(data+used,o->data,o->length);used+=o->length;
	}
	while(at<used){
		char name[256];
		if(data[at]==OPTION_PAD){at++;continue;}
		if((r=decode_name(data,used,&at,name,sizeof(name))))goto out;
		if(count==capacity){r=ENOSPC;goto out;}
		strlcpy(out[count++],name,256);
	}
	*length=count;
out:
	free(data);
	return r;
}

static int parse_routes(const uint8_t*data,size_t used,dhcp_lease*lease){
	size_t at=0;
	uint32_t default_gateway=0;
	bool have_default=false;
	if(!used)return EBADMSG;
	while(at<used){
		uint8_t width,octets;
		uint32_t address=0,gateway;
		char destination[64];
		width=data[at++];
		if(width>32)return EBADMSG;
		octets=(uint8_t)((width+7U)/8U);
		if(used-at<octets+4U)return EBADMSG;
		for(uint8_t i=0;i<octets;i++)address=address<<8|data[at++];
		address<<=(4U-octets)*8U;
		gateway=read_be32(data+at);at+=4;
		if(!dhcp_address_unicast(gateway))return EBADMSG;
		if(!width){
			if(have_default)return EBADMSG;
			have_default=true;default_gateway=gateway;
			continue;
		}
		if(lease->nroutes==ARRAY_SIZE(lease->routes))return ENOSPC;
		unsigned prefix=width;
		uint32_t mask=prefix==32?UINT32_MAX:
			UINT32_MAX<<(32-prefix);
		char address_text[INET_ADDRSTRLEN];
		address&=mask;
		format_v4(address,address_text,sizeof(address_text));
		snprintf(destination,sizeof(destination),"%s/%u",
			address_text,prefix);
		strlcpy(lease->routes[lease->nroutes],destination,
			sizeof(lease->routes[lease->nroutes]));
		format_v4(gateway,lease->gateways[lease->nroutes],
			INET_ADDRSTRLEN);
		lease->nroutes++;
	}
	if(have_default){
		if(lease->nroutes==ARRAY_SIZE(lease->routes))return ENOSPC;
		strlcpy(lease->routes[lease->nroutes],"0.0.0.0/0",
			sizeof(lease->routes[lease->nroutes]));
		format_v4(default_gateway,lease->gateways[lease->nroutes],
			INET_ADDRSTRLEN);
		lease->nroutes++;
	}
	return 0;
}

static int routes(const dhcp_packet*packet,dhcp_lease*lease){
	uint8_t *data;
	size_t used=0;
	int r;
	for(size_t i=0;i<packet->count;i++){
		const dhcp_option*o=&packet->options[i];
		if(o->code!=121)continue;
		if(!o->length||used+o->length>DHCPD_PACKET_MAX)return EBADMSG;
		used+=o->length;
	}
	if(!used)return EBADMSG;
	if(!(data=malloc(used)))return ENOMEM;
	used=0;
	for(size_t i=0;i<packet->count;i++){
		const dhcp_option*o=&packet->options[i];
		if(o->code!=121)continue;
		memcpy(data+used,o->data,o->length);
		used+=o->length;
	}
	r=parse_routes(data,used,lease);
	free(data);
	return r;
}

static bool deadline(uint64_t now,uint64_t after,uint64_t*out){
	if(after>UINT64_MAX-now)return false;
	*out=now+after;
	return true;
}

int dhcp_packet_message_type(const dhcp_packet*packet,uint8_t*type){
	const uint8_t*value=NULL;
	int r=scalar(packet,53,1,&value);
	if(!r&&value[0]>=DHCP_DISCOVER&&value[0]<=DHCP_INFORM)*type=value[0];
	else if(!r)return EBADMSG;
	return r;
}

int dhcp_packet_server_id(const dhcp_packet*packet,uint32_t*server){
	const uint8_t*value=NULL;
	int r=scalar(packet,54,4,&value);
	if(r)return r;
	*server=read_be32(value);
	return dhcp_address_unicast(*server)?0:EBADMSG;
}

int dhcp_packet_lease_prefix(const dhcp_packet*packet,
	const dhcp_client*client,unsigned*prefix){
	const uint8_t*value=NULL;
	unsigned value_prefix;
	int r=scalar(packet,1,4,&value);
	if(!r){
		value_prefix=mask_prefix(read_be32(value));
		if(value_prefix>32)return EBADMSG;
	}else if(r!=ENOENT)return r;
	else if(client&&client->lease.prefix&&
		client->lease.address_raw==packet->yiaddr)
		value_prefix=client->lease.prefix;
	else return EBADMSG;
	if(!value_prefix)return EBADMSG;
	*prefix=value_prefix;
	return 0;
}

int dhcp_options_apply_at(dhcpd*d,dhcp_client*c,const dhcp_packet*packet,
	dhcp_lease*lease,uint64_t now){
	const dhcp_option*domain;
	const uint8_t*value=NULL;
	uint32_t lease_seconds,broadcast;
	uint64_t lease_ms,t1_ms,t2_ms;
	uint64_t t1=0,t2=0;
	int r;
	(void)d;
	if(!packet->yiaddr)return EBADMSG;
	memset(lease,0,sizeof(*lease));
	format_v4(packet->yiaddr,lease->address,
		sizeof(lease->address));
	lease->address_raw=packet->yiaddr;
	lease->acquired_ms=now;
	if((r=scalar(packet,54,4,&value)))return EBADMSG;
	if(!dhcp_address_unicast(read_be32(value)))return EBADMSG;
	lease->server_raw=read_be32(value);
	format_v4(read_be32(value),lease->server,INET_ADDRSTRLEN);
	if((r=dhcp_packet_lease_prefix(packet,c,&lease->prefix)))return r;
	if(!dhcp_address_usable(packet->yiaddr,lease->prefix))return EBADMSG;
	if((r=scalar(packet,51,4,&value)))return EBADMSG;
	lease_seconds=read_be32(value);
	if(!lease_seconds)return EBADMSG;
	if(lease_seconds==DHCPD_LEASE_INFINITE)lease->infinite=true;
	else{
		lease_ms=(uint64_t)lease_seconds*1000ULL;
		// a very short lease would renew faster than a link can settle
		if(lease_ms<DHCPD_MIN_LEASE_MS)lease_ms=DHCPD_MIN_LEASE_MS;
		r=scalar(packet,58,4,&value);
		if(!r)t1=(uint64_t)read_be32(value)*1000ULL;
		else if(r!=ENOENT)return r;
		r=scalar(packet,59,4,&value);
		if(!r)t2=(uint64_t)read_be32(value)*1000ULL;
		else if(r!=ENOENT)return r;
		t1_ms=t1?t1:lease_ms/2;
		t2_ms=t2?t2:lease_ms*7/8;
		if(!t1_ms||t1_ms>=t2_ms||t2_ms>=lease_ms){
			t1_ms=lease_ms/2;
			t2_ms=lease_ms*7/8;
		}
		if(!deadline(now,t1_ms,&lease->renew_ms)||
		   !deadline(now,t2_ms,&lease->rebind_ms)||
		   !deadline(now,lease_ms,&lease->expire_ms))
			return EOVERFLOW;
	}
	if(has_option(packet,121)){
		if((r=routes(packet,lease)))return r;
	}else if((r=addresses(packet,3,lease->routers,
		ARRAY_SIZE(lease->routers),&lease->nrouters)))return r;
	if((r=addresses(packet,6,lease->dns,ARRAY_SIZE(lease->dns),
		&lease->ndns)))return r;
	if((r=addresses(packet,42,lease->ntp,ARRAY_SIZE(lease->ntp),
		&lease->nntp)))return r;
	r=text(packet,15,&domain);
	if(!r){
		if(!domain_valid(domain->data,domain->length,lease->domain,
			sizeof(lease->domain)))return EBADMSG;
	}else if(r!=ENOENT)return r;
	if((r=search_domains(packet,lease->search,ARRAY_SIZE(lease->search),
		&lease->nsearch)))return r;
	if(!lease->nsearch&&domain){
		strlcpy(lease->search[0],lease->domain,256);
		lease->nsearch=1;
	}
	r=scalar(packet,26,2,&value);
	if(!r){
		uint16_t mtu=((uint16_t)value[0]<<8)|value[1];
		if(mtu<68||(c&&c->mtu&&mtu>c->mtu))return EBADMSG;
		lease->mtu=mtu;
	}else if(r!=ENOENT)return r;
	broadcast=packet->yiaddr|
		(lease->prefix==32?0:UINT32_MAX>>lease->prefix);
	r=scalar(packet,28,4,&value);
	if(!r){
		if(read_be32(value)!=broadcast)return EBADMSG;
	}else if(r!=ENOENT)return r;
	format_v4(broadcast,lease->broadcast,sizeof(lease->broadcast));
	return 0;
}

int dhcp_options_apply(dhcpd*d,dhcp_client*c,const dhcp_packet*packet,
	dhcp_lease*lease){
	return dhcp_options_apply_at(d,c,packet,lease,net_now_ms());
}

static void add_strings(cJSON*object,const char*name,
	char values[][256],size_t count){
	cJSON*array=cJSON_CreateArray();
	if(!array)return;
	for(size_t i=0;i<count;i++)cJSON_AddItemToArray(array,
		cJSON_CreateString(values[i]));
	cJSON_AddItemToObject(object,name,array);
}

static void add_addresses(cJSON*object,const char*name,
	char values[][INET_ADDRSTRLEN],size_t count){
	cJSON*array=cJSON_CreateArray();
	if(!array)return;
	for(size_t i=0;i<count;i++)cJSON_AddItemToArray(array,
		cJSON_CreateString(values[i]));
	cJSON_AddItemToObject(object,name,array);
}

int dhcp_options_write_json(const dhcp_lease*lease,cJSON*json){
	cJSON*routes;
	cJSON_AddNumberToObject(json,"id",(double)lease->id);
	cJSON_AddStringToObject(json,"address",lease->address);
	cJSON_AddNumberToObject(json,"prefix",lease->prefix);
	cJSON_AddStringToObject(json,"broadcast",lease->broadcast);
	cJSON_AddStringToObject(json,"server",lease->server);
	add_addresses(json,"routers",(char (*)[INET_ADDRSTRLEN])lease->routers,
		lease->nrouters);
	add_addresses(json,"dns",(char (*)[INET_ADDRSTRLEN])lease->dns,lease->ndns);
	if(lease->domain[0])cJSON_AddStringToObject(json,"domain",lease->domain);
	add_strings(json,"search",(char (*)[256])lease->search,lease->nsearch);
	if(lease->mtu)cJSON_AddNumberToObject(json,"mtu",lease->mtu);
	add_addresses(json,"ntp",(char (*)[INET_ADDRSTRLEN])lease->ntp,lease->nntp);
	routes=cJSON_CreateArray();
	if(routes){
		for(size_t i=0;i<lease->nroutes;i++){
			cJSON*route=cJSON_CreateObject();
			if(!route)continue;
			cJSON_AddStringToObject(route,"destination",lease->routes[i]);
			cJSON_AddStringToObject(route,"gateway",lease->gateways[i]);
			cJSON_AddItemToArray(routes,route);
		}
		cJSON_AddItemToObject(json,"routes",routes);
	}
	cJSON_AddNumberToObject(json,"acquired_ms",(double)lease->acquired_ms);
	if(!lease->infinite){
		cJSON_AddNumberToObject(json,"renew_ms",(double)lease->renew_ms);
		cJSON_AddNumberToObject(json,"rebind_ms",(double)lease->rebind_ms);
		cJSON_AddNumberToObject(json,"expire_ms",(double)lease->expire_ms);
	}
	cJSON_AddBoolToObject(json,"infinite",lease->infinite);
	return 0;
}
