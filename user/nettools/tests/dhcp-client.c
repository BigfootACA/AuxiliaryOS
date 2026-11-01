/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<linux/if_ether.h>
#include<netinet/in.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>
#include"../dhcpd/dhcpd.h"
#include"../netd/netd.h"
#include"tests.h"

#define IPV4_HEADER 20U
#define UDP_HEADER 8U
#define BOOTP_HEADER 240U
#define TEST_NOW 100000ULL

static unsigned published;
static char published_event[16];
static int arp_open_error,arp_probe_error,arp_check_error;
static bool arp_conflict;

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

static uint16_t checksum(const uint8_t*data,size_t length){
	uint32_t sum=0;
	while(length>1){
		sum+=read_be16(data);data+=2;length-=2;
	}
	if(length)sum+=(uint16_t)data[0]<<8;
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return (uint16_t)~sum;
}

static int add_option(uint8_t*options,size_t capacity,size_t*at,
	uint8_t code,const void*data,size_t length){
	if(length>255||*at+2+length>capacity)return ENOBUFS;
	options[(*at)++]=code;options[(*at)++]=(uint8_t)length;
	memcpy(options+*at,data,length);*at+=length;
	return 0;
}

static size_t reply_packet(uint8_t*packet,size_t capacity,uint32_t xid,
	const uint8_t*hardware,uint32_t source,uint32_t destination,
	uint32_t yiaddr,const uint8_t*options,size_t options_length){
	uint8_t*ip=packet,*udp=ip+IPV4_HEADER,*bootp=udp+UDP_HEADER;
	size_t length=IPV4_HEADER+UDP_HEADER+BOOTP_HEADER;
	if(capacity<length+options_length+1)return 0;
	memset(packet,0,length+options_length+1);
	memcpy(bootp+28,hardware,6);
	memcpy(bootp+236,(const uint8_t[]){99,130,83,99},4);
	bootp[0]=2;bootp[1]=1;bootp[2]=6;
	write_be32(bootp+4,xid);write_be32(bootp+16,yiaddr);
	memcpy(bootp+BOOTP_HEADER,options,options_length);
	length+=options_length;bootp[BOOTP_HEADER+options_length]=255;
	length++;
	ip[0]=0x45;write_be16(ip+2,(uint16_t)length);
	ip[8]=64;ip[9]=IPPROTO_UDP;
	write_be32(ip+12,source);write_be32(ip+16,destination);
	write_be16(ip+10,checksum(ip,IPV4_HEADER));
	write_be16(udp,67);write_be16(udp+2,68);
	write_be16(udp+4,(uint16_t)(UDP_HEADER+BOOTP_HEADER+options_length+1));
	return length;
}

static void base_client(dhcp_client*c){
	memset(c,0,sizeof(*c));
	c->socket=-1;c->arp_socket=-1;
	c->hardware_len=6;
	memcpy(c->hardware,(const uint8_t[]){0x02,0,0,0x12,0x34,0x56},6);
	c->xid=0x12345678;
	strlcpy(c->state,"selecting",sizeof(c->state));
}

static int base_options(uint8_t*options,size_t capacity,size_t*length,
	uint32_t seconds){
	uint8_t mask[4]={255,255,255,0};
	uint8_t server[4]={192,0,2,1};
	uint8_t routers[4]={192,0,2,1};
	uint8_t dns[4]={192,0,2,53};
	uint8_t lease[4];
	uint8_t type=DHCP_ACK;
	*length=0;
	write_be32(lease,seconds);
	if(add_option(options,capacity,length,53,&type,1)||
	   add_option(options,capacity,length,54,server,4)||
	   add_option(options,capacity,length,51,lease,4)||
	   add_option(options,capacity,length,1,mask,4)||
	   add_option(options,capacity,length,3,routers,4)||
	   add_option(options,capacity,length,6,dns,4))return EINVAL;
	return 0;
}

static int parse_options(uint8_t*packet,size_t capacity,dhcp_client*c,
	uint8_t*options,size_t options_length,dhcp_packet*parsed){
	size_t length=reply_packet(packet,capacity,c->xid,c->hardware,
		0xc0000201U,0xffffffffU,0xc000020aU,options,options_length);
	if(!length)return ENOSPC;
	return dhcp_packet_parse(packet,length,c,parsed);
}

static int apply_base(dhcp_client*c,dhcp_lease*lease){
	static uint8_t options[512],packet[4096];
	static dhcp_packet parsed;
	size_t length;
	int r;
	if((r=base_options(options,sizeof(options),&length,1000)))return r;
	if((r=parse_options(packet,sizeof(packet),c,options,length,&parsed)))return r;
	return dhcp_options_apply_at(NULL,c,&parsed,lease,TEST_NOW);
}

static int test_basic_lease(void){
	static dhcp_client c;
	static dhcp_lease lease;
	struct test_result r={0};
	base_client(&c);
	test_check(&r,!apply_base(&c,&lease),"apply a complete DHCP lease");
	test_check(&r,!strcmp(lease.address,"192.0.2.10")&&lease.prefix==24,
		"format the assigned address and parse the subnet mask");
	test_check(&r,!strcmp(lease.broadcast,"192.0.2.255"),
		"derive the broadcast address from the network mask");
	test_check(&r,!strcmp(lease.server,"192.0.2.1")&&lease.nrouters==1&&
		!strcmp(lease.routers[0],"192.0.2.1")&&lease.ndns==1&&
		!strcmp(lease.dns[0],"192.0.2.53"),
		"parse server, router and DNS addresses");
	test_check(&r,lease.renew_ms==TEST_NOW+500000&&
		lease.rebind_ms==TEST_NOW+875000&&
		lease.expire_ms==TEST_NOW+1000000&&!lease.infinite,
		"derive bounded T1, T2 and expiry deadlines");
	return (int)r.failed;
}

static int test_transaction_checks(void){
	static uint8_t options[512],packet[4096];
	static dhcp_client c;
	static dhcp_packet parsed;
	size_t length,packet_length;
	struct test_result r={0};
	base_client(&c);
	base_options(options,sizeof(options),&length,60);
	packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
		0xc0000201U,0xffffffffU,0xc000020aU,options,length);
	c.xid++;
	test_check(&r,dhcp_packet_parse(packet,packet_length,&c,&parsed)==ESTALE,
		"reject a reply with another transaction ID");
	base_client(&c);
	base_options(options,sizeof(options),&length,60);
	packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
		0xc0000201U,0xffffffffU,0xc000020aU,options,length);
	c.hardware[5]++;
	test_check(&r,dhcp_packet_parse(packet,packet_length,&c,&parsed)==ESTALE,
		"reject a reply for another hardware address");
	base_client(&c);
	test_check(&r,parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)==0,"accept a reply for the active transaction");
	{
		uint8_t*giaddr=packet+IPV4_HEADER+UDP_HEADER+24;
		write_be32(giaddr,0xc0000201U);
		test_check(&r,!dhcp_packet_parse(packet,packet_length,&c,&parsed)&&
			parsed.giaddr==0xc0000201U,
			"accept a reply relayed through a DHCP relay");
		write_be32(giaddr,0);
	}
	{
		uint8_t type=DHCP_ACK,other=DHCP_NAK;
		length=0;
		add_option(options,sizeof(options),&length,53,&type,1);
		add_option(options,sizeof(options),&length,53,&other,1);
		test_check(&r,parse_options(packet,sizeof(packet),&c,options,length,
			&parsed)==0&&dhcp_packet_message_type(&parsed,&type)==EBADMSG,
			"reject conflicting duplicate message types");
		length=0;
		add_option(options,sizeof(options),&length,53,&type,1);
		add_option(options,sizeof(options),&length,53,&type,1);
		test_check(&r,parse_options(packet,sizeof(packet),&c,options,length,
			&parsed)==0&&dhcp_packet_message_type(&parsed,&type)==EBADMSG,
			"reject duplicate message types even when they agree");
		length=0;
		add_option(options,sizeof(options),&length,53,NULL,0);
		test_check(&r,parse_options(packet,sizeof(packet),&c,options,length,
			&parsed)==0&&dhcp_packet_message_type(&parsed,&type)==EBADMSG,
			"reject a zero-length message type");
	}
	return (int)r.failed;
}

