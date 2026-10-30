/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<string.h>
#include"dhcpd.h"

#define IPV4_HEADER 20U
#define UDP_HEADER 8U
#define BOOTP_HEADER 240U

static uint16_t read_be16(const uint8_t*p){
	return (uint16_t)((uint16_t)p[0]<<8|p[1]);
}

static uint32_t read_be32(const uint8_t*p){
	return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

static void write_be16(uint8_t*p,uint16_t value){
	p[0]=(uint8_t)(value>>8);p[1]=(uint8_t)value;
}

static void write_be32(uint8_t*p,uint32_t value){
	p[0]=(uint8_t)(value>>24);p[1]=(uint8_t)(value>>16);
	p[2]=(uint8_t)(value>>8);p[3]=(uint8_t)value;
}

static uint16_t checksum(const uint8_t*data,size_t length,uint32_t seed){
	uint32_t sum=seed;
	while(length>1){
		sum+=read_be16(data);
		data+=2;length-=2;
	}
	if(length)sum+=(uint16_t)data[0]<<8;
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return (uint16_t)~sum;
}

static uint16_t udp_checksum(uint32_t source,uint32_t destination,
	const uint8_t*udp,size_t length){
	uint32_t sum=(source>>16)+(source&0xffffU)+(destination>>16)+
		(destination&0xffffU)+IPPROTO_UDP+(uint32_t)length;
	return checksum(udp,length,sum);
}

static int append_option(uint8_t*out,size_t capacity,size_t*at,uint8_t code,
	const void*data,size_t length){
	if(length>255||*at+2+length>capacity)return ENOSPC;
	out[(*at)++]=code;out[(*at)++]=(uint8_t)length;
	memcpy(out+*at,data,length);*at+=length;
	return 0;
}

int dhcp_packet_build_request(dhcp_client*c,uint32_t type,uint32_t requested,
	uint32_t server,uint8_t*buffer,size_t capacity,size_t*length){
	static const uint8_t cookie[4]={99,130,83,99};
	static const uint8_t parameters[]={1,3,6,15,26,28,42,51,58,59,119,121};
	static const uint8_t max_size[2]={5,220};
	uint8_t*ip=buffer,*udp=buffer+IPV4_HEADER,*bootp=udp+UDP_HEADER;
	uint32_t source=0,destination=0xffffffffU;
	uint16_t flags=0x8000U;
	size_t at=0,total,bootp_length,bootp_capacity;
	bool renew=!strcmp(c->state,"renewing");
	bool rebind=!strcmp(c->state,"rebinding");
	bool selecting;
	int r;
	if(capacity<IPV4_HEADER+UDP_HEADER+BOOTP_HEADER+64||
	   c->hardware_len!=6)return ENOSPC;
	memset(buffer,0,IPV4_HEADER+UDP_HEADER+BOOTP_HEADER);
	if((renew||rebind||type==DHCP_RELEASE)&&c->lease_valid){
		source=c->lease.address_raw;
		if((renew||type==DHCP_RELEASE)&&c->lease.server[0]){
			destination=ntohl(inet_addr(c->lease.server));
			flags=0;
		}
	}
	/*
	 * A server identifier belongs in a request that answers an offer,
	 * and in a decline or release. Renewals and INIT-REBOOT must not
	 * name a server (RFC 2131).
	 */
	selecting=type==DHCP_REQUEST&&!strcmp(c->state,"requesting")&&!source;
	if(!server&&(selecting||type==DHCP_DECLINE||type==DHCP_RELEASE)){
		if(c->lease_valid)server=c->lease.server_raw;
		if(!server)server=c->selected_server;
	}
	bootp[0]=1;bootp[1]=1;bootp[2]=6;
	write_be32(bootp+4,c->xid);
	write_be16(bootp+10,flags);
	write_be32(bootp+12,source);
	memcpy(bootp+28,c->hardware,c->hardware_len);
	memcpy(bootp+236,cookie,sizeof(cookie));
	at=BOOTP_HEADER;
	bootp_capacity=capacity-(size_t)(bootp-buffer);
	if((r=append_option(bootp,bootp_capacity,&at,53,
		&(uint8_t){(uint8_t)type},1))||
	   (r=append_option(bootp,bootp_capacity,&at,55,parameters,
		sizeof(parameters)))||
	   (r=append_option(bootp,bootp_capacity,&at,57,max_size,
		sizeof(max_size))))return r;
	if((type==DHCP_REQUEST||type==DHCP_DECLINE)&&!source){
		uint8_t value[4];
		write_be32(value,requested);
		if((r=append_option(bootp,bootp_capacity,&at,50,value,
			sizeof(value))))return r;
	}
	if(server&&(selecting||type==DHCP_DECLINE||type==DHCP_RELEASE)){
		uint8_t value[4];
		write_be32(value,server);
		if((r=append_option(bootp,bootp_capacity,&at,54,value,
			sizeof(value))))return r;
	}
	if(at>=bootp_capacity)return ENOSPC;
	bootp[at++]=255;
	bootp_length=at;
	total=IPV4_HEADER+UDP_HEADER+bootp_length;
	ip[0]=0x45;ip[1]=0;write_be16(ip+2,(uint16_t)total);
	ip[6]=0;ip[7]=0;ip[8]=64;ip[9]=IPPROTO_UDP;
	write_be32(ip+12,source);write_be32(ip+16,destination);
	write_be16(ip+10,checksum(ip,IPV4_HEADER,0));
	write_be16(udp,68);write_be16(udp+2,67);
	write_be16(udp+4,(uint16_t)(UDP_HEADER+bootp_length));
	write_be16(udp+6,0);
	{
		uint16_t check=udp_checksum(source,destination,udp,
			UDP_HEADER+bootp_length);
		write_be16(udp+6,check?check:0xffff);
	}
	*length=total;
	return 0;
}

static int add_option(dhcp_packet*packet,uint8_t code,const uint8_t*data,
	size_t length){
	if(packet->count>=ARRAY_SIZE(packet->options))return ENOSPC;
	packet->options[packet->count++]=(dhcp_option){.code=code,.data=data,
		.length=length};
	return 0;
}

static int parse_options(dhcp_packet*packet,const uint8_t*data,size_t length,
	bool require_end,bool main){
	size_t at=0;
	while(at<length){
		uint8_t code=data[at++],size;
		if(code==0)continue;
		if(code==255)return 0;
		if(at>=length)return EBADMSG;
		size=data[at++];
		if(size>length-at)return EBADMSG;
		if(code==52&&!main)return EBADMSG;
		if(add_option(packet,code,data+at,size))return ENOSPC;
		at+=size;
	}
	return require_end?EBADMSG:0;
}

int dhcp_packet_parse(const uint8_t*data,size_t length,dhcp_client*c,
	dhcp_packet*packet){
	const uint8_t*udp,*bootp,*overload;
	size_t ihl,udp_length,bootp_length;
	uint16_t total,fragment,declared,received;
	uint32_t source,destination;
	int r;
	if(!data||!packet||!c||length<IPV4_HEADER+UDP_HEADER+BOOTP_HEADER)
		return EBADMSG;
	if((data[0]>>4)!=4)return EBADMSG;
	ihl=(size_t)(data[0]&15)*4;
	if(ihl<IPV4_HEADER||ihl>length)return EBADMSG;
	total=read_be16(data+2);
	if(total<ihl+UDP_HEADER+BOOTP_HEADER||total>length)return EBADMSG;
	fragment=read_be16(data+6);
	if(fragment&0x3fffU)return EBADMSG;
	if(data[9]!=IPPROTO_UDP||checksum(data,ihl,0))return EBADMSG;
	udp=data+ihl;udp_length=total-ihl;
	if(read_be16(udp)!=67||read_be16(udp+2)!=68)return EBADMSG;
	declared=read_be16(udp+4);
	if(declared<UDP_HEADER+BOOTP_HEADER||declared>udp_length)return EBADMSG;
	udp_length=declared;
	source=read_be32(data+12);destination=read_be32(data+16);
	if(!source||source==UINT32_MAX||(source>>24)==0||(source>>28)==0xeU)
		return EBADMSG;
	received=read_be16(udp+6);
	if(received&&udp_checksum(source,destination,udp,udp_length))return EBADMSG;
	bootp=udp+UDP_HEADER;bootp_length=udp_length-UDP_HEADER;
	if(bootp[0]!=2||bootp[1]!=1||bootp[2]!=6||
	   memcmp(bootp+236,(const uint8_t[]){99,130,83,99},4))return EBADMSG;
	memset(packet,0,sizeof(*packet));
	packet->op=bootp[0];packet->htype=bootp[1];packet->hlen=bootp[2];
	packet->xid=read_be32(bootp+4);packet->flags=read_be16(bootp+10);
	packet->ciaddr=read_be32(bootp+12);packet->yiaddr=read_be32(bootp+16);
	packet->siaddr=read_be32(bootp+20);packet->giaddr=read_be32(bootp+24);
	memcpy(packet->chaddr,bootp+28,sizeof(packet->chaddr));
	memcpy(packet->sname,bootp+44,sizeof(packet->sname));
	memcpy(packet->file,bootp+108,sizeof(packet->file));
	if(packet->xid!=c->xid||packet->hlen!=c->hardware_len||
	   memcmp(packet->chaddr,c->hardware,c->hardware_len))return ESTALE;
	if(destination!=UINT32_MAX&&destination!=packet->yiaddr&&
	   (!c->lease_valid||destination!=c->lease.address_raw))return EBADMSG;
	if((r=parse_options(packet,bootp+BOOTP_HEADER,bootp_length-BOOTP_HEADER,
		true,true)))
		return r;
	{
		const dhcp_option*option=NULL;
		size_t overloads=0;
		for(size_t i=0;i<packet->count;i++){
			const dhcp_option*candidate=&packet->options[i];
			if(candidate->code!=52)continue;
			if(candidate->length!=1)return EBADMSG;
			if(++overloads!=1)return EBADMSG;
			option=candidate;
		}
		overload=option?option->data:NULL;
	}
	if(overload){
		uint8_t flags=overload[0];
		if(!flags||flags>3U)return EBADMSG;
		if(flags&1U)if((r=parse_options(packet,(const uint8_t*)packet->file,
			sizeof(packet->file),false,false)))return r;
		if(flags&2U)if((r=parse_options(packet,(const uint8_t*)packet->sname,
			sizeof(packet->sname),false,false)))return r;
	}
	return 0;
}

const dhcp_option*dhcp_option_find(const dhcp_packet*packet,uint8_t code){
	for(size_t i=0;i<packet->count;i++)if(packet->options[i].code==code)
		return &packet->options[i];
	return NULL;
}
