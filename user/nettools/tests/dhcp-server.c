/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<netinet/in.h>
#include<signal.h>
#include<sys/capability.h>
#include<sys/signalfd.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>
#include"../dhcpd/dhcpd.h"
#include"tests.h"

#define IPV4_HEADER 20U
#define UDP_HEADER 8U
#define BOOTP_HEADER 240U
#define TEST_STORE "/tmp/nettools-dhcp-servers.json"

static uint16_t read_be16(const uint8_t*p){
	return (uint16_t)((uint16_t)p[0]<<8|p[1]);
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

static void put_kernel(ipcbus_writer*w){
	ipcbus_write_key(w,"kernel");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ifindex");ipcbus_write_int(w,7);
	ipcbus_write_key(w,"incarnation");ipcbus_write_int(w,11);
	ipcbus_write_map_end(w);
}

static ipcbus_view config_value(const char*id,const char*address,
	const char*start,const char*end,const char*router,bool reserve,
	bool dns_listen){
	static uint8_t buffer[32768];
	ipcbus_writer w;
	const void*data;
	size_t length;
	ipcbus_writer_init(&w,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"id");ipcbus_write_string(&w,id);
	ipcbus_write_key(&w,"link");ipcbus_write_string(&w,"lan0");
	put_kernel(&w);
	ipcbus_write_key(&w,"address");ipcbus_write_string(&w,address);
	ipcbus_write_key(&w,"pool_start");ipcbus_write_string(&w,start);
	ipcbus_write_key(&w,"pool_end");ipcbus_write_string(&w,end);
	ipcbus_write_key(&w,"lease_seconds");ipcbus_write_int(&w,3600);
	ipcbus_write_key(&w,"authoritative");ipcbus_write_bool(&w,true);
	ipcbus_write_key(&w,"dns_listen");ipcbus_write_bool(&w,dns_listen);
	if(router){
		ipcbus_write_key(&w,"router");ipcbus_write_string(&w,router);
	}
	ipcbus_write_key(&w,"dns");ipcbus_write_array_begin(&w);
	ipcbus_write_string(&w,"192.168.50.1");ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"ntp");ipcbus_write_array_begin(&w);
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"domain");ipcbus_write_string(&w,"lan.test");
	ipcbus_write_key(&w,"mtu");ipcbus_write_int(&w,1500);
	ipcbus_write_key(&w,"reservations");ipcbus_write_array_begin(&w);
	if(reserve){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"address");
		ipcbus_write_string(&w,"192.168.50.10");
		ipcbus_write_key(&w,"mac");ipcbus_write_string(&w,
			"02:00:00:00:00:0a");
		ipcbus_write_key(&w,"hostname");ipcbus_write_string(&w,
			"printer");
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	if(ipcbus_writer_finish(&w,&data,&length))return ipcbus_view_root(
		NULL,0,NULL);
	ipcbus_writer_fini(&w);
	return ipcbus_view_root(data,length,NULL);
}

static dhcp_server*setup(dhcpd*d){
	dhcp_server*s;
	memset(d,0,sizeof(*d));
	s=&d->servers[0];
	memset(s,0,sizeof(*s));
	s->socket=s->arp_socket=s->state_prop=s->events=-1;
	s->leases_method=-1;
	d->events=d->control_events=-1;
	d->nservers=1;
	dhcp_server_store_set_path(TEST_STORE);
	return s;
}

static int add_option(uint8_t*options,size_t capacity,size_t*at,
	uint8_t code,const void*data,size_t length){
	if(length>255||*at+2+length>capacity)return ENOBUFS;
	options[(*at)++]=code;options[(*at)++]=(uint8_t)length;
	memcpy(options+*at,data,length);*at+=length;
	return 0;
}