static int response_from(uint8_t type,uint32_t server,uint32_t address,
	dhcp_client*c,dhcp_packet*parsed){
	static uint8_t options[512],packet[4096];
	uint8_t server_bytes[4],lease[4]={0,0,0,60};
	size_t length=0;
	write_be32(server_bytes,server);
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server_bytes,4);
	if(type==DHCP_ACK){
		add_option(options,sizeof(options),&length,51,lease,4);
		add_option(options,sizeof(options),&length,1,
			(const uint8_t[]){255,255,255,0},4);
	}
	return parse_options(packet,sizeof(packet),c,options,length,parsed)||
		address!=0xc000020aU;
}

static int test_response_authority(void){
	static dhcpd d;
	static dhcp_client c;
	static dhcp_packet parsed;
	struct test_result r={0};
	base_client(&c);
	c.selected_server=0xc0000201U;
	c.offered=c.requested=0xc000020aU;
	strlcpy(c.state,"requesting",sizeof(c.state));
	if(!response_from(DHCP_ACK,0xc0000202U,0xc000020aU,&c,&parsed))
		dhcp_client_handle(&d,&c,&parsed,DHCP_ACK);
	test_check(&r,c.selected_server==0xc0000201U&&
		!strcmp(c.state,"requesting")&&!c.lease_valid,
		"ignore an ACK from a server other than the selected offer");
	base_client(&c);
	c.selected_server=0xc0000201U;
	c.offered=c.requested=0xc000020aU;
	strlcpy(c.state,"requesting",sizeof(c.state));
	if(!response_from(DHCP_NAK,0xc0000202U,0xc000020aU,&c,&parsed))
		dhcp_client_handle(&d,&c,&parsed,DHCP_NAK);
	test_check(&r,c.selected_server==0xc0000201U&&
		!strcmp(c.state,"requesting"),
		"ignore a NAK from a server other than the selected offer");
	base_client(&c);
	c.selected_server=0xc0000201U;
	c.requested=c.offered=0xc000020aU;
	strlcpy(c.state,"rebinding",sizeof(c.state));
	if(!response_from(DHCP_ACK,0xc0000202U,0xc000020aU,&c,&parsed))
		dhcp_client_handle(&d,&c,&parsed,DHCP_ACK);
	test_check(&r,c.selected_server==0xc0000202U&&
		!strcmp(c.state,"probing"),
		"accept a changed server only while rebinding");
	base_client(&c);
	c.offered=c.requested=0xc000020aU;
	strlcpy(c.state,"requesting",sizeof(c.state));
	if(!response_from(DHCP_ACK,0xe0000001U,0xc000020aU,&c,&parsed))
		dhcp_client_handle(&d,&c,&parsed,DHCP_ACK);
	test_check(&r,!c.lease_valid&&!strcmp(c.state,"requesting")&&
		!c.selected_server,
		"ignore an ACK without a unicast server identifier");
	return (int)r.failed;
}

static int optional_lease(uint8_t*options,size_t capacity,
	size_t*length,bool server,bool lease,bool mask){
	uint8_t bytes[4]={255,255,255,0};
	uint32_t seconds=60;
	uint8_t type=DHCP_ACK;
	*length=0;
	if(add_option(options,capacity,length,53,&type,1))return EINVAL;
	if(server){
		write_be32(bytes,0xc0000201U);
		if(add_option(options,capacity,length,54,bytes,4))return EINVAL;
	}
	if(lease){
		write_be32(bytes,seconds);
		if(add_option(options,capacity,length,51,bytes,4))return EINVAL;
	}
	if(mask&&add_option(options,capacity,length,1,
		(const uint8_t[]){255,255,255,0},4))return EINVAL;
	return 0;
}

static int test_required_options(void){
	static uint8_t options[512],packet[4096];
	static dhcp_client c;
	static dhcp_packet parsed;
	static dhcp_lease lease;
	size_t length;
	struct test_result r={0};
	base_client(&c);
	optional_lease(options,sizeof(options),&length,false,true,true);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"require a server identifier");
	optional_lease(options,sizeof(options),&length,true,false,true);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"require a lease lifetime");
	optional_lease(options,sizeof(options),&length,true,true,false);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"require a mask for a new address");
	c.lease_valid=true;c.lease.address_raw=0xc000020aU;c.lease.prefix=24;
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&!dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)&&lease.prefix==24,
		"retain a known prefix when a renewal omits the mask");
	c.lease_valid=false;
	length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,0xc0000201U,
		0xffffffffU,0,options,length);
	test_check(&r,length&&!dhcp_packet_parse(packet,length,&c,&parsed)&&
		dhcp_options_apply_at(NULL,&c,&parsed,&lease,TEST_NOW)==EBADMSG,
		"reject a lease without an assigned address");
	return (int)r.failed;
}

static int offer_address(uint32_t yiaddr,uint32_t mask,bool have_mask,
	dhcp_lease*lease){
	static uint8_t options[512],packet[4096];
	static dhcp_client c;
	static dhcp_packet parsed;
	uint8_t type=DHCP_ACK,server[4]={192,0,2,1},lease_time[4],mask_bytes[4];
	size_t length=0,packet_length;
	base_client(&c);
	write_be32(lease_time,60);write_be32(mask_bytes,mask);
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	if(have_mask)add_option(options,sizeof(options),&length,1,mask_bytes,4);
	packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
		0xc0000201U,0xffffffffU,yiaddr,options,length);
	if(!packet_length||dhcp_packet_parse(packet,packet_length,&c,&parsed))
		return EINVAL;
	return dhcp_options_apply_at(NULL,&c,&parsed,lease,TEST_NOW);
}

static int test_address_validation(void){
	static dhcpd d;
	static dhcp_client c;
	static dhcp_packet parsed;
	static dhcp_lease lease;
	static uint8_t options[512],packet[4096];
	size_t length,packet_length;
	struct test_result r={0};
	test_check(&r,!offer_address(0xc000020aU,0xffffff00U,true,&lease),
		"accept a usable host address");
	test_check(&r,offer_address(0x7f000001U,0xffffff00U,true,&lease)==
		EBADMSG,"reject a loopback lease address");
	test_check(&r,offer_address(0xe0000001U,0xffffff00U,true,&lease)==
		EBADMSG,"reject a multicast lease address");
	test_check(&r,offer_address(0xf0000001U,0xffffff00U,true,&lease)==
		EBADMSG,"reject a class E lease address");
	test_check(&r,offer_address(0xc0000200U,0xffffff00U,true,&lease)==
		EBADMSG,"reject the network address of the leased prefix");
	test_check(&r,offer_address(0xc00002ffU,0xffffff00U,true,&lease)==
		EBADMSG,"reject the broadcast address of the leased prefix");
	test_check(&r,offer_address(0xc000020aU,0,true,&lease)==EBADMSG,
		"reject a zero prefix length");
	test_check(&r,!offer_address(0xc0000200U,0xfffffffeU,true,&lease)&&
		!offer_address(0xc0000201U,0xfffffffeU,true,&lease),
		"accept both addresses of a point-to-point /31 prefix");
	test_check(&r,offer_address(0xc0000200U,0xfffffffcU,true,&lease)==
		EBADMSG&&offer_address(0xc0000203U,0xfffffffcU,true,&lease)==
		EBADMSG,
		"keep rejecting network and broadcast addresses of a /30 prefix");
	base_client(&c);
	c.selected_server=0xc0000201U;
	c.offered=c.requested=0xc000020aU;
	strlcpy(c.state,"requesting",sizeof(c.state));
	base_options(options,sizeof(options),&length,60);
	packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
		0xc0000201U,0xffffffffU,0xc0000200U,options,length);
	test_check(&r,packet_length&&!dhcp_packet_parse(packet,packet_length,&c,
		&parsed),"parse an ACK offering the network address");
	dhcp_client_handle(&d,&c,&parsed,DHCP_ACK);
	test_check(&r,!c.lease_valid&&!strcmp(c.state,"requesting"),
		"ignore an ACK offering the network address");
	return (int)r.failed;
}

