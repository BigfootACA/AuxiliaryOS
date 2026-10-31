/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<string.h>
#include"dhcpd.h"

#define IPV4_HEADER 20U
#define UDP_HEADER 8U
#define BOOTP_HEADER 240U
#define BOOTP_COOKIE_OFFSET 236U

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

int dhcp_server_packet_parse(const uint8_t*data,size_t length,
	dhcp_packet*packet,uint32_t*source,uint32_t*destination){
	const uint8_t*udp,*bootp,*overload=NULL;
	size_t ihl,udp_length,bootp_length,overloads=0;
	uint16_t total,fragment,declared,received;
	uint32_t src,dst;
	int r;
	if(!data||!packet||length<IPV4_HEADER+UDP_HEADER+BOOTP_HEADER||
	   length>DHCPD_PACKET_MAX)return EBADMSG;
	if((data[0]>>4)!=4)return EBADMSG;
	ihl=(size_t)(data[0]&15)*4;
	if(ihl<IPV4_HEADER||ihl>length)return EBADMSG;
	total=read_be16(data+2);
	if(total<ihl+UDP_HEADER+BOOTP_HEADER||total>length)return EBADMSG;
	fragment=read_be16(data+6);
	if(fragment&0x3fffU)return EBADMSG;
	if(data[9]!=IPPROTO_UDP||checksum(data,ihl,0))return EBADMSG;
	udp=data+ihl;udp_length=total-ihl;
	if(read_be16(udp)!=68||read_be16(udp+2)!=67)return EBADMSG;
	declared=read_be16(udp+4);
	if(declared<UDP_HEADER+BOOTP_HEADER||declared>udp_length)return EBADMSG;
	udp_length=declared;
	src=read_be32(data+12);dst=read_be32(data+16);
	if(src==UINT32_MAX||(src>>28)==0xeU)return EBADMSG;
	received=read_be16(udp+6);
	if(received&&udp_checksum(src,dst,udp,udp_length))return EBADMSG;
	bootp=udp+UDP_HEADER;bootp_length=udp_length-UDP_HEADER;
	if(bootp[0]!=1||bootp[1]!=1||bootp[2]!=6||
	   memcmp(bootp+BOOTP_COOKIE_OFFSET,(const uint8_t[]){99,130,83,99},4))
		return EBADMSG;
	memset(packet,0,sizeof(*packet));
	packet->op=bootp[0];packet->htype=bootp[1];packet->hlen=bootp[2];
	packet->xid=read_be32(bootp+4);packet->flags=read_be16(bootp+10);
	packet->ciaddr=read_be32(bootp+12);packet->yiaddr=read_be32(bootp+16);
	packet->siaddr=read_be32(bootp+20);packet->giaddr=read_be32(bootp+24);
	if(packet->giaddr)return EBADMSG;
	memcpy(packet->chaddr,bootp+28,sizeof(packet->chaddr));
	memcpy(packet->sname,bootp+44,sizeof(packet->sname));
	memcpy(packet->file,bootp+108,sizeof(packet->file));
	if((r=parse_options(packet,bootp+BOOTP_HEADER,
		bootp_length-BOOTP_HEADER,true,true)))return r;
	for(size_t i=0;i<packet->count;i++){
		const dhcp_option*option=&packet->options[i];
		if(option->code!=52)continue;
		if(option->length!=1||++overloads!=1)return EBADMSG;
		overload=option->data;
	}
	if(overload){
		if(!*overload||*overload>3U)return EBADMSG;
		if(*overload&1U)if((r=parse_options(packet,
			(const uint8_t*)packet->file,sizeof(packet->file),false,
			false)))return r;
		if(*overload&2U)if((r=parse_options(packet,
			(const uint8_t*)packet->sname,sizeof(packet->sname),false,
			false)))return r;
	}
	if(source)*source=src;
	if(destination)*destination=dst;
	return 0;
}

static int append_option(uint8_t*out,size_t capacity,size_t*at,uint8_t code,
	const void*data,size_t length){
	if(length>255||*at+2+length>capacity)return ENOSPC;
	out[(*at)++]=code;out[(*at)++]=(uint8_t)length;
	memcpy(out+*at,data,length);*at+=length;
	return 0;
}