static size_t request_packet(uint8_t*packet,size_t capacity,uint32_t xid,
	const uint8_t*hardware,uint8_t type,uint32_t requested,uint32_t server,
	uint32_t ciaddr){
	uint8_t*ip=packet,*udp=ip+IPV4_HEADER,*bootp=udp+UDP_HEADER;
	uint8_t options[128];
	uint8_t value[4];
	size_t at=0,length;
	if(add_option(options,sizeof(options),&at,53,&type,1))return 0;
	if(requested){
		write_be32(value,requested);
		if(add_option(options,sizeof(options),&at,50,value,4))return 0;
	}
	if(server){
		write_be32(value,server);
		if(add_option(options,sizeof(options),&at,54,value,4))return 0;
	}
	length=IPV4_HEADER+UDP_HEADER+BOOTP_HEADER+at+1;
	if(capacity<length)return 0;
	memset(packet,0,length);
	memcpy(bootp+28,hardware,6);
	memcpy(bootp+236,(const uint8_t[]){99,130,83,99},4);
	bootp[0]=1;bootp[1]=1;bootp[2]=6;
	write_be32(bootp+4,xid);
	write_be32(bootp+12,ciaddr);
	memcpy(bootp+BOOTP_HEADER,options,at);
	bootp[BOOTP_HEADER+at]=255;
	ip[0]=0x45;write_be16(ip+2,(uint16_t)length);ip[8]=64;
	ip[9]=IPPROTO_UDP;write_be32(ip+16,UINT32_MAX);
	write_be16(ip+10,checksum(ip,IPV4_HEADER));
	write_be16(udp,68);write_be16(udp+2,67);
	write_be16(udp+4,(uint16_t)(UDP_HEADER+BOOTP_HEADER+at+1));
	return length;
}

static size_t packet_hostname(uint8_t*packet,size_t capacity,size_t length,
	const char*hostname){
	size_t name_length=strlen(hostname);
	size_t total;
	if(name_length>255||length<1||packet[length-1]!=255)return 0;
	total=length+2+name_length;
	if(total>capacity)return 0;
	packet[length-1]=12;
	packet[length]=(uint8_t)name_length;
	memcpy(packet+length+1,hostname,name_length);
	packet[length+1+name_length]=255;
	write_be16(packet+2,(uint16_t)total);
	write_be16(packet+IPV4_HEADER+4,(uint16_t)(total-IPV4_HEADER));
	write_be16(packet+IPV4_HEADER+6,0);
	write_be16(packet+10,0);
	write_be16(packet+10,checksum(packet,IPV4_HEADER));
	return total;
}

static uint32_t parse_v4(const char*text){
	struct in_addr address;
	return inet_pton(AF_INET,text,&address)==1?ntohl(address.s_addr):0;
}

static int test_config(void){
	struct test_result r={0};
	static dhcpd d;
	dhcp_server*s;
	int configured;
	s=setup(&d);
	configured=dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
		"192.168.50.10","192.168.50.20","192.168.50.1",true,true),s);
	test_check(&r,configured==0,
		"accept a valid server configuration");
	test_check(&r,s->nleases==11,"pool size follows the configured range");
	test_check(&r,s->leases[0].durable,"reservation address stays durable");
	test_check(&r,dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
		"192.168.51.10","192.168.51.20",NULL,false,false),s)==EINVAL,
		"reject a pool outside the subnet");
	test_check(&r,dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
		"192.168.50.10","192.168.50.20","192.168.51.1",false,false),s)==EINVAL,
		"reject a router outside the subnet");
	return r.failed;
}