static int test_routes(void){
	static uint8_t options[512],packet[4096];
	uint8_t type=DHCP_ACK,server[4]={192,0,2,1},lease_time[4],mask[4];
	uint8_t router[4]={192,0,2,254};
	uint8_t routes[]={24,192,0,2,192,0,2,1};
	uint8_t defaults[]={0,192,0,2,1,24,198,51,100,192,0,2,1};
	uint8_t prefix25[]={25,192,0,2,128,192,0,2,1};
	static dhcp_client c;
	static dhcp_packet parsed;
	static dhcp_lease lease;
	size_t length;
	struct test_result r={0};
	base_client(&c);
	write_be32(lease_time,60);write_be32(mask,0xffffff00U);
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,3,router,4);
	add_option(options,sizeof(options),&length,121,routes,sizeof(routes));
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&!dhcp_options_apply_at(NULL,&c,&parsed,&lease,TEST_NOW)&&
		lease.nroutes==1&&lease.nrouters==0&&
		!strcmp(lease.routes[0],"192.0.2.0/24")&&
		!strcmp(lease.gateways[0],"192.0.2.1"),
		"use classless routes and suppress option 3 without a default");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,121,defaults,sizeof(defaults));
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&!dhcp_options_apply_at(NULL,&c,&parsed,&lease,TEST_NOW)&&
		lease.nroutes==2&&!strcmp(lease.routes[0],"198.51.100.0/24")&&
		!strcmp(lease.routes[1],"0.0.0.0/0"),
		"accept a classless default after a specific route");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,121,prefix25,sizeof(prefix25));
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&!dhcp_options_apply_at(NULL,&c,&parsed,&lease,TEST_NOW)&&
		lease.nroutes==1&&!strcmp(lease.routes[0],"192.0.2.128/25"),
		"parse a classless route whose mask is not a byte boundary");
	return (int)r.failed;
}

static int test_parser_bounds(void){
	static uint8_t options[512],packet[4096];
	uint8_t type=DHCP_ACK,server[4]={192,0,2,1},lease_time[4],mask[4];
	uint8_t zero=0,overload=3,cross[]={24,192,0,2,1};
	static dhcp_client c;
	static dhcp_packet parsed;
	static dhcp_lease lease;
	size_t length,file_length,packet_length;
	struct test_result r={0};
	base_client(&c);
	write_be32(lease_time,60);write_be32(mask,0xffffff00U);
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,6,&zero,0);
	add_option(options,sizeof(options),&length,6,&zero,0);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&!dhcp_options_apply_at(NULL,&c,&parsed,&lease,TEST_NOW)&&
		lease.ndns==0,"accept empty address lists, length and all");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,0);
	add_option(options,sizeof(options),&length,53,&type,1);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"reject a zero-length scalar before its twin");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,121,cross,sizeof(cross));
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"reject a classless route that ends mid entry");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,121,
		(const uint8_t[]){0,192,0,2,1,0,192,0,2,1},10);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"reject two classless default routes");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,52,&zero,0);
	packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
		0xc0000201U,0xffffffffU,0xc000020aU,options,length);
	test_check(&r,packet_length&&dhcp_packet_parse(packet,packet_length,&c,
		&parsed)==EBADMSG,"reject an empty overload declaration");
	{
		uint8_t four=4;
		length=0;
		add_option(options,sizeof(options),&length,53,&type,1);
		add_option(options,sizeof(options),&length,52,&four,1);
		packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
			0xc0000201U,0xffffffffU,0xc000020aU,options,length);
		test_check(&r,packet_length&&dhcp_packet_parse(packet,packet_length,
			&c,&parsed)==EBADMSG,
			"reject an overload flag that names no field");
	}
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,52,&overload,1);
	packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
		0xc0000201U,0xffffffffU,0xc000020aU,options,length);
	memset(packet+IPV4_HEADER+UDP_HEADER+44,0,64);
	file_length=0;
	add_option(options,sizeof(options),&file_length,52,&overload,1);
	memcpy(packet+IPV4_HEADER+UDP_HEADER+44,options,file_length);
	test_check(&r,packet_length&&dhcp_packet_parse(packet,packet_length,&c,
		&parsed)==EBADMSG,"reject an overload declaration in sname");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,119,
		(const uint8_t[]){3,'a','b','c'},4);
	add_option(options,sizeof(options),&length,119,
		(const uint8_t[]){0,2,'d','e',0},5);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&!dhcp_options_apply_at(NULL,&c,&parsed,&lease,TEST_NOW)&&
		lease.nsearch==2&&!strcmp(lease.search[0],"abc")&&
		!strcmp(lease.search[1],"de"),
		"join a search name split across option 119 instances");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,119,
		(const uint8_t[]){2,'a','b',3,'c'},5);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"reject a search list that ends in a label");
	return (int)r.failed;
}

static int test_malformed(void){
	static uint8_t options[512],packet[4096];
	uint8_t type=DHCP_ACK,server[4]={192,0,2,1},lease_time[4],mask[4];
	uint8_t overload=1;
	static dhcp_client c;
	static dhcp_packet parsed;
	static dhcp_lease lease;
	size_t length,file_length,packet_length;
	struct test_result r={0};
	base_client(&c);
	write_be32(lease_time,60);write_be32(mask,0xffffff00U);
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,54,server,3);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"reject conflicting duplicate scalar options");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,121,
		(const uint8_t[]){24,192,0,2},4);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"reject a truncated classless route");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,119,
		(const uint8_t[]){0xc0,0},2);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==EBADMSG,"reject a looping domain-name compression pointer");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,52,&overload,1);
	packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
		0xc0000201U,0xffffffffU,0xc000020aU,options,length);
	test_check(&r,packet_length&&!dhcp_packet_parse(packet,packet_length,
		&c,&parsed),"accept an overload option");
	file_length=0;
	add_option(options,sizeof(options),&file_length,54,server,4);
	add_option(options,sizeof(options),&file_length,51,lease_time,4);
	add_option(options,sizeof(options),&file_length,1,mask,4);
	memcpy(packet+IPV4_HEADER+UDP_HEADER+108,options,file_length);
	packet[IPV4_HEADER+UDP_HEADER+108+file_length]=255;
	test_check(&r,!dhcp_packet_parse(packet,packet_length,&c,&parsed)&&
		!dhcp_options_apply_at(NULL,&c,&parsed,&lease,TEST_NOW)&&
		lease.prefix==24,"read required options from the overloaded file field");
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,52,&overload,1);
	add_option(options,sizeof(options),&length,52,&overload,1);
	test_check(&r,parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)==EBADMSG,"reject duplicate overload declarations");

	{
		uint8_t truncated[]={54,4,192};
		packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
			0xc0000201U,0xffffffffU,0xc000020aU,truncated,
			sizeof(truncated));
		test_check(&r,packet_length&&dhcp_packet_parse(packet,packet_length,
			&c,&parsed)==EBADMSG,"reject a truncated TLV");
	}

	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,52,&overload,1);
	packet_length=reply_packet(packet,sizeof(packet),c.xid,c.hardware,
		0xc0000201U,0xffffffffU,0xc000020aU,options,length);
	file_length=0;
	add_option(options,sizeof(options),&file_length,52,&overload,1);
	memcpy(packet+IPV4_HEADER+UDP_HEADER+108,options,file_length);
	test_check(&r,packet_length&&dhcp_packet_parse(packet,packet_length,
		&c,&parsed)==EBADMSG,"reject a nested overload declaration");
	return (int)r.failed;
}