int dhcp_server_packet_build(uint8_t*out,size_t capacity,size_t*length,
	const dhcp_server*server,const dhcp_packet*request,uint32_t yiaddr,
	uint32_t source,uint32_t destination,uint8_t type,uint32_t lease_seconds){
	uint8_t*ip=out,*udp=out+IPV4_HEADER,*bootp=udp+UDP_HEADER;
	uint32_t broadcast=server->config.broadcast;
	uint8_t mask[4],server_id[4],broadcast_value[4],lease[4];
	uint8_t dns[8*4],ntp[8*4];
	uint8_t router[4];
	size_t at=BOOTP_HEADER,dns_length=server->config.ndns*4;
	size_t ntp_length=server->config.nntp*4,total;
	bool inform=type==DHCP_ACK&&!yiaddr;
	if(!out||!length||!server||!request||capacity<IPV4_HEADER+UDP_HEADER+
	   BOOTP_HEADER+64)return ENOSPC;
	memset(out,0,IPV4_HEADER+UDP_HEADER+BOOTP_HEADER);
	bootp[0]=2;bootp[1]=1;bootp[2]=6;
	write_be32(bootp+4,request->xid);
	write_be16(bootp+10,request->flags);
	write_be32(bootp+16,yiaddr);
	write_be32(bootp+20,server->config.address);
	memcpy(bootp+28,request->chaddr,request->hlen>sizeof(request->chaddr)?
		sizeof(request->chaddr):request->hlen);
	memcpy(bootp+BOOTP_COOKIE_OFFSET,(const uint8_t[]){99,130,83,99},4);
	write_be32(mask,(server->config.prefix==32?UINT32_MAX:
		UINT32_MAX<<(32-server->config.prefix)));
	write_be32(server_id,server->config.address);
	write_be32(broadcast_value,broadcast);
	for(size_t i=0;i<server->config.ndns;i++)
		write_be32(dns+i*4,server->config.dns[i]);
	for(size_t i=0;i<server->config.nntp;i++)
		write_be32(ntp+i*4,server->config.ntp[i]);
	if(server->config.has_router)write_be32(router,server->config.router);
	if(append_option(bootp,capacity-(size_t)(bootp-out),&at,53,&type,1))
		return ENOSPC;
	if(append_option(bootp,capacity-(size_t)(bootp-out),&at,54,server_id,4))
		return ENOSPC;
	if(type!=DHCP_NAK&&!inform){
		write_be32(lease,lease_seconds);
		if(append_option(bootp,capacity-(size_t)(bootp-out),&at,51,lease,4))
			return ENOSPC;
		if(lease_seconds!=DHCPD_LEASE_INFINITE){
			uint8_t renew[4],rebind[4];
			write_be32(renew,lease_seconds/2);
			write_be32(rebind,(uint32_t)((uint64_t)lease_seconds*7/8));
			if(append_option(bootp,capacity-(size_t)(bootp-out),&at,58,
				renew,4)||append_option(bootp,capacity-
				(size_t)(bootp-out),&at,59,rebind,4))return ENOSPC;
		}
	}
	if(type!=DHCP_NAK){
		if(append_option(bootp,capacity-(size_t)(bootp-out),&at,1,mask,4))
			return ENOSPC;
		if(server->config.has_router&&append_option(bootp,
			capacity-(size_t)(bootp-out),&at,3,router,4))return ENOSPC;
		if(dns_length&&append_option(bootp,capacity-(size_t)(bootp-out),
			&at,6,dns,dns_length))return ENOSPC;
		if(server->config.domain[0]&&append_option(bootp,capacity-
			(size_t)(bootp-out),&at,15,server->config.domain,
			strlen(server->config.domain)))return ENOSPC;
		if(ntp_length&&append_option(bootp,capacity-(size_t)(bootp-out),
			&at,42,ntp,ntp_length))return ENOSPC;
		if(server->config.mtu){
			uint8_t mtu[2];
			write_be16(mtu,(uint16_t)server->config.mtu);
			if(append_option(bootp,capacity-(size_t)(bootp-out),&at,26,
				mtu,2))return ENOSPC;
		}
		if(broadcast&&append_option(bootp,capacity-
			(size_t)(bootp-out),&at,28,broadcast_value,4))return ENOSPC;
	}
	if(at>=capacity-(size_t)(bootp-out))return ENOSPC;
	bootp[at++]=255;
	total=IPV4_HEADER+UDP_HEADER+at;
	if(total>capacity||total>UINT16_MAX)return ENOSPC;
	ip[0]=0x45;write_be16(ip+2,(uint16_t)total);ip[8]=64;ip[9]=IPPROTO_UDP;
	write_be32(ip+12,source);write_be32(ip+16,destination);
	write_be16(ip+10,checksum(ip,IPV4_HEADER,0));
	write_be16(udp,67);write_be16(udp+2,68);
	write_be16(udp+4,(uint16_t)(UDP_HEADER+at));
	{
		uint16_t check=udp_checksum(source,destination,udp,UDP_HEADER+at);
		write_be16(udp+6,check?check:0xffff);
	}
	*length=total;
	return 0;
}