static int test_allocation(void){
	struct test_result r={0};
	static dhcpd d;
	dhcp_server*s;
	static uint8_t packet[DHCPD_PACKET_MAX];
	const uint8_t client[6]={0x02,0,0,0,0,1};
	const uint8_t other[6]={0x02,0,0,0,0,2};
	uint32_t server=parse_v4("192.168.50.1"),address=parse_v4(
		"192.168.50.11");
	size_t length;
	uint64_t now=100000;
	(void)unlink(TEST_STORE);
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20","192.168.50.1",true,false),s)){
		printf("FAIL: configure allocation server\n");
		return 1;
	}
	s->running=true;
	length=request_packet(packet,sizeof(packet),0x11223344,client,
		DHCP_DISCOVER,0,0,0);
	test_check(&r,length&&!dhcp_server_handle(&d,s,packet,length,0,
		UINT32_MAX,now),"accept a direct DISCOVER");
	test_check(&r,s->npending==1,"reserve one address before offering");
	test_check(&r,dhcp_server_lease_find(s,parse_v4("192.168.50.11"))->
		state==DHCP_ADDRESS_PROBING,"candidate is probing");
	length=request_packet(packet,sizeof(packet),0x55667788,client,
		DHCP_DISCOVER,0,0,0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,now+10);
	test_check(&r,s->npending==1,"duplicate DISCOVER reuses the reservation");
	for(unsigned i=0;i<4;i++)dhcp_server_poll(&d,s,now+250*(i+1));
	test_check(&r,dhcp_server_lease_find(s,address)->state==
		DHCP_ADDRESS_OFFERED,"four probe passes produce an offer");
	length=request_packet(packet,sizeof(packet),0x11223344,client,
		DHCP_REQUEST,address,server,0);
	test_check(&r,length&&!dhcp_server_handle(&d,s,packet,length,0,
		UINT32_MAX,now+2000),"accept a matching REQUEST");
	test_check(&r,dhcp_server_lease_find(s,address)->state==
		DHCP_ADDRESS_BOUND,"REQUEST binds the lease");
	test_check(&r,access(TEST_STORE,R_OK)!=0&&d.store_dirty,
		"ACK debounces the store");
	test_check(&r,!dhcp_server_store_flush(&d,now+2000+999)&&
		access(TEST_STORE,R_OK)!=0&&
		!dhcp_server_store_flush(&d,now+2000+1000)&&
		access(TEST_STORE,R_OK)==0,"flush the debounced store at its deadline");
	length=request_packet(packet,sizeof(packet),0x99,other,DHCP_DISCOVER,
		0,0,0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,now+2100);
	test_check(&r,dhcp_server_lease_find(s,parse_v4("192.168.50.12"))->
		state==DHCP_ADDRESS_PROBING,"a reserved address is not offered");
	length=request_packet(packet,sizeof(packet),0x9a,other,DHCP_DECLINE,
		address,0,0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,now+3100);
	test_check(&r,dhcp_server_lease_find(s,address)->state==
		DHCP_ADDRESS_BOUND,"DECLINE cannot free an unrelated lease");
	length=request_packet(packet,sizeof(packet),0x99,client,DHCP_RELEASE,
		0,0,address);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,now+3000);
	test_check(&r,dhcp_server_lease_find(s,address)->state==
		DHCP_ADDRESS_FREE,"RELEASE frees a matching lease");
	(void)unlink(TEST_STORE);
	return r.failed;
}

static int test_reservation(void){
	struct test_result r={0};
	static dhcpd d;
	dhcp_server*s;
	static uint8_t packet[DHCPD_PACKET_MAX];
	const uint8_t reserved[6]={0x02,0,0,0,0,0x0a};
	const uint8_t other[6]={0x02,0,0,0,0,3};
	size_t length;
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,true,false),s))return 1;
	s->running=true;
	length=request_packet(packet,sizeof(packet),1,other,DHCP_DISCOVER,0,0,0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,1000);
	test_check(&r,dhcp_server_lease_find(s,parse_v4("192.168.50.10"))->
		state==DHCP_ADDRESS_FREE,"reserved address stays free for others");
	test_check(&r,dhcp_server_lease_find(s,parse_v4("192.168.50.11"))->
		state==DHCP_ADDRESS_PROBING,"other client gets the next address");
	length=request_packet(packet,sizeof(packet),2,reserved,DHCP_DISCOVER,0,
		0,0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,1000);
	test_check(&r,dhcp_server_lease_find(s,parse_v4("192.168.50.10"))->
		state==DHCP_ADDRESS_PROBING,"reserved client gets its address");
	(void)unlink(TEST_STORE);
	return r.failed;
}