static int test_option_overflow(void){
	static uint8_t options[1024],packet[4096];
	uint8_t type=DHCP_ACK,server[4]={192,0,2,1},lease_time[4],mask[4];
	static dhcp_client c;
	static dhcp_packet parsed;
	static dhcp_lease lease;
	uint8_t domains[21],routes[33*6];
	size_t length;
	struct test_result r={0};
	base_client(&c);
	write_be32(lease_time,60);write_be32(mask,0xffffff00U);
	for(size_t i=0;i<7;i++){
		domains[i*3]=1;domains[i*3+1]=(uint8_t)('a'+i);domains[i*3+2]=0;
	}
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,119,domains,sizeof(domains));
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
		TEST_NOW)==ENOSPC,"bound concatenated option 119 domains");
	for(size_t i=0;i<33;i++){
		routes[i*6]=8;routes[i*6+1]=10;routes[i*6+2]=192;
		routes[i*6+3]=0;routes[i*6+4]=2;routes[i*6+5]=1;
	}
	{
		static const uint8_t compressed[]={
			3,'d','n','s',4,'t','e','s','t',0,0xc0,0,
		};
		length=0;
		add_option(options,sizeof(options),&length,53,&type,1);
		add_option(options,sizeof(options),&length,54,server,4);
		add_option(options,sizeof(options),&length,51,lease_time,4);
		add_option(options,sizeof(options),&length,1,mask,4);
		add_option(options,sizeof(options),&length,119,compressed,
			sizeof(compressed));
		test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
			&parsed)&&!dhcp_options_apply_at(NULL,&c,&parsed,&lease,
			TEST_NOW)&&lease.nsearch==2&&
			!strcmp(lease.search[0],"dns.test")&&
			!strcmp(lease.search[1],"dns.test"),
			"decode a compressed domain name in place");
	}
	length=0;
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,lease_time,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	add_option(options,sizeof(options),&length,121,routes,20*6);
	add_option(options,sizeof(options),&length,121,routes+20*6,13*6);
	test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
		&parsed),"parse concatenated option 121 routes");
	{
		int applied=dhcp_options_apply_at(NULL,&c,&parsed,&lease,TEST_NOW);
		test_check(&r,applied==ENOSPC,
			"bound concatenated option 121 routes");
	}
	return (int)r.failed;
}

static int test_lease_store(void){
	static dhcpd d;
	static dhcp_client c,stored;
	struct timespec wall;
	char json[1024];
	uint64_t wall_now;
	struct test_result r={0};
	base_client(&c);strlcpy(c.link,"test0",sizeof(c.link));
	c.lease_valid=true;c.lease.address_raw=0xc000020aU;
	strlcpy(c.lease.address,"192.0.2.10",sizeof(c.lease.address));
	c.lease.prefix=24;c.lease.server_raw=0xc0000201U;
	strlcpy(c.lease.server,"192.0.2.1",sizeof(c.lease.server));
	c.lease.acquired_ms=net_now_ms();c.lease.renew_ms=
		c.lease.acquired_ms+500000;
	c.lease.rebind_ms=c.lease.acquired_ms+875000;
	c.lease.expire_ms=c.lease.acquired_ms+1000000;
	dhcp_lease_clear(&c);
	test_check(&r,!dhcp_lease_save(&c),"save a complete lease record");
	base_client(&stored);strlcpy(stored.link,c.link,sizeof(stored.link));
	test_check(&r,!dhcp_lease_load(&stored)&&!stored.lease_valid&&
		stored.requested==c.lease.address_raw&&stored.lease.prefix==24&&
		stored.selected_server==c.lease.server_raw,
		"restore a lease candidate without trusting it as bound");
	stored.ifindex=1;
	test_check(&r,!dhcp_client_start(&d,&stored)&&
		!strcmp(stored.state,"init-reboot"),
		"enter INIT-REBOOT after a restart");
	stored.attempts=4;stored.deadline=0;
	(void)dhcp_client_poll(&d,&stored,UINT64_MAX);
	test_check(&r,!strcmp(stored.state,"selecting")&&!stored.requested,
		"fall back to discovery after a bounded INIT-REBOOT");
	dhcp_client_stop(&d,&stored,false);
	dhcp_lease_clear(&c);

	clock_gettime(CLOCK_REALTIME,&wall);
	wall_now=(uint64_t)wall.tv_sec*1000U+wall.tv_nsec/1000000U;
	snprintf(json,sizeof(json),"{\"version\":2,\"link\":\"test0\","
		"\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"server\":\"192.0.2.1\",\"infinite\":false,"
		"\"acquired_wall_ms\":%llu,\"duration_ms\":1000,"
		"\"renew_after_ms\":500,\"rebind_after_ms\":875}",
		0ULL);
	base_client(&stored);strlcpy(stored.link,c.link,sizeof(stored.link));
	test_check(&r,dhcp_lease_restore(&stored,json,strlen(json),5000,
		1000)==ESTALE,"reject an expired persisted lease");
	snprintf(json,sizeof(json),"{\"version\":2,\"link\":\"other\","
		"\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"server\":\"192.0.2.1\",\"infinite\":true,"
		"\"acquired_wall_ms\":%llu}",(unsigned long long)wall_now);
	test_check(&r,dhcp_lease_restore(&stored,json,strlen(json),wall_now,
		1000)==EINVAL,"reject a lease for another link");
	snprintf(json,sizeof(json),"{\"version\":2,\"link\":\"test0\","
		"\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"server\":\"192.0.2.1\",\"infinite\":false,"
		"\"acquired_wall_ms\":%llu,\"duration_ms\":1000000,"
		"\"renew_after_ms\":500000,\"rebind_after_ms\":875000}",
		500000ULL);
	test_check(&r,!dhcp_lease_restore(&stored,json,strlen(json),1000000,
		1000)&&stored.lease.renew_ms==1000&&
		stored.lease.rebind_ms==376000&&stored.lease.expire_ms==501000,
		"preserve the remaining lease lifetime across restart");
	snprintf(json,sizeof(json),"{\"version\":2,\"link\":\"test0\","
		"\"address\":\"224.0.0.1\",\"prefix\":24,"
		"\"server\":\"192.0.2.1\",\"infinite\":true,"
		"\"acquired_wall_ms\":%llu}",(unsigned long long)wall_now);
	test_check(&r,dhcp_lease_restore(&stored,json,strlen(json),wall_now,
		1000)==EINVAL,"reject a non-unicast persisted address");
	snprintf(json,sizeof(json),"{\"version\":2,\"link\":\"test0\","
		"\"address\":\"192.0.2.0\",\"prefix\":24,"
		"\"server\":\"192.0.2.1\",\"infinite\":true,"
		"\"acquired_wall_ms\":%llu}",(unsigned long long)wall_now);
	test_check(&r,dhcp_lease_restore(&stored,json,strlen(json),wall_now,
		1000)==EINVAL,"reject a persisted network address");
	return (int)r.failed;
}