static int test_store(void){
	struct test_result r={0};
	static dhcpd d;
	dhcp_server*s;
	static uint8_t packet[DHCPD_PACKET_MAX];
	const uint8_t client[6]={0x02,0,0,0,0,4};
	uint32_t address=parse_v4("192.168.50.11");
	size_t length;
	int fd;
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	s->running=true;
	length=request_packet(packet,sizeof(packet),1,client,DHCP_DISCOVER,0,0,0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,1000);
	for(unsigned i=0;i<4;i++)dhcp_server_poll(&d,s,1000+250*(i+1));
	length=request_packet(packet,sizeof(packet),1,client,DHCP_REQUEST,
		address,parse_v4("192.168.50.1"),0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,3000);
	test_check(&r,dhcp_server_lease_apply(s,client,6,NULL,0,address,
		3600000,3000,"host")==0,"apply a lease for persistence");
	test_check(&r,dhcp_server_store_save(&d)==0,"save the server store");
	{
		static dhcpd restored;
		dhcp_server*saved=setup(&restored);
		if(dhcp_server_configure(&restored,config_value("lan",
		   "192.168.50.1/24","192.168.50.10","192.168.50.20",NULL,
		   false,false),saved)){
			printf("FAIL: configure restored server\n");
			return 1;
		}
		test_check(&r,dhcp_server_store_load(&restored)==0,
			"load a valid server store");
		test_check(&r,dhcp_server_lease_find(saved,address)->state==
			DHCP_ADDRESS_BOUND,"restore a bound lease");
	}
	fd=open(TEST_STORE,O_WRONLY|O_TRUNC);
	if(fd>=0){write(fd,"garbage",7);close(fd);}
	test_check(&r,dhcp_server_store_load(&d)==EINVAL,
		"reject a corrupt server store");
	(void)unlink(TEST_STORE);
	{
		int target=open("/tmp/nettools-dhcp-target",O_CREAT|O_WRONLY,0600);
		if(target>=0)close(target);
		(void)unlink(TEST_STORE);
		test_check(&r,!symlink("/tmp/nettools-dhcp-target",TEST_STORE),
			"plant a symlink in the server store path");
		test_check(&r,dhcp_server_store_load(&d)!=0,
			"never follow a server store symlink");
		(void)unlink(TEST_STORE);
		(void)unlink("/tmp/nettools-dhcp-target");
	}
	return r.failed;
}

static int test_packets(void){
	struct test_result r={0};
	static uint8_t packet[DHCPD_PACKET_MAX];
	const uint8_t client[6]={0x02,0,0,0,0,5};
	static dhcp_packet parsed;
	uint32_t source=UINT32_MAX,destination=0;
	int pr;
	size_t length=request_packet(packet,sizeof(packet),1,client,
		DHCP_DISCOVER,0,0,0);
	pr=length?dhcp_server_packet_parse(packet,length,&parsed,&source,
		&destination):-1;
	test_check(&r,length&&!pr,"parse a source-zero DISCOVER");
	test_check(&r,source==0&&destination==UINT32_MAX,
		"source zero and broadcast are reported");
	packet[10]^=0xff;
	test_check(&r,dhcp_server_packet_parse(packet,length,&parsed,&source,
		&destination)==EBADMSG,"reject a bad IPv4 checksum");
	packet[10]^=0xff;
	test_check(&r,dhcp_server_packet_parse(packet,length-1,&parsed,&source,
		&destination)==EBADMSG,"reject a truncated datagram");
	write_be32(packet+IPV4_HEADER+UDP_HEADER+24,parse_v4("10.0.0.1"));
	test_check(&r,dhcp_server_packet_parse(packet,length,&parsed,&source,
		&destination)==EBADMSG,"reject a relayed packet");
	write_be32(packet+IPV4_HEADER+UDP_HEADER+24,0);
	packet[IPV4_HEADER+UDP_HEADER+2]=5;
	test_check(&r,dhcp_server_packet_parse(packet,length,&parsed,&source,
		&destination)==EBADMSG,"reject a bad hardware length");
	return r.failed;
}

static int test_rate_limit(void){
	static dhcpd d;
	static uint8_t packet[DHCPD_PACKET_MAX];
	dhcp_server*s;
	uint8_t hardware[6]={0x02,0,0,0,0,1};
	size_t length;
	struct test_result r={0};
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	s->running=true;
	length=request_packet(packet,sizeof(packet),1,hardware,DHCP_DISCOVER,
		0,0,0);
	if(!length)return 1;
	for(unsigned i=0;i<4;i++)
		(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,1000);
	test_check(&r,s->window_allocations==4,
		"a client gets four allocations in its window");
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,1000);
	test_check(&r,s->window_allocations==4,
		"a fifth allocation from one client is refused");
	hardware[5]=2;
	length=request_packet(packet,sizeof(packet),1,hardware,DHCP_DISCOVER,
		0,0,0);
	if(!length)return 1;
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,1000);
	test_check(&r,s->window_allocations==5,
		"one client's quota does not stop another");
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,2001);
	test_check(&r,s->window_allocations==1,
		"the allocation window reopens after its interval");

	/* Fill both window budgets and then every rate-table slot. */
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	s->running=true;
	for(unsigned window=0;window<2;window++)
		for(unsigned i=0;i<32;i++){
			hardware[3]=(uint8_t)window;hardware[5]=(uint8_t)i;
			length=request_packet(packet,sizeof(packet),2,hardware,
				DHCP_DISCOVER,0,0,0);
			if(!length)return 1;
			(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,
				1000+window*1001);
		}
	test_check(&r,s->window_allocations==32,
		"the interface budget bounds one allocation window");
	hardware[3]=2;hardware[5]=0;
	length=request_packet(packet,sizeof(packet),3,hardware,DHCP_DISCOVER,
		0,0,0);
	if(!length)return 1;
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,3003);
	test_check(&r,s->window_allocations==1,
		"a full rate table recycles a stale slot after a window reset");
	return r.failed;
}

static int test_request_rate_and_store(void){
	static dhcpd d;
	static uint8_t packet[DHCPD_PACKET_MAX];
	const uint8_t client[6]={0x02,0,0,0,0,6};
	uint32_t address=parse_v4("192.168.50.11");
	uint32_t server=parse_v4("192.168.50.1");
	dhcp_server*s;
	size_t length;
	uint64_t now=1000;
	struct test_result r={0};
	(void)unlink(TEST_STORE);
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	s->running=true;
	length=request_packet(packet,sizeof(packet),1,client,DHCP_DISCOVER,
		address,0,0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,now);
	for(unsigned i=0;i<4;i++)dhcp_server_poll(&d,s,now+250*(i+1));
	length=request_packet(packet,sizeof(packet),2,client,DHCP_REQUEST,
		address,server,0);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,now+1000);
	test_check(&r,dhcp_server_lease_find(s,address)->state==
		DHCP_ADDRESS_BOUND,"bind a lease before renew checks");
	test_check(&r,dhcp_server_store_flush(&d,now+2000)==0&&
		!d.store_dirty&&access(TEST_STORE,R_OK)==0,
		"flush the bound lease store");
	(void)unlink(TEST_STORE);
	for(unsigned i=0;i<6;i++){
		length=request_packet(packet,sizeof(packet),10+i,client,
			DHCP_REQUEST,address,server,0);
		(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,
			now+1001U+i);
	}
	test_check(&r,s->window_allocations==4&&d.store_dirty&&
		access(TEST_STORE,R_OK)!=0,
		"REQUEST renewals obey the rate limit and are stored once, later");
	length=request_packet(packet,sizeof(packet),20,client,DHCP_RELEASE,
		0,0,address);
	(void)dhcp_server_handle(&d,s,packet,length,0,UINT32_MAX,now+1007);
	test_check(&r,dhcp_server_lease_find(s,address)->state==
		DHCP_ADDRESS_BOUND,
		"RELEASE obeys the same rate limit in the closed window");
	(void)unlink(TEST_STORE);
	return r.failed;
}