static dhcp_client restore_client;

static int restore_times(uint64_t acquired,uint64_t wall,uint64_t now,
	int64_t duration,int64_t renew,int64_t rebind){
	char json[512];
	base_client(&restore_client);
	strlcpy(restore_client.link,"test0",sizeof(restore_client.link));
	restore_client.selected_server=0xc0000201U;
	restore_client.requested=0xc000020aU;
	restore_client.lease.acquired_ms=1;
	restore_client.lease.renew_ms=2;
	snprintf(json,sizeof(json),"{\"version\":2,\"link\":\"test0\","
		"\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"server\":\"192.0.2.1\",\"infinite\":false,"
		"\"acquired_wall_ms\":%llu,\"duration_ms\":%lld,"
		"\"renew_after_ms\":%lld,\"rebind_after_ms\":%lld}",
		(unsigned long long)acquired,(long long)duration,
		(long long)renew,(long long)rebind);
	return dhcp_lease_restore(&restore_client,json,strlen(json),wall,now);
}

static bool restore_untouched(void){
	return restore_client.selected_server==0xc0000201U&&
		restore_client.requested==0xc000020aU&&
		restore_client.lease.acquired_ms==1&&
		restore_client.lease.renew_ms==2&&
		!restore_client.lease_valid;
}

static int test_lease_times(void){
	struct test_result r={0};
	test_check(&r,restore_times(2000,1999,1000,1000,500,875)==EINVAL&&
		restore_untouched(),
		"discard an acquisition after the wall clock");
	test_check(&r,restore_times((uint64_t)INT64_MAX-1023,500,500,1000,
		500,875)==
		EINVAL&&restore_untouched(),
		"discard an acquisition across a wall-clock wrap");
	test_check(&r,restore_times(1,UINT64_MAX,1000,1000,500,875)==ESTALE&&
		restore_untouched(),
		"expire a lease whose elapsed time wrapped the clock range");
	test_check(&r,restore_times(1000,2000,1000,
		(int64_t)DHCPD_LEASE_MAX_MS+1,500,875)==EINVAL&&
		restore_untouched(),
		"reject an overflowing lease duration");
	test_check(&r,restore_times(1000,2000,1000,1000,
		(int64_t)DHCPD_LEASE_MAX_MS+1,875)==EINVAL&&
		restore_untouched(),
		"reject an overflowing renewal interval");
	test_check(&r,restore_times(1000,2000,1000,1000,500,
		(int64_t)DHCPD_LEASE_MAX_MS+1)==EINVAL&&
		restore_untouched(),
		"reject an overflowing rebind interval");
	return (int)r.failed;
}

static int test_state_timers(void){
	static dhcpd d;
	static dhcp_client c;
	struct test_result r={0};
	base_client(&c);
	c.started=true;c.socket=-1;c.lease_valid=true;
	c.lease.address_raw=0xc000020aU;c.lease.prefix=24;
	c.lease.renew_ms=1000;c.lease.rebind_ms=1750;
	c.lease.expire_ms=2000;c.selected_server=0xc0000201U;
	strlcpy(c.state,"bound",sizeof(c.state));
	dhcp_client_poll(&d,&c,1000);
	test_check(&r,!strcmp(c.state,"renewing"),
		"enter renewal at the T1 deadline");
	strlcpy(c.state,"bound",sizeof(c.state));
	dhcp_client_poll(&d,&c,1750);
	test_check(&r,!strcmp(c.state,"rebinding"),
		"enter rebinding at the T2 deadline");
	strlcpy(c.state,"bound",sizeof(c.state));
	dhcp_client_poll(&d,&c,2000);
	test_check(&r,!strcmp(c.state,"init")&&!c.lease_valid,
		"withdraw an expired one-second lease");
	base_client(&c);
	c.started=true;c.socket=-1;c.lease_valid=true;
	c.lease.infinite=true;c.lease.address_raw=0xc000020aU;
	c.lease.prefix=24;c.lease.server_raw=0xc0000201U;
	strlcpy(c.state,"bound",sizeof(c.state));
	dhcp_client_poll(&d,&c,UINT64_MAX);
	test_check(&r,!strcmp(c.state,"bound")&&c.lease_valid&&
		dhcp_client_next_deadline(&c)==UINT64_MAX,
		"never renew or rebind an infinite lease");
	base_client(&c);
	c.started=true;c.socket=-1;c.lease_valid=true;
	c.lease.infinite=true;c.lease.address_raw=0xc000020aU;
	c.lease.prefix=24;c.lease.server_raw=0xc0000201U;
	strlcpy(c.state,"bound",sizeof(c.state));
	test_check(&r,!dhcp_client_renew(&c)&&!strcmp(c.state,"renewing"),
		"start a renewal of an infinite lease");
	{
		uint64_t deadline=c.deadline;
		(void)dhcp_client_poll(&d,&c,deadline);
		test_check(&r,!strcmp(c.state,"renewing")&&
			c.deadline>deadline&&dhcp_client_next_deadline(&c)>deadline,
			"keep renewing an infinite lease without polling in a loop");
	}
	return (int)r.failed;
}

static int lease_with_times(uint32_t seconds,uint32_t t1,uint32_t t2,
	bool have_t1,bool have_t2,dhcp_lease*lease){
	static uint8_t options[512],packet[4096];
	static dhcp_client c;
	static dhcp_packet parsed;
	uint8_t type=DHCP_ACK;
	uint8_t server[4]={192,0,2,1},mask[4]={255,255,255,0},value[4];
	size_t length=0;
	int r;
	base_client(&c);
	write_be32(value,seconds);
	add_option(options,sizeof(options),&length,53,&type,1);
	add_option(options,sizeof(options),&length,54,server,4);
	add_option(options,sizeof(options),&length,51,value,4);
	add_option(options,sizeof(options),&length,1,mask,4);
	if(have_t1){
		write_be32(value,t1);
		add_option(options,sizeof(options),&length,58,value,4);
	}
	if(have_t2){
		write_be32(value,t2);
		add_option(options,sizeof(options),&length,59,value,4);
	}
	if((r=parse_options(packet,sizeof(packet),&c,options,length,&parsed)))
		return r;
	return dhcp_options_apply_at(NULL,&c,&parsed,lease,TEST_NOW);
}