static int test_hostname_option(void){
	static dhcpd d;
	static uint8_t packet[DHCPD_PACKET_MAX];
	const uint8_t client[6]={0x02,0,0,0,0,7};
	dhcp_server*s;
	dhcp_server_lease*lease;
	size_t length,total;
	struct test_result r={0};
	uint32_t address=parse_v4("192.168.50.11");
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	s->running=true;
	length=request_packet(packet,sizeof(packet),1,client,DHCP_DISCOVER,
		address,0,0);
	total=packet_hostname(packet,sizeof(packet),length,"www.example.com");
	(void)dhcp_server_handle(&d,s,packet,total,0,UINT32_MAX,1000);
	lease=dhcp_server_lease_find(s,parse_v4("192.168.50.11"));
	test_check(&r,total&&lease&&!lease->hostname[0],
		"drop a DHCP hostname that is not one label");
	(void)unlink(TEST_STORE);
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	s->running=true;
	length=request_packet(packet,sizeof(packet),2,client,DHCP_DISCOVER,
		address,0,0);
	total=packet_hostname(packet,sizeof(packet),length,"-edge-");
	(void)dhcp_server_handle(&d,s,packet,total,0,UINT32_MAX,1000);
	lease=dhcp_server_lease_find(s,parse_v4("192.168.50.11"));
	test_check(&r,total&&lease&&!lease->hostname[0],
		"drop a DHCP hostname with an edge hyphen");
	(void)unlink(TEST_STORE);
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	s->running=true;
	length=request_packet(packet,sizeof(packet),3,client,DHCP_DISCOVER,
		address,0,0);
	total=packet_hostname(packet,sizeof(packet),length,"good-name");
	(void)dhcp_server_handle(&d,s,packet,total,0,UINT32_MAX,1000);
	lease=dhcp_server_lease_find(s,parse_v4("192.168.50.11"));
	test_check(&r,total&&lease&&!strcmp(lease->hostname,"good-name"),
		"keep a single RFC 1123 DHCP hostname label");
	(void)unlink(TEST_STORE);
	return r.failed;
}

struct state_events{
	unsigned count;
	bool foreign;
};

static void state_event(int bus,int sub,const ipcbus_message*msg,void*data){
	struct state_events*events=data;
	const char*kind,*id;
	(void)bus;(void)sub;
	if(msg->type!=IPCBUS_MSG_EVENT)return;
	kind=ipcbus_view_string(ipcbus_view_get(msg->value,"kind"),NULL);
	id=ipcbus_view_string(ipcbus_view_get(msg->value,"server"),NULL);
	if(kind&&id&&!strcmp(kind,"server-changed")&&!strcmp(id,"lan"))
		events->count++;
	else events->foreign=true;
}

/* The published counts match, and the shared channel told of the change. */
static bool state_is(int bus,struct state_events*events,int64_t active,
	int64_t offered,int64_t declined){
	ipcbus_result result={0};
	int64_t value[3]={-1,-1,-1};
	bool told;
	events->count=0;
	if(ipcbus_poll(bus,0)<0)return false;
	told=events->count>0;
	if(ipcbus_read_property(bus,DHCPD_BUS_PATH"/Servers/lan","State",
	   &result)<0)return false;
	if(!result.status){
		(void)ipcbus_view_int(ipcbus_view_get(result.value,"active"),&value[0]);
		(void)ipcbus_view_int(ipcbus_view_get(result.value,"offered"),&value[1]);
		(void)ipcbus_view_int(ipcbus_view_get(result.value,"declined"),&value[2]);
	}
	ipcbus_result_release(bus,&result);
	if(!told||value[0]!=active||value[1]!=offered||value[2]!=declined)
		printf("state: event %d active %lld offered %lld declined %lld\n",
			told,(long long)value[0],(long long)value[1],(long long)value[2]);
	return told&&value[0]==active&&value[1]==offered&&value[2]==declined;
}

static bool pool_end_is(int bus,const char*expected){
	ipcbus_result result={0};
	const char*text;
	bool same;
	if(ipcbus_read_property(bus,DHCPD_BUS_PATH"/Servers/lan","State",
	   &result)<0)return false;
	text=ipcbus_view_string(ipcbus_view_get(result.value,"pool_end"),NULL);
	same=!result.status&&text&&!strcmp(text,expected);
	ipcbus_result_release(bus,&result);
	return same;
}

static void state_request(dhcpd*d,dhcp_server*s,uint8_t type,
	uint32_t requested,uint32_t ciaddr,uint64_t now){
	static uint8_t packet[DHCPD_PACKET_MAX];
	const uint8_t client[6]={0x02,0,0,0,0,8};
	size_t length=request_packet(packet,sizeof(packet),(uint32_t)now,client,
		type,requested,0,ciaddr);
	(void)dhcp_server_handle(d,s,packet,length,0,UINT32_MAX,now);
}

static void state_offer(dhcpd*d,dhcp_server*s,uint32_t address,uint64_t now){
	state_request(d,s,DHCP_DISCOVER,address,0,now);
	for(unsigned i=1;i<=4;i++)dhcp_server_poll(d,s,now+250*i);
}

static int test_state(void){
	static dhcpd d;
	dhcp_server*s;
	struct state_events events={0};
	struct test_result r={0};
	uint32_t address=parse_v4("192.168.50.11");
	uint64_t now=10000;
	s=setup(&d);
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	if((d.bus=ipcbus_create())<0)return 1;
	d.events=ipcbus_create_channel(d.bus,DHCPD_BUS_PATH,"Events");
	s->state_prop=ipcbus_create_property(d.bus,DHCPD_BUS_PATH"/Servers/lan",
		"State",IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(d.events<0||s->state_prop<0||ipcbus_subscribe(d.bus,DHCPD_BUS_PATH,
	   "Events",state_event,&events)<0){
		test_check(&r,false,"prepare the DHCP server state fixture");
		goto done;
	}
	s->running=true;
	dhcp_server_publish(&d,s,"state-changed");
	test_check(&r,state_is(d.bus,&events,0,0,0),
		"a started server publishes an empty pool");
	state_request(&d,s,DHCP_DISCOVER,address,0,now);
	test_check(&r,state_is(d.bus,&events,0,1,0),
		"State counts an address as soon as it is probed");
	for(unsigned i=1;i<=4;i++)dhcp_server_poll(&d,s,now+250*i);
	test_check(&r,state_is(d.bus,&events,0,1,0),"State counts the offer");
	dhcp_server_poll(&d,s,now+1000+DHCPD_OFFER_MS);
	test_check(&r,state_is(d.bus,&events,0,0,0),
		"State drops an offer nobody took when it expires");
	now+=100000;
	state_offer(&d,s,address,now);
	state_request(&d,s,DHCP_REQUEST,address,0,now+1500);
	test_check(&r,state_is(d.bus,&events,1,0,0),"State counts the bound lease");
	state_request(&d,s,DHCP_RELEASE,0,address,now+3000);
	test_check(&r,state_is(d.bus,&events,0,0,0),
		"State drops a lease when it is released");
	now+=100000;
	state_offer(&d,s,address,now);
	state_request(&d,s,DHCP_DECLINE,address,0,now+1500);
	test_check(&r,state_is(d.bus,&events,0,0,1),
		"State counts the declined address");
	dhcp_server_poll(&d,s,now+1500+DHCPD_DECLINE_MS);
	test_check(&r,state_is(d.bus,&events,0,0,0),
		"State drops a declined address when its hold ends");
	test_check(&r,!dhcp_server_configure(&d,config_value("lan",
		"192.168.50.1/24","192.168.50.10","192.168.50.30",NULL,false,false),s)&&
		state_is(d.bus,&events,0,0,0)&&pool_end_is(d.bus,"192.168.50.30"),
		"State follows a new configuration of a running server");
	(void)ipcbus_poll(d.bus,0);
	events.count=0;
	dhcp_server_poll(&d,s,now+1501+DHCPD_DECLINE_MS);
	test_check(&r,ipcbus_poll(d.bus,0)==0&&!events.count,
		"an idle server publishes nothing");
	test_check(&r,!events.foreign,"server events keep one kind of their own");
done:
	(void)ipcbus_destroy(d.bus);
	(void)unlink(TEST_STORE);
	return (int)r.failed;
}

static pid_t stop_later(unsigned ms){
	pid_t child=fork();
	if(child)return child;
	usleep(ms*1000);
	_exit(kill(getppid(),SIGTERM)<0?1:0);
}

/* One turn of the service loop, and how long it slept. */
static uint64_t timed_turn(dhcpd*d,int*result){
	static dhcpd_watch watch;
	uint64_t start=net_now_ms();
	*result=dhcpd_turn(d,&watch);
	return net_now_ms()-start;
}

static int test_idle(void){
	static dhcpd d;
	dhcp_server*s;
	dhcp_server_lease*lease;
	struct test_result r={0};
	const uint8_t owner[6]={0x02,0,0,0,0,9};
	uint32_t address=parse_v4("192.168.50.11");
	uint64_t slept,now;
	struct signalfd_siginfo info;
	sigset_t mask;
	pid_t child;
	int result=0;
	sigprocmask(SIG_SETMASK,NULL,&mask);
	s=setup(&d);
	d.signal_fd=d.timer_fd=-1;
	if(dhcp_server_configure(&d,config_value("lan","192.168.50.1/24",
	   "192.168.50.10","192.168.50.20",NULL,false,false),s))return 1;
	if((d.bus=ipcbus_create())<0)return 1;
	if(dhcpd_wait_open(&d)){
		test_check(&r,false,"prepare what the DHCP service waits on");
		goto done;
	}
	s->running=true;
	(void)dhcp_server_lease_apply(s,owner,sizeof(owner),NULL,0,
		parse_v4("192.168.50.12"),DHCPD_LEASE_INFINITE,net_now_ms(),NULL);
	if((child=stop_later(1500))<0){
		test_check(&r,false,"start the process that stops the DHCP service");
		goto done;
	}
	slept=timed_turn(&d,&result);
	printf("idle turn: result %d stop %d after %llu ms\n",result,(int)d.stop,
		(unsigned long long)slept);
	test_check(&r,!result&&d.stop&&slept>=1400,
		"an idle service sleeps until it is told to stop");
	(void)waitpid(child,NULL,0);
	d.stop=0;
	/* The pending signal would end every later turn at once. */
	while(read(d.signal_fd,&info,sizeof(info))>0);
	state_offer(&d,s,address,net_now_ms());
	lease=dhcp_server_lease_find(s,address);
	result=lease->state==DHCP_ADDRESS_OFFERED?0:EINVAL;
	test_check(&r,!result,"offer an address that nobody will take");
	lease->expire_ms=net_now_ms()+300;
	slept=timed_turn(&d,&result);
	printf("offer turn: result %d state %d after %llu ms\n",result,
		(int)lease->state,(unsigned long long)slept);
	test_check(&r,!result&&lease->state==DHCP_ADDRESS_FREE&&slept>=299&&
		slept<900,"the service wakes when the offer runs out and frees it");
	now=net_now_ms()+10000;
	state_request(&d,s,DHCP_DISCOVER,address,0,now);
	dhcp_server_stop(&d,s,true);
	test_check(&r,lease->state==DHCP_ADDRESS_FREE&&
		dhcp_server_next_deadline(s)==UINT64_MAX,
		"a stopped server keeps no unfinished offer and no deadline");
	s->running=true;
	state_request(&d,s,DHCP_DISCOVER,address,0,now+5000);
	test_check(&r,s->npending==1&&lease->state==DHCP_ADDRESS_PROBING,
		"and serves the same client again once restarted");
	dhcp_server_store_set_path("/nonexistent/dhcp/servers.json");
	d.store_dirty=false;
	dhcp_server_store_mark(&d,now);
	test_check(&r,dhcp_server_store_flush(&d,now+1000)&&d.store_dirty&&
		d.store_due_ms>now+1000,"a store that cannot be written is retried later");
done:
	dhcpd_wait_close(&d);
	(void)ipcbus_destroy(d.bus);
	sigprocmask(SIG_SETMASK,&mask,NULL);
	return (int)r.failed;
}

int test_dhcp_server(void){
	int failed=0;
	failed+=test_state();
	failed+=test_idle();
	failed+=test_config();
	failed+=test_allocation();
	failed+=test_reservation();
	failed+=test_store();
	failed+=test_packets();
	failed+=test_rate_limit();
	failed+=test_request_rate_and_store();
	failed+=test_hostname_option();
	{
		static dhcp_server server;
		struct test_result r={0};
		ipcbus_message app={.uid=1000,
			.caps=UINT64_C(1)<<CAP_IPC_OWNER};
		ipcbus_message root={.uid=0,
			.caps=UINT64_C(1)<<CAP_IPC_OWNER};
		test_check(&r,dhcp_server_method_leases(-1,NULL,&app,&server)==-EACCES,
			"CAP_IPC_OWNER without CAP_NET_ADMIN cannot read DHCP leases");
		test_check(&r,dhcp_server_method_leases(-1,NULL,&root,&server)==-EACCES,
			"root without CAP_NET_ADMIN cannot read DHCP leases");
		failed+=(int)r.failed;
	}
	return failed;
}