static int test_timers(void){
	static dhcp_lease lease;
	struct test_result r={0};
	test_check(&r,!lease_with_times(1,0,0,false,false,&lease)&&
		lease.renew_ms==TEST_NOW+5000&&lease.rebind_ms==TEST_NOW+8750&&
		lease.expire_ms==TEST_NOW+10000,
		"clamp a one-second lease to the minimum lifetime");
	test_check(&r,!lease_with_times(2,0,0,false,false,&lease)&&
		lease.renew_ms==TEST_NOW+5000&&lease.rebind_ms==TEST_NOW+8750&&
		lease.expire_ms==TEST_NOW+10000,
		"clamp a two-second lease to the minimum lifetime");
	test_check(&r,!lease_with_times(30,0,0,false,false,&lease)&&
		lease.renew_ms==TEST_NOW+15000&&lease.rebind_ms==TEST_NOW+26250&&
		lease.expire_ms==TEST_NOW+30000,
		"keep a lease above the minimum lifetime unclamped");
	test_check(&r,!lease_with_times(10,2,5,true,true,&lease)&&
		lease.renew_ms==TEST_NOW+2000&&lease.rebind_ms==TEST_NOW+5000,
		"honor valid explicit T1 and T2 timers");
	test_check(&r,!lease_with_times(10,9,10,true,true,&lease)&&
		lease.renew_ms==TEST_NOW+5000&&lease.rebind_ms==TEST_NOW+8750,
		"normalize out-of-order T1 and T2 timers");
	test_check(&r,!lease_with_times(10000000,5000000,6000000,true,true,
		&lease)&&lease.renew_ms==TEST_NOW+5000000000ULL&&
		lease.rebind_ms==TEST_NOW+6000000000ULL&&
		lease.expire_ms==TEST_NOW+10000000000ULL,
		"preserve T1 and T2 values above 32-bit milliseconds");
	test_check(&r,!lease_with_times(DHCPD_LEASE_INFINITE,0,0,false,false,
		&lease)&&lease.infinite&&!lease.expire_ms&&!lease.renew_ms,
		"represent an infinite lease without timers");
	{
		static uint8_t options[512],packet[4096];
		uint8_t type=DHCP_ACK;
		uint8_t server[4]={192,0,2,1},mask[4]={255,255,255,0},value[4];
		static dhcp_client c;
		static dhcp_packet parsed;
		size_t length=0;
		base_client(&c);
		write_be32(value,2);
		add_option(options,sizeof(options),&length,53,&type,1);
		add_option(options,sizeof(options),&length,54,server,4);
		add_option(options,sizeof(options),&length,51,value,4);
		add_option(options,sizeof(options),&length,1,mask,4);
		test_check(&r,!parse_options(packet,sizeof(packet),&c,options,length,
			&parsed)&&dhcp_options_apply_at(NULL,&c,&parsed,&lease,
			UINT64_MAX-1000)==EOVERFLOW,
			"reject deadlines that overflow the monotonic clock");
	}
	return (int)r.failed;
}

static int test_wait_apply(void){
	static dhcpd d;
	static dhcp_client c;
	static dhcp_client stored;
	struct test_result r={0};
	base_client(&c);
	strlcpy(c.link,"test0",sizeof(c.link));
	published=0;published_event[0]=0;
	c.started=true;c.state_prop=-1;c.events=-1;
	strlcpy(c.state,"wait-apply",sizeof(c.state));
	c.lease.id=9;c.apply_lease_id=9;
	c.lease.address_raw=0xc000020aU;
	strlcpy(c.lease.address,"192.0.2.10",sizeof(c.lease.address));
	c.lease.prefix=24;c.lease.server_raw=0xc0000201U;
	strlcpy(c.lease.server,"192.0.2.1",sizeof(c.lease.server));
	c.lease.acquired_ms=net_now_ms();c.lease.infinite=true;
	strlcpy(c.apply_event,"bound",sizeof(c.apply_event));
	dhcp_lease_clear(&c);
	dhcp_client_apply(&d,&c,true,NULL);
	base_client(&stored);strlcpy(stored.link,c.link,sizeof(stored.link));
	test_check(&r,c.lease_valid&&!strcmp(c.state,"bound")&&
		!dhcp_lease_load(&stored)&&!stored.lease_valid&&
		stored.requested==c.lease.address_raw&&published==2&&
		!strcmp(published_event,"bound"),
		"install and persist a validated restart candidate");
	dhcp_lease_clear(&c);
	c.apply_lease_id++;
	strlcpy(c.state,"wait-apply",sizeof(c.state));
	published=0;
	dhcp_client_apply(&d,&c,true,NULL);
	test_check(&r,published==0&&!strcmp(c.state,"wait-apply"),
		"ignore an apply result for another lease");

	base_client(&c);
	c.started=true;c.state_prop=-1;c.events=-1;
	strlcpy(c.state,"wait-apply",sizeof(c.state));
	c.lease.id=10;c.apply_lease_id=10;c.had_lease=true;
	c.previous.address_raw=0xc000020aU;
	strlcpy(c.previous.address,"192.0.2.10",sizeof(c.previous.address));
	c.previous.prefix=24;
	strlcpy(c.previous.server,"192.0.2.1",sizeof(c.previous.server));
	c.lease.address_raw=0xc000020bU;
	strlcpy(c.lease.address,"192.0.2.11",sizeof(c.lease.address));
	dhcp_client_apply(&d,&c,false,"apply failed");
	test_check(&r,c.lease_valid&&c.lease.address_raw==0xc000020aU&&
		!strcmp(c.state,"bound")&&c.probing==false,
		"restore the previous usable lease when renewal apply fails");
	return (int)r.failed;
}

static int test_probe_errors(void){
	static dhcpd d;
	static dhcp_client c;
	struct test_result r={0};
	base_client(&c);
	c.started=true;c.socket=-1;c.lease_valid=true;
	c.lease.address_raw=0xc000020aU;c.lease.prefix=24;
	c.lease.server_raw=0xc0000201U;
	c.state_prop=c.events=-1;
	strlcpy(c.state,"probing",sizeof(c.state));
	arp_open_error=EIO;
	test_check(&r,dhcp_client_poll(&d,&c,1000)==EIO&&
		c.probe_deadline==2000,"back off after an ARP socket error");
	arp_open_error=0;
	test_check(&r,!dhcp_client_poll(&d,&c,1500)&&c.probe_deadline==2000,
		"wait for the probe retry deadline");
	arp_check_error=EIO;
	test_check(&r,dhcp_client_poll(&d,&c,2000)==EIO&&
		c.probe_deadline==3000,"back off after an ARP check error");
	arp_check_error=0;
	arp_probe_error=EIO;
	test_check(&r,dhcp_client_poll(&d,&c,3000)==EIO&&
		c.probe_deadline==4000,"back off after an ARP probe error");
	arp_probe_error=0;
	return (int)r.failed;
}

static uint32_t filter_run(const uint8_t*ip,size_t length){
	uint32_t a=0,x=0;
	size_t pc=0;
	for(size_t steps=0;steps<dhcp_reply_filter_len*4;steps++){
		const struct sock_filter*ins=&dhcp_reply_filter[pc];
		uint16_t code=ins->code;
		if(code==(BPF_LD|BPF_B|BPF_ABS)){
			if(ins->k>=length)return 0;
			a=ip[ins->k];
		}else if(code==(BPF_LD|BPF_H|BPF_ABS)){
			if((size_t)ins->k+2>length)return 0;
			a=read_be16(ip+ins->k);
		}else if(code==(BPF_LD|BPF_H|BPF_IND)){
			size_t at=(size_t)x+ins->k;
			if(at+2>length)return 0;
			a=read_be16(ip+at);
		}else if(code==(BPF_LDX|BPF_B|BPF_MSH)){
			if(ins->k>=length)return 0;
			x=(uint32_t)(ip[ins->k]&15U)*4U;
		}else if(code==(BPF_JMP|BPF_JEQ|BPF_K)){
			pc+=(size_t)(a==ins->k?ins->jt:ins->jf)+1;
			continue;
		}else if(code==(BPF_JMP|BPF_JSET|BPF_K)){
			pc+=(size_t)((a&ins->k)!=0?ins->jt:ins->jf)+1;
			continue;
		}else if(code==(BPF_RET|BPF_K))return ins->k;
		else return 0;
		pc++;
	}
	return 0;
}

static int test_privileges(void){
	struct test_result r={0};
	struct stat st;
	const char*target="/tmp/netd-store-target";
	const char*clients="/var/lib/netd/dhcp";
	pid_t pid;
	int status=0;
	if(geteuid())return 0;
	test_check(&r,!netd_prepare_state(),
		"prepare the lease store for the DHCP user");
	test_check(&r,!stat("/var/lib/netd",&st)&&st.st_uid==0&&
		(st.st_mode&0777)==0711&&
		!stat("/var/lib/netd/dhcp",&st)&&
		st.st_uid==NETD_DHCP_UID&&st.st_gid==NETD_DHCP_GID&&
		(st.st_mode&0777)==0700,
		"keep the parent root-owned and hand only the tree to the daemon");
	(void)rmdir("/var/lib/netd/dhcp/clients");
	(void)rmdir(clients);
	(void)unlink(clients);
	(void)rmdir(target);
	(void)mkdir(target,0755);
	test_check(&r,!symlink(target,clients),
		"plant a symlink where the lease directory belongs");
	test_check(&r,netd_prepare_state()==ELOOP&&!lstat(clients,&st)&&
		S_ISLNK(st.st_mode)&&!stat(target,&st)&&
		st.st_uid==0&&st.st_gid==0,
		"never chown through a symlink in the lease store");
	(void)unlink(clients);
	(void)rmdir(target);
	test_check(&r,!netd_prepare_state(),
		"restore the lease store after the link");
	pid=fork();
	if(pid==0){
		if(setgid(1000)<0||setuid(1000)<0)_exit(10);
		int fd=socket(AF_PACKET,SOCK_DGRAM|SOCK_CLOEXEC,htons(ETH_P_IP));
		_exit(fd<0&&errno==EPERM?0:11);
	}
	if(pid>0&&waitpid(pid,&status,0)==pid)
		test_check(&r,WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"deny packet sockets to an unprivileged user");
	status=0;
	pid=fork();
	if(pid==0){
		static dhcp_client c,loaded;
		struct stat st;
		gid_t group=NETD_DHCP_GID;
		if(setgroups(1,&group)<0||setgid(NETD_DHCP_GID)<0||
		   setuid(NETD_DHCP_UID)<0)_exit(12);
		if(geteuid()!=NETD_DHCP_UID||getegid()!=NETD_DHCP_GID)_exit(13);
		if(setuid(0)==0)_exit(14);
		if(dhcpd_store_prepare())_exit(15);
		base_client(&c);
		strlcpy(c.link,"store-test",sizeof(c.link));
		c.lease_valid=true;c.lease.address_raw=0xc000020aU;
		c.lease.prefix=24;c.lease.server_raw=0xc0000201U;
		strlcpy(c.lease.address,"192.0.2.10",sizeof(c.lease.address));
		strlcpy(c.lease.server,"192.0.2.1",sizeof(c.lease.server));
		c.lease.acquired_ms=net_now_ms();
		c.lease.renew_ms=c.lease.acquired_ms+5000;
		c.lease.rebind_ms=c.lease.acquired_ms+7000;
		c.lease.expire_ms=c.lease.acquired_ms+9000;
		if(dhcp_lease_save(&c))_exit(16);
		if(stat("/var/lib/netd/dhcp/clients",&st)<0||
		   st.st_uid!=NETD_DHCP_UID||st.st_gid!=NETD_DHCP_GID||
		   (st.st_mode&0777)!=0700)_exit(19);
		base_client(&loaded);
		strlcpy(loaded.link,c.link,sizeof(loaded.link));
		if(dhcp_lease_load(&loaded))_exit(17);
		if(dhcp_lease_clear(&c))_exit(18);
		_exit(0);
	}
	if(pid>0&&waitpid(pid,&status,0)==pid){
		if(!WIFEXITED(status)||WEXITSTATUS(status))
			printf("dhcp privilege child status: 0x%x\n",status);
		test_check(&r,WIFEXITED(status)&&WEXITSTATUS(status)==0,
			"use the DHCP service account for the lease store");
	}
	return (int)r.failed;
}

static int test_renew_backoff(void){
	static dhcpd d;
	static dhcp_client c;
	struct test_result r={0};
	base_client(&c);
	c.started=true;c.socket=-1;c.lease_valid=true;
	c.lease.address_raw=0xc000020aU;c.lease.prefix=24;
	c.lease.server_raw=0xc0000201U;
	c.lease.renew_ms=1000;c.lease.rebind_ms=400000;
	c.lease.expire_ms=800000;
	strlcpy(c.state,"bound",sizeof(c.state));
	dhcp_client_poll(&d,&c,1000);
	test_check(&r,!strcmp(c.state,"renewing")&&c.deadline==5000,
		"retry the first renewal after four seconds");
	dhcp_client_poll(&d,&c,5000);
	test_check(&r,c.deadline==13000,
		"double the renewal retry interval");
	dhcp_client_poll(&d,&c,13000);
	test_check(&r,c.deadline==29000,
		"double the renewal retry interval again");
	dhcp_client_poll(&d,&c,29000);
	test_check(&r,c.deadline==61000,
		"grow the renewal retry interval past thirty seconds");
	dhcp_client_poll(&d,&c,61000);
	test_check(&r,c.deadline==125000,
		"grow the renewal retry interval to one minute");
	dhcp_client_poll(&d,&c,125000);
	test_check(&r,c.deadline==189000,
		"keep the capped renewal retry interval");
	return (int)r.failed;
}

static int test_decline_backoff(void){
	static dhcpd d;
	static dhcp_client c;
	struct test_result r={0};
	base_client(&c);
	c.started=true;c.socket=-1;c.lease_valid=true;
	c.lease.address_raw=0xc000020aU;c.lease.prefix=24;
	c.lease.server_raw=0xc0000201U;
	c.offered=0xc000020aU;c.selected_server=0xc0000201U;
	c.probing=true;c.probe_deadline=1000;
	strlcpy(c.state,"probing",sizeof(c.state));
	arp_conflict=true;
	test_check(&r,dhcp_client_poll(&d,&c,5000)==0&&
		!strcmp(c.state,"init")&&!c.lease_valid,
		"restart discovery after declining a conflicted address");
	test_check(&r,c.deadline==15000&&
		dhcp_client_next_deadline(&c)==15000,
		"wait ten seconds after sending a DHCP decline");
	arp_conflict=false;
	return (int)r.failed;
}

static int test_renew_caps(void){
	static dhcpd d;
	static dhcp_client c;
	struct test_result r={0};
	base_client(&c);
	c.started=true;c.socket=-1;c.lease_valid=true;
	c.lease.address_raw=0xc000020aU;c.lease.prefix=24;
	c.lease.server_raw=0xc0000201U;
	c.lease.renew_ms=1000;c.lease.rebind_ms=3000;
	c.lease.expire_ms=40000;
	strlcpy(c.state,"bound",sizeof(c.state));
	dhcp_client_poll(&d,&c,1000);
	test_check(&r,!strcmp(c.state,"renewing")&&c.deadline==3000,
		"cap the renewal retry at the rebind deadline");
	dhcp_client_poll(&d,&c,3000);
	test_check(&r,!strcmp(c.state,"rebinding")&&c.deadline==11000,
		"continue the renewal backoff into rebinding");
	dhcp_client_poll(&d,&c,11000);
	test_check(&r,c.deadline==27000,
		"back off rebinding retries as well");
	dhcp_client_poll(&d,&c,27000);
	test_check(&r,c.deadline==40000,
		"cap the rebinding retry at the lease expiry");
	return (int)r.failed;
}

static int test_reply_filter(void){
	static uint8_t packet[IPV4_HEADER+UDP_HEADER+8];
	struct test_result r={0};
	memset(packet,0,sizeof(packet));
	packet[0]=0x45;
	packet[9]=IPPROTO_UDP;
	write_be16(packet+IPV4_HEADER+2,68);
	test_check(&r,filter_run(packet,sizeof(packet))!=0,
		"accept IPv4 UDP replies to the DHCP client port");
	write_be16(packet+IPV4_HEADER+2,67);
	test_check(&r,filter_run(packet,sizeof(packet))==0,
		"drop UDP traffic for other ports");
	write_be16(packet+IPV4_HEADER+2,68);
	packet[9]=IPPROTO_TCP;
	test_check(&r,filter_run(packet,sizeof(packet))==0,
		"drop non-UDP IPv4 traffic");
	packet[9]=IPPROTO_UDP;
	packet[6]=0x20;
	test_check(&r,filter_run(packet,sizeof(packet))==0,
		"drop fragmented IPv4 traffic");
	return (int)r.failed;
}

typedef struct rx_context{
	uint8_t packet[4096];
	size_t length;
	unsigned remaining;
	unsigned calls;
}rx_context;

static ssize_t rx_packet(void*private,void*buffer,size_t capacity){
	rx_context*context=private;
	context->calls++;
	if(!context->remaining){
		errno=EAGAIN;
		return -1;
	}
	context->remaining--;
	if(context->length>capacity){
		errno=EMSGSIZE;
		return -1;
	}
	memcpy(buffer,context->packet,context->length);
	return (ssize_t)context->length;
}

static int test_receive_burst(void){
	static dhcpd d;
	static dhcp_client c;
	static uint8_t options[512];
	static rx_context context;
	size_t options_length=0;
	struct test_result r={0};
	memset(&context,0,sizeof(context));
	base_client(&c);
	c.started=true;c.socket=-1;
	if(base_options(options,sizeof(options),&options_length,60))return 1;
	context.length=reply_packet(context.packet,sizeof(context.packet),
		c.xid,c.hardware,0xc0000201U,0xffffffffU,0xc000020aU,
		options,options_length);
	if(!context.length)return 1;
	context.remaining=40;
	test_check(&r,!dhcp_client_receive_burst(&d,&c,rx_packet,&context)&&
		context.calls==32&&context.remaining==8,
		"stop receiving after the 32-packet burst limit");
	test_check(&r,!dhcp_client_receive_burst(&d,&c,rx_packet,&context)&&
		context.remaining==0,
		"drain the remaining queued packets on the next poll");
	return (int)r.failed;
}

static const uint8_t*bootp_option(const uint8_t*packet,size_t length,
	uint8_t code,size_t*size){
	const uint8_t*bootp=packet+IPV4_HEADER+UDP_HEADER;
	size_t at=BOOTP_HEADER,available;
	if(length<BOOTP_HEADER+IPV4_HEADER+UDP_HEADER)return NULL;
	available=length-IPV4_HEADER-UDP_HEADER;
	while(at+1<available){
		uint8_t now=bootp[at++],option_size;
		if(now==0)continue;
		if(now==255)break;
		option_size=bootp[at++];
		if(at+option_size>available)break;
		if(now==code){
			if(size)*size=option_size;
			return bootp+at;
		}
		at+=option_size;
	}
	return NULL;
}

static bool has_server_option(const uint8_t*packet,size_t length,
	uint32_t server){
	size_t size=0;
	const uint8_t*value=bootp_option(packet,length,54,&size);
	return value&&size==4&&read_be32(value)==server;
}

static int test_request_wire(void){
	static dhcp_client c;
	static uint8_t packet[DHCPD_PACKET_MAX];
	size_t length=0;
	struct test_result r={0};
	base_client(&c);
	c.lease_valid=true;c.lease.address_raw=0xc000020aU;
	strlcpy(c.lease.server,"192.0.2.1",sizeof(c.lease.server));
	strlcpy(c.state,"renewing",sizeof(c.state));
	test_check(&r,!dhcp_packet_build_request(&c,DHCP_REQUEST,0,0,packet,
		sizeof(packet),&length)&&length>28,
		"build a renewal request");
	test_check(&r,length>=28&&read_be32(packet+12)==0xc000020aU&&
		read_be32(packet+16)==0xc0000201U,
		"write renewal source and server destination in network order");
	test_check(&r,length>=28&&read_be32(packet+IPV4_HEADER+UDP_HEADER+4)==
		c.xid,
		"preserve the transaction identifier on the wire");
	test_check(&r,!bootp_option(packet,length,54,NULL),
		"omit the server identifier from a renewal request");
	base_client(&c);
	c.lease_valid=true;c.lease.address_raw=0xc000020aU;
	c.lease.server_raw=0xc0000201U;
	c.requested=0xc000020aU;c.selected_server=0xc0000201U;
	strlcpy(c.state,"init-reboot",sizeof(c.state));
	test_check(&r,!dhcp_packet_build_request(&c,DHCP_REQUEST,c.requested,
		0,packet,sizeof(packet),&length)&&
		!bootp_option(packet,length,54,NULL),
		"omit the server identifier from an INIT-REBOOT request");
	base_client(&c);
	c.offered=0xc000020aU;c.requested=0xc000020aU;
	c.selected_server=0xc0000201U;
	strlcpy(c.state,"requesting",sizeof(c.state));
	test_check(&r,!dhcp_packet_build_request(&c,DHCP_REQUEST,c.requested,
		c.selected_server,packet,sizeof(packet),&length)&&
		has_server_option(packet,length,0xc0000201U),
		"carry the server identifier in a selecting request");
	base_client(&c);
	c.selected_server=0xc0000201U;
	c.offered=0xc000020aU;
	strlcpy(c.state,"probing",sizeof(c.state));
	test_check(&r,!dhcp_packet_build_request(&c,DHCP_DECLINE,c.offered,
		c.selected_server,packet,sizeof(packet),&length)&&
		has_server_option(packet,length,0xc0000201U),
		"carry the server identifier in a decline");
	base_client(&c);
	c.lease_valid=true;c.lease.address_raw=0xc000020aU;
	c.lease.server_raw=0xc0000201U;
	strlcpy(c.lease.server,"192.0.2.1",sizeof(c.lease.server));
	strlcpy(c.state,"bound",sizeof(c.state));
	test_check(&r,!dhcp_packet_build_request(&c,DHCP_RELEASE,0,0,packet,
		sizeof(packet),&length)&&
		has_server_option(packet,length,0xc0000201U),
		"carry the server identifier in a release");
	return (int)r.failed;
}

int test_dhcp_client(void){
	int failed=0;
	failed+=test_basic_lease();
	failed+=test_transaction_checks();
	failed+=test_response_authority();
	failed+=test_required_options();
	failed+=test_address_validation();
	failed+=test_routes();
	failed+=test_parser_bounds();
	failed+=test_malformed();
	failed+=test_option_overflow();
	failed+=test_privileges();
	failed+=test_lease_store();
	failed+=test_lease_times();
	failed+=test_state_timers();
	failed+=test_timers();
	failed+=test_wait_apply();
	failed+=test_probe_errors();
	failed+=test_renew_backoff();
	failed+=test_decline_backoff();
	failed+=test_renew_caps();
	failed+=test_reply_filter();
	failed+=test_receive_burst();
	failed+=test_request_wire();
	printf("nettools DHCP client test: %s\n",failed?"failed":"passed");
	return failed;
}

void dhcp_client_publish(dhcpd*d,dhcp_client*c,const char*kind){
	(void)d;(void)c;
	published++;
	strlcpy(published_event,kind?: "",sizeof(published_event));
}

int dhcp_arp_open(dhcp_client*c){(void)c;return arp_open_error;}
int dhcp_arp_probe(dhcp_client*c,uint32_t address){
	(void)c;(void)address;return arp_probe_error;
}
int dhcp_arp_check(dhcp_client*c,uint32_t address,bool*conflict){
	(void)c;(void)address;
	*conflict=arp_conflict;
	return arp_check_error;
}
void dhcp_arp_close(dhcp_client*c){(void)c;c->arp_socket=-1;}
