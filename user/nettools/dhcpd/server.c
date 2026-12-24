/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<linux/filter.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<net/if.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/mman.h>
#include<sys/random.h>
#include<sys/capability.h>
#include<unistd.h>
#include"dhcpd.h"

#define SERVER_RATE_INTERVAL_MS 1000U
#define SERVER_RATE_INTERFACE 32U
#define SERVER_RATE_CLIENT 4U
#define SERVER_PROBE_INTERVAL_MS 250U
#define SERVER_STORE_DEBOUNCE_MS 1000U
#define SERVER_STORE_RETRY_MS 30000U

static uint16_t read_be16_local(const uint8_t*p)
{
	return (uint16_t)((uint16_t)p[0]<<8|p[1]);
}

static uint32_t read_be32_local(const uint8_t*p)
{
	return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

static const struct sock_filter server_ip_filter[]={
	{BPF_LD|BPF_B|BPF_ABS,0,0,9},
	{BPF_JMP|BPF_JEQ|BPF_K,0,7,IPPROTO_UDP},
	{BPF_LD|BPF_H|BPF_ABS,0,0,6},
	{BPF_JMP|BPF_JSET|BPF_K,5,0,0x3fff},
	{BPF_LDX|BPF_B|BPF_MSH,0,0,0},
	{BPF_LD|BPF_H|BPF_IND,0,0,2},
	{BPF_JMP|BPF_JEQ|BPF_K,0,2,67},
	{BPF_LD|BPF_H|BPF_IND,0,0,0},
	{BPF_JMP|BPF_JEQ|BPF_K,0,1,68},
	{BPF_RET|BPF_K,0,0,0xffff},
	{BPF_RET|BPF_K,0,0,0},
};

static uint32_t random_u32(void)
{
	uint32_t value=0;
	if(getrandom(&value,sizeof(value),0)!=(ssize_t)sizeof(value))
		value=(uint32_t)net_now_ms()^(uint32_t)getpid();
	return value;
}

static bool server_id(const char*id)
{
	size_t length;
	if(!id||!(length=strlen(id))||length>=NETD_ID_MAX)return false;
	for(size_t i=0;i<length;i++)
		if(!((id[i]>='a'&&id[i]<='z')||(id[i]>='A'&&id[i]<='Z')||
		   (id[i]>='0'&&id[i]<='9')||id[i]=='_'||id[i]=='-'||
		   id[i]=='.'))return false;
	return true;
}

static bool parse_v4(const char*text,uint32_t*out)
{
	struct in_addr address;
	if(!text||inet_pton(AF_INET,text,&address)!=1)return false;
	if(out)*out=ntohl(address.s_addr);
	return true;
}

static bool parse_cidr(const char*text,uint32_t*address,unsigned*prefix)
{
	char copy[INET_ADDRSTRLEN+8],*slash,*end;
	struct in_addr parsed;
	unsigned long value;
	if(!text||strlen(text)>=sizeof(copy))return false;
	strlcpy(copy,text,sizeof(copy));
	if(!(slash=strchr(copy,'/')))return false;
	*slash++=0;
	if(!*slash||inet_pton(AF_INET,copy,&parsed)!=1)return false;
	errno=0;value=strtoul(slash,&end,10);
	if(errno||*end||value>32)return false;
	*address=ntohl(parsed.s_addr);*prefix=(unsigned)value;
	return true;
}

static bool parse_hex(const char*text,uint8_t*out,size_t capacity,
	size_t*length)
{
	static const char hex[]="0123456789abcdef";
	size_t used=0;
	if(!text)return false;
	while(text[0]&&text[1]){
		const char*high=strchr(hex,text[0]),*low=strchr(hex,text[1]);
		if(!high||!low||used>=capacity)return false;
		out[used++]=(uint8_t)(((high-hex)<<4)|(low-hex));
		text+=2;
	}
	if(*text)return false;
	if(length)*length=used;
	return used>0;
}

static bool parse_v4_array(ipcbus_view list,uint32_t*out,size_t capacity,
	size_t*length)
{
	size_t count=0;
	if(list.at&&ipcbus_view_type(list)!=IPCBUS_TYPE_ARRAY)return false;
	for(size_t i=0;i<ipcbus_view_count(list);i++){
		if(count>=capacity||!parse_v4(ipcbus_view_string(
			ipcbus_view_at(list,i),NULL),&out[count]))return false;
		if(!net_ipv4_unicast(out[count]))return false;
		count++;
	}
	*length=count;
	return true;
}

static bool parse_reservations(ipcbus_view list,dhcp_server_config*config)
{
	if(list.at&&ipcbus_view_type(list)!=IPCBUS_TYPE_ARRAY)return false;
	for(size_t i=0;i<ipcbus_view_count(list);i++){
		ipcbus_view item=ipcbus_view_at(list,i);
		dhcp_reservation*r;
		const char*mac=ipcbus_view_string(ipcbus_view_get(item,"mac"),NULL);
		const char*client=ipcbus_view_string(ipcbus_view_get(item,
			"client_id_hex"),NULL);
		const char*hostname=ipcbus_view_string(ipcbus_view_get(item,
			"hostname"),NULL);
		size_t mac_length=0;
		uint8_t hardware[16];
		if(config->nreservations>=ARRAY_SIZE(config->reservations))return false;
		r=&config->reservations[config->nreservations++];
		memset(r,0,sizeof(*r));
		if(!parse_v4(ipcbus_view_string(ipcbus_view_get(item,"address"),NULL),
		   &r->address)||!net_ipv4_unicast(r->address))return false;
		if(mac){
			if(net_parse_hardware(mac,hardware,sizeof(hardware)))return false;
			mac_length=6;
		}
		if(mac_length&&mac_length!=6)return false;
		if(!client&&!mac_length)return false;
		if(client&&!parse_hex(client,r->client_id,sizeof(r->client_id),
		   &r->client_id_len))return false;
		if(client&&!r->client_id_len)return false;
		if(mac_length)memcpy(r->hardware,hardware,mac_length);
		r->hardware_len=mac_length;
		if(hostname){
			if(!*hostname||strlen(hostname)>=sizeof(r->hostname))return false;
			strlcpy(r->hostname,hostname,sizeof(r->hostname));
		}
	}
	return true;
}

static uint32_t prefix_mask(unsigned prefix)
{
	return prefix?prefix==32?UINT32_MAX:UINT32_MAX<<(32-prefix):0;
}

static bool config_valid(const dhcp_server_config*c)
{
	uint32_t mask=prefix_mask(c->prefix),network=c->address&mask;
	uint32_t broadcast=network|~mask;
	size_t total;
	if(!server_id(c->id)||!c->link[0]||!c->ifindex||!c->incarnation)
		return false;
	if(c->prefix>30||!net_ipv4_usable(c->address,c->prefix))return false;
	if(!net_ipv4_usable(c->pool_start,c->prefix)||
	   !net_ipv4_usable(c->pool_end,c->prefix))return false;
	if(c->pool_start>c->pool_end)return false;
	if((c->pool_start&mask)!=network||(c->pool_end&mask)!=network)return false;
	if(!c->lease_seconds||c->lease_seconds>604800)return false;
	if(c->mtu&&(c->mtu<68||c->mtu>65535))return false;
	total=(size_t)(c->pool_end-c->pool_start)+1;
	if(total>DHCPD_MAX_POOL)return false;
	if(c->has_router&&(!net_ipv4_unicast(c->router)||
	   (c->router&mask)!=network))return false;
	if(c->address==c->pool_start||c->address==c->pool_end||
	   c->address==broadcast||c->address==network)
		return false;
	for(size_t i=0;i<c->ndns;i++)
		if(!net_ipv4_unicast(c->dns[i]))return false;
	for(size_t i=0;i<c->nntp;i++)
		if(!net_ipv4_unicast(c->ntp[i]))return false;
	for(size_t i=0;i<c->nreservations;i++){
		const dhcp_reservation*r=&c->reservations[i];
		if(r->address<c->pool_start||r->address>c->pool_end)return false;
		if(r->hardware_len&&r->client_id_len)return false;
		for(size_t j=0;j<i;j++)
			if(c->reservations[j].address==r->address)return false;
	}
	return true;
}

static void reset_lease_state(dhcp_server*server)
{
	uint32_t count=server->config.pool_end-server->config.pool_start+1;
	server->nleases=count;
	for(size_t i=0;i<server->nleases;i++){
		memset(&server->leases[i],0,sizeof(server->leases[i]));
		server->leases[i].address=server->config.pool_start+(uint32_t)i;
		server->leases[i].state=DHCP_ADDRESS_FREE;
	}
	for(size_t i=0;i<server->config.nreservations;i++)
		server->leases[server->config.reservations[i].address-
			server->config.pool_start].durable=true;
}

int dhcp_server_configure(dhcpd*d,const ipcbus_view value,
	dhcp_server*server)
{
	dhcp_server_config*next;
	dhcp_server_lease*old=NULL;
	ipcbus_view kernel=ipcbus_view_get(value,"kernel");
	uint32_t address=0,prefix=0;
	int64_t ifindex,incarnation,lease,mtu=0;
	const char*text;
	bool flag;
	int result=0;
	if(!(next=calloc(1,sizeof(*next))))return ENOMEM;
	text=ipcbus_view_string(ipcbus_view_get(value,"id"),NULL);
	if(!text||strlen(text)>=sizeof(next->id)){result=EINVAL;goto out;}
	strlcpy(next->id,text,sizeof(next->id));
	text=ipcbus_view_string(ipcbus_view_get(value,"link"),NULL);
	if(!text||strlen(text)>=sizeof(next->link)){result=EINVAL;goto out;}
	strlcpy(next->link,text,sizeof(next->link));
	if(!ipcbus_view_int(ipcbus_view_get(kernel,"ifindex"),&ifindex)||
	   !ipcbus_view_int(ipcbus_view_get(kernel,"incarnation"),&incarnation)||
	   ifindex<=0||ifindex>UINT_MAX||incarnation<=0||incarnation>UINT_MAX)
		{result=EINVAL;goto out;}
	next->ifindex=(unsigned)ifindex;next->incarnation=(unsigned)incarnation;
	text=ipcbus_view_string(ipcbus_view_get(value,"address"),NULL);
	if(!parse_cidr(text,&address,&prefix)){result=EINVAL;goto out;}
	next->address=address;next->prefix=prefix;
	next->broadcast=(address&prefix_mask(prefix))|~prefix_mask(prefix);
	if(!parse_v4(ipcbus_view_string(ipcbus_view_get(value,"pool_start"),NULL),
	   &next->pool_start)||
	   !parse_v4(ipcbus_view_string(ipcbus_view_get(value,"pool_end"),NULL),
	   &next->pool_end)){result=EINVAL;goto out;}
	if(!ipcbus_view_int(ipcbus_view_get(value,"lease_seconds"),&lease)||
	   lease<=0||lease>604800){result=EINVAL;goto out;}
	next->lease_seconds=(uint32_t)lease;
	if(ipcbus_view_bool(ipcbus_view_get(value,"authoritative"),&flag))
		next->authoritative=flag;
	if(ipcbus_view_bool(ipcbus_view_get(value,"dns_listen"),&flag))
		next->dns_listen=flag;
	text=ipcbus_view_string(ipcbus_view_get(value,"router"),NULL);
	if(text&&*text){
		if(!parse_v4(text,&next->router)){result=EINVAL;goto out;}
		next->has_router=true;
	}
	if(!parse_v4_array(ipcbus_view_get(value,"dns"),next->dns,
	   ARRAY_SIZE(next->dns),&next->ndns)||
	   !parse_v4_array(ipcbus_view_get(value,"ntp"),next->ntp,
	   ARRAY_SIZE(next->ntp),&next->nntp)){result=EINVAL;goto out;}
	text=ipcbus_view_string(ipcbus_view_get(value,"domain"),NULL);
	if(text&&*text){
		if(strlen(text)>=sizeof(next->domain)){result=EINVAL;goto out;}
		strlcpy(next->domain,text,sizeof(next->domain));
	}
	if(ipcbus_view_int(ipcbus_view_get(value,"mtu"),&mtu)&&mtu>0){
		if(mtu<68||mtu>65535){result=EINVAL;goto out;}
		next->mtu=(unsigned)mtu;
	}
	if(!parse_reservations(ipcbus_view_get(value,"reservations"),next)||
	   !config_valid(next)){result=EINVAL;goto out;}
	if(strcmp(server->config.id,next->id)||
	   server->config.pool_start!=next->pool_start||
	   server->config.pool_end!=next->pool_end||
	   server->config.prefix!=next->prefix){
		server->config=*next;
		reset_lease_state(server);
	}else{
		size_t nold=server->nleases;
		if(nold>DHCPD_MAX_POOL)nold=DHCPD_MAX_POOL;
		if(nold&&!(old=malloc(nold*sizeof(*old)))){result=ENOMEM;goto out;}
		memcpy(old,server->leases,nold*sizeof(*old));
		server->config=*next;
		reset_lease_state(server);
		for(size_t i=0;i<nold;i++)if(old[i].state!=DHCP_ADDRESS_FREE){
			dhcp_server_lease*l=dhcp_server_lease_find(server,
				old[i].address);
			if(l)*l=old[i];
		}
	}
	server->configured=true;
	if(server->running)dhcp_server_publish(d,server,"state-changed");
out:
	free(old);
	free(next);
	return result;
}

static int create_server_objects(dhcpd*d,dhcp_server*server);
int dhcp_server_method_leases(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);

static int socket_filter(int fd)
{
	struct sock_fprog program={.len=(unsigned short)ARRAY_SIZE(server_ip_filter),
		.filter=(struct sock_filter*)server_ip_filter};
	return setsockopt(fd,SOL_SOCKET,SO_ATTACH_FILTER,&program,
		sizeof(program))<0?errno:0;
}

static int bind_packet(int fd,unsigned ifindex,uint16_t protocol)
{
	struct sockaddr_ll address={.sll_family=AF_PACKET,
		.sll_protocol=htons(protocol),.sll_ifindex=(int)ifindex};
	return bind(fd,(struct sockaddr*)&address,sizeof(address))<0?errno:0;
}

static int open_server_socket(dhcp_server*server)
{
	int r;
	if(server->socket>=0)return 0;
	server->socket=socket(AF_PACKET,SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK,
		htons(ETH_P_IP));
	if(server->socket<0)return errno;
	if((r=socket_filter(server->socket))||
	   (r=bind_packet(server->socket,server->config.ifindex,ETH_P_IP))){
		close(server->socket);server->socket=-1;return r;
	}
	if(server->arp_socket<0){
		server->arp_socket=socket(AF_PACKET,
			SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK,htons(ETH_P_ARP));
		if(server->arp_socket<0)return errno;
		if((r=bind_packet(server->arp_socket,server->config.ifindex,
		   ETH_P_ARP))){
			close(server->arp_socket);server->arp_socket=-1;return r;
		}
	}
	return 0;
}

int dhcp_server_start(dhcpd*d,dhcp_server*server)
{
	int r;
	if(!server->configured)return EINVAL;
	if((r=create_server_objects(d,server)))return r;
	if((r=open_server_socket(server)))return r;
	server->running=true;
	server->last_error[0]=0;
	dhcp_server_publish(d,server,"state-changed");
	return 0;
}

void dhcp_server_stop(dhcpd*d,dhcp_server*server,bool withdraw)
{
	if(server->socket>=0)close(server->socket);
	if(server->arp_socket>=0)close(server->arp_socket);
	server->socket=server->arp_socket=-1;
	server->running=false;
	server->npending=0;
	/* Nobody finishes these exchanges; a later start needs the addresses. */
	for(size_t i=0;i<server->nleases;i++)
		if(server->leases[i].state==DHCP_ADDRESS_PROBING||
		   server->leases[i].state==DHCP_ADDRESS_OFFERED)
			server->leases[i].state=DHCP_ADDRESS_FREE;
	(void)withdraw;
	dhcp_server_publish(d,server,"state-changed");
}

int dhcp_server_fd(const dhcp_server*server)
{
	return server?server->socket:-1;
}

dhcp_server_lease*dhcp_server_lease_find(dhcp_server*server,
	uint32_t address)
{
	if(!server||address<server->config.pool_start||
	   address>server->config.pool_end)return NULL;
	return &server->leases[address-server->config.pool_start];
}

static bool same_client(const dhcp_server_lease*l,const uint8_t*hardware,
	size_t hardware_len,const uint8_t*client_id,size_t client_id_len)
{
	if(!l||!hardware||!hardware_len||l->hardware_len!=hardware_len||
	   memcmp(l->hardware,hardware,hardware_len))return false;
	if(client_id_len){
		if(l->client_id_len!=client_id_len||
		   memcmp(l->client_id,client_id,client_id_len))return false;
	}else if(l->client_id_len)return false;
	return true;
}

static bool reserved(const dhcp_server*server,uint32_t address,
	const uint8_t*hardware,size_t hardware_len,const uint8_t*client_id,
	size_t client_id_len)
{
	for(size_t i=0;i<server->config.nreservations;i++){
		const dhcp_reservation*r=&server->config.reservations[i];
		if(r->address!=address)continue;
		if(r->client_id_len)
			return client_id_len==r->client_id_len&&
				!memcmp(client_id,r->client_id,client_id_len);
		return hardware_len==r->hardware_len&&
			!memcmp(hardware,r->hardware,hardware_len);
	}
	return false;
}

static bool address_blocked(const dhcp_server*server,uint32_t address)
{
	if(address==server->config.address||address==server->config.router||
	   address==server->config.broadcast)return true;
	for(size_t i=0;i<server->config.ndns;i++)
		if(address==server->config.dns[i])return true;
	for(size_t i=0;i<server->config.nreservations;i++)
		if(address==server->config.reservations[i].address)return true;
	return false;
}

/* The only place an address runs out, so that State always hears of it. */
static void expire_leases(dhcpd*d,dhcp_server*server,uint64_t now)
{
	bool changed=false;
	for(size_t i=0;i<server->nleases;i++){
		dhcp_server_lease*l=&server->leases[i];
		if(l->state==DHCP_ADDRESS_FREE||l->expire_ms>now)continue;
		l->state=DHCP_ADDRESS_FREE;
		l->durable=false;
		changed=true;
	}
	if(changed)dhcp_server_publish(d,server,"lease-expired");
}

static dhcp_server_lease*available_lease(dhcp_server*server,
	const uint8_t*hardware,size_t hardware_len,const uint8_t*client_id,
	size_t client_id_len,uint32_t requested)
{
	dhcp_server_lease*first=NULL;
	dhcp_server_lease*other=NULL;
	for(size_t i=0;i<server->nleases;i++){
		dhcp_server_lease*l=&server->leases[i];
		if(l->state==DHCP_ADDRESS_FREE&&!address_blocked(server,l->address)){
			if(!first)first=l;
			if(!other&&!reserved(server,l->address,hardware,hardware_len,
			   client_id,client_id_len))other=l;
		}
		if(l->state==DHCP_ADDRESS_BOUND&&same_client(l,hardware,
		   hardware_len,client_id,client_id_len))return l;
		if(l->state==DHCP_ADDRESS_OFFERED&&same_client(l,hardware,
		   hardware_len,client_id,client_id_len))return l;
		if(l->state==DHCP_ADDRESS_PROBING&&same_client(l,hardware,
		   hardware_len,client_id,client_id_len))return l;
	}
	for(size_t i=0;i<server->config.nreservations;i++){
		const dhcp_reservation*r=&server->config.reservations[i];
		bool match=r->client_id_len?client_id_len==r->client_id_len&&
			!memcmp(client_id,r->client_id,client_id_len):
			hardware_len==r->hardware_len&&
			!memcmp(hardware,r->hardware,hardware_len);
		if(match){
			dhcp_server_lease*l=dhcp_server_lease_find(server,r->address);
			if(l&&l->state==DHCP_ADDRESS_FREE)return l;
		}
	}
	if(requested){
		dhcp_server_lease*l=dhcp_server_lease_find(server,requested);
		if(l&&l->state==DHCP_ADDRESS_FREE&&!address_blocked(server,requested))
			return l;
	}
	return other?:first;
}

static bool rate_allow(dhcp_server*server,const uint8_t*hardware,uint64_t now)
{
	size_t slot=ARRAY_SIZE(server->rates);
	size_t free_slot=ARRAY_SIZE(server->rates);
	size_t stale_slot=ARRAY_SIZE(server->rates);
	if(!server->window_ms||now-server->window_ms>=SERVER_RATE_INTERVAL_MS){
		server->window_ms=now;
		server->window_allocations=0;
	}
	for(size_t i=0;i<ARRAY_SIZE(server->rates);i++){
		if(!server->rates[i].used){
			if(free_slot==ARRAY_SIZE(server->rates))free_slot=i;
			continue;
		}
		if(!memcmp(server->rates[i].hardware,hardware,6)){
			slot=i;
			break;
		}
		if(!server->rates[i].window_ms||
		   now-server->rates[i].window_ms>=SERVER_RATE_INTERVAL_MS){
			if(stale_slot==ARRAY_SIZE(server->rates)||
			   server->rates[i].window_ms<
			   server->rates[stale_slot].window_ms)stale_slot=i;
		}
	}
	if(slot==ARRAY_SIZE(server->rates)){
		slot=free_slot!=ARRAY_SIZE(server->rates)?free_slot:stale_slot;
		if(slot==ARRAY_SIZE(server->rates))return false;
		memset(&server->rates[slot],0,sizeof(server->rates[slot]));
		server->rates[slot].used=true;
		memcpy(server->rates[slot].hardware,hardware,6);
	}
	if(!server->rates[slot].window_ms||
	   now-server->rates[slot].window_ms>=SERVER_RATE_INTERVAL_MS){
		server->rates[slot].window_ms=now;
		server->rates[slot].allocations=0;
	}
	if(server->window_allocations>=SERVER_RATE_INTERFACE||
	   server->rates[slot].allocations>=SERVER_RATE_CLIENT)return false;
	server->window_allocations++;
	server->rates[slot].allocations++;
	return true;
}

int dhcp_server_probe_address(dhcp_server*server,uint32_t address)
{
	struct sockaddr_ll target={.sll_family=AF_PACKET,
		.sll_protocol=htons(ETH_P_ARP),.sll_ifindex=(int)server->config.ifindex,
		.sll_halen=ETH_ALEN,.sll_addr={0xff,0xff,0xff,0xff,0xff,0xff}};
	uint8_t packet[28];
	uint32_t wire=htonl(address);
	ssize_t wrote;
	if(server->arp_socket<0)return EBADF;
	memset(packet,0,sizeof(packet));
	packet[2]=ETH_P_IP>>8;
	packet[3]=ETH_P_IP&0xff;
	packet[4]=6;
	packet[5]=4;
	packet[6]=0;
	packet[7]=1;
	{
		uint8_t hardware[6]={0x02,0,0,0,0,0};
		uint32_t value=random_u32();
		memcpy(hardware+2,&value,4);
		memcpy(packet+8,hardware,6);
		memcpy(packet+18,hardware,6);
	}
	memcpy(packet+24,&wire,sizeof(wire));
	wrote=sendto(server->arp_socket,packet,sizeof(packet),0,
		(struct sockaddr*)&target,sizeof(target));
	return wrote==(ssize_t)sizeof(packet)?0:errno;
}

static bool arp_conflict(dhcp_server*server,uint32_t address)
{
	uint8_t packet[128];
	for(;;){
		ssize_t got=recv(server->arp_socket,packet,sizeof(packet),0);
		uint32_t sender;
		if(got<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)return false;
			return false;
		}
		if(got<28||read_be16_local(packet)!=1||
		   read_be16_local(packet+2)!=ETH_P_IP||packet[4]!=6||packet[5]!=4)
			continue;
		sender=read_be32_local(packet+14);
		if(sender==address)return true;
	}
}

static int send_reply(dhcp_server*server,const dhcp_packet*request,
	uint8_t type,uint32_t yiaddr,uint32_t destination)
{
	struct sockaddr_ll target={.sll_family=AF_PACKET,
		.sll_protocol=htons(ETH_P_IP),.sll_ifindex=(int)server->config.ifindex,
		.sll_halen=ETH_ALEN};
	uint8_t*packet=malloc(DHCPD_PACKET_MAX);
	size_t length=0;
	int r;
	if(!packet)return ENOMEM;
	if(destination==UINT32_MAX)memcpy(target.sll_addr,
		(const uint8_t[]){0xff,0xff,0xff,0xff,0xff,0xff},ETH_ALEN);
	else memcpy(target.sll_addr,request->chaddr,ETH_ALEN);
	if((r=dhcp_server_packet_build(packet,DHCPD_PACKET_MAX,&length,server,
	   request,yiaddr,server->config.address,destination,type,
	   server->config.lease_seconds))){free(packet);return r;}
	if(sendto(server->socket,packet,length,0,(struct sockaddr*)&target,
	   sizeof(target))!=(ssize_t)length)r=errno;
	else r=0;
	free(packet);
	return r;
}

static const uint8_t*request_client_id(const dhcp_packet*packet,
	size_t*length)
{
	const dhcp_option*option=dhcp_option_find(packet,61);
	*length=0;
	if(!option||option->length<2||option->length>255)return NULL;
	*length=option->length;
	return option->data;
}

static const char*request_hostname(const dhcp_packet*packet,char*out,
	size_t size)
{
	const dhcp_option*option=dhcp_option_find(packet,12);
	size_t length;
	if(!option||!option->length||option->length>63||
	   option->length>=size)return NULL;
	length=option->length;
	for(size_t i=0;i<length;i++){
		unsigned char c=option->data[i];
		bool edge=i==0||i+1==length;
		if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
		   (c>='0'&&c<='9')||(c=='-'&&!edge)))return NULL;
	}
	memcpy(out,option->data,length);
	out[length]=0;
	return out;
}

void dhcp_server_store_mark(dhcpd*d,uint64_t now)
{
	if(!d||d->store_dirty)return;
	d->store_dirty=true;
	d->store_due_ms=now+SERVER_STORE_DEBOUNCE_MS;
}

int dhcp_server_store_flush(dhcpd*d,uint64_t now)
{
	int r;
	if(!d||!d->store_dirty||now<d->store_due_ms)return 0;
	if((r=dhcp_server_store_save(d))){
		d->store_due_ms=now+SERVER_STORE_RETRY_MS;
		return r;
	}
	d->store_dirty=false;
	return 0;
}

int dhcp_server_lease_apply(dhcp_server*server,const uint8_t*hardware,
	size_t hardware_len,const uint8_t*client_id,size_t client_id_len,
	uint32_t address,uint32_t duration_ms,uint64_t now,const char*hostname)
{
	dhcp_server_lease*l=dhcp_server_lease_find(server,address);
	if(!l||!hardware||!hardware_len||hardware_len>sizeof(l->hardware)||
	   client_id_len>sizeof(l->client_id))return EINVAL;
	l->state=DHCP_ADDRESS_BOUND;
	l->hardware_len=hardware_len;
	memcpy(l->hardware,hardware,hardware_len);
	l->client_id_len=client_id_len;
	if(client_id_len)memcpy(l->client_id,client_id,client_id_len);
	if(hostname)strlcpy(l->hostname,hostname,sizeof(l->hostname));
	l->acquired_ms=now;
	l->expire_ms=duration_ms==DHCPD_LEASE_INFINITE?UINT64_MAX:now+duration_ms;
	l->durable=true;
	return 0;
}

static dhcp_server_lease*pending_lease(dhcp_server*server,
	dhcp_pending_offer*pending)
{
	return pending->lease<server->nleases?&server->leases[pending->lease]:NULL;
}

static void remove_pending(dhcp_server*server,size_t at)
{
	if(at>=server->npending)return;
	memmove(&server->pending[at],&server->pending[at+1],
		(server->npending-at-1)*sizeof(server->pending[0]));
	server->npending--;
}

static void pending_offer(dhcpd*d,dhcp_server*server,uint64_t now)
{
	for(size_t i=0;i<server->npending;){
		dhcp_pending_offer*p=&server->pending[i];
		dhcp_server_lease*l=pending_lease(server,p);
		if(!l||l->state!=DHCP_ADDRESS_PROBING){
			remove_pending(server,i);
			continue;
		}
		if(p->probes>=3){
			dhcp_packet request;
			l->state=DHCP_ADDRESS_OFFERED;
			l->offered_ms=now;
			l->expire_ms=now+DHCPD_OFFER_MS;
			memset(&request,0,sizeof(request));
			request.xid=p->xid;
			request.flags=p->flags;
			request.hlen=(uint8_t)p->hardware_len;
			request.htype=1;
			request.op=1;
			memcpy(request.chaddr,p->hardware,p->hardware_len);
			(void)send_reply(server,&request,DHCP_OFFER,l->address,
				UINT32_MAX);
			dhcp_server_publish(d,server,"lease-offered");
			remove_pending(server,i);
			continue;
		}
		if(now>=p->next_probe){
			if(arp_conflict(server,l->address)){
				l->state=DHCP_ADDRESS_DECLINED;
				l->expire_ms=now+DHCPD_DECLINE_MS;
				l->durable=true;
				dhcp_server_publish(d,server,"conflict");
				remove_pending(server,i);
				continue;
			}
			(void)dhcp_server_probe_address(server,l->address);
			p->probes++;
			p->next_probe=now+SERVER_PROBE_INTERVAL_MS;
		}
		i++;
	}
}

static uint32_t reply_destination(const dhcp_packet*request,uint32_t yiaddr,
	bool nak)
{
	if(nak)return UINT32_MAX;
	if(request->ciaddr)return request->ciaddr;
	if(request->flags&0x8000U)return UINT32_MAX;
	return yiaddr?yiaddr:UINT32_MAX;
}

static int handle_discover(dhcpd*d,dhcp_server*server,
	const dhcp_packet*request,uint64_t now)
{
	const uint8_t*client_id;
	size_t client_id_len;
	char hostname_buffer[64];
	const char*hostname;
	uint32_t requested=0;
	dhcp_server_lease*l;
	dhcp_pending_offer*p;
	const dhcp_option*option=dhcp_option_find(request,50);
	if(option){
		if(option->length!=4)return 0;
		requested=read_be32_local(option->data);
	}
	client_id=request_client_id(request,&client_id_len);
	hostname=request_hostname(request,hostname_buffer,sizeof(hostname_buffer));
	expire_leases(d,server,now);
	l=available_lease(server,request->chaddr,request->hlen,client_id,
		client_id_len,requested);
	if(!l||server->npending>=ARRAY_SIZE(server->pending))return 0;
	if(l->state==DHCP_ADDRESS_PROBING||l->state==DHCP_ADDRESS_OFFERED)
		return 0;
	l->state=DHCP_ADDRESS_PROBING;
	l->expire_ms=now+DHCPD_OFFER_MS;
	l->hardware_len=request->hlen;
	memcpy(l->hardware,request->chaddr,request->hlen);
	l->client_id_len=client_id_len;
	if(client_id_len)memcpy(l->client_id,client_id,client_id_len);
	if(hostname)strlcpy(l->hostname,hostname,sizeof(l->hostname));
	p=&server->pending[server->npending++];
	memset(p,0,sizeof(*p));
	p->used=true;
	p->lease=(unsigned)(l-server->leases);
	p->xid=request->xid;
	p->flags=request->flags;
	p->requested=requested;
	p->hardware_len=request->hlen;
	memcpy(p->hardware,request->chaddr,request->hlen);
	p->client_id_len=client_id_len;
	if(client_id_len)memcpy(p->client_id,client_id,client_id_len);
	if(hostname)strlcpy(p->hostname,hostname,sizeof(p->hostname));
	p->next_probe=now;
	dhcp_server_publish(d,server,"lease-probing");
	return 0;
}

static bool wrong_subnet(const dhcp_server*server,uint32_t address)
{
	uint32_t mask=prefix_mask(server->config.prefix);
	return address&&((address&mask)!=(server->config.address&mask));
}

static void deliver(dhcpd*d,dhcp_server*server,const dhcp_packet*request,
	uint8_t type,uint32_t address,const char*event)
{
	(void)send_reply(server,request,type,address,
		reply_destination(request,address,type==DHCP_NAK));
	dhcp_server_publish(d,server,event);
}

static int handle_request(dhcpd*d,dhcp_server*server,
	const dhcp_packet*request,uint64_t now)
{
	const uint8_t*client_id;
	size_t client_id_len;
	char hostname_buffer[64];
	const char*hostname;
	const dhcp_option*server_option=dhcp_option_find(request,54);
	const dhcp_option*requested_option=dhcp_option_find(request,50);
	uint32_t selected=0,requested=0,target=0;
	dhcp_server_lease*l;
	bool renewing;
	dhcp_lease_state old_state;
	uint64_t old_expire;
	char old_hostname[sizeof(l->hostname)];
	if(server_option){
		if(server_option->length!=4)return 0;
		selected=read_be32_local(server_option->data);
	}
	if(requested_option){
		if(requested_option->length!=4)return 0;
		requested=read_be32_local(requested_option->data);
	}
	if(selected&&selected!=server->config.address)return 0;
	client_id=request_client_id(request,&client_id_len);
	hostname=request_hostname(request,hostname_buffer,sizeof(hostname_buffer));
	if(request->ciaddr)target=request->ciaddr;
	else if(requested)target=requested;
	if(!target)return 0;
	if(wrong_subnet(server,target)){
		if(server->config.authoritative)deliver(d,server,request,DHCP_NAK,0,
			"lease-nak");
		return 0;
	}
	l=dhcp_server_lease_find(server,target);
	if(!l)return 0;
	if(l->state!=DHCP_ADDRESS_OFFERED&&l->state!=DHCP_ADDRESS_BOUND)return 0;
	if(!same_client(l,request->chaddr,request->hlen,client_id,client_id_len))
		return 0;
	if(!server->config.authoritative&&l->state!=DHCP_ADDRESS_OFFERED&&
	   l->state!=DHCP_ADDRESS_BOUND)return 0;
	renewing=l->state==DHCP_ADDRESS_BOUND;
	old_state=l->state;
	old_expire=l->expire_ms;
	strlcpy(old_hostname,l->hostname,sizeof(old_hostname));
	if(dhcp_server_lease_apply(server,request->chaddr,request->hlen,
	   client_id,client_id_len,target,server->config.lease_seconds*1000U,
	   now,hostname))return EIO;
	if(l->state!=old_state||l->expire_ms!=old_expire||
	   strcmp(l->hostname,old_hostname))dhcp_server_store_mark(d,now);
	deliver(d,server,request,DHCP_ACK,target,
		renewing?"lease-renewed":"lease-bound");
	return 0;
}

static int handle_release(dhcpd*d,dhcp_server*server,
	const dhcp_packet*request,uint64_t now)
{
	const uint8_t*client_id;
	size_t client_id_len;
	dhcp_server_lease*l=dhcp_server_lease_find(server,request->ciaddr);
	client_id=request_client_id(request,&client_id_len);
	if(!l||l->state!=DHCP_ADDRESS_BOUND||
	   !same_client(l,request->chaddr,request->hlen,client_id,client_id_len))
		return 0;
	memset(l,0,sizeof(*l));
	l->address=request->ciaddr;
	l->state=DHCP_ADDRESS_FREE;
	dhcp_server_publish(d,server,"lease-released");
	dhcp_server_store_mark(d,now);
	return 0;
}

static int handle_decline(dhcpd*d,dhcp_server*server,
	const dhcp_packet*request,uint64_t now)
{
	const dhcp_option*option=dhcp_option_find(request,50);
	const uint8_t*client_id;
	size_t client_id_len;
	uint32_t address;
	dhcp_server_lease*l;
	if(!option||option->length!=4)return 0;
	address=read_be32_local(option->data);
	client_id=request_client_id(request,&client_id_len);
	l=dhcp_server_lease_find(server,address);
	if(!l||(l->state!=DHCP_ADDRESS_OFFERED&&l->state!=DHCP_ADDRESS_BOUND))
		return 0;
	if(!same_client(l,request->chaddr,request->hlen,client_id,client_id_len))
		return 0;
	l->state=DHCP_ADDRESS_DECLINED;
	l->expire_ms=now+DHCPD_DECLINE_MS;
	l->durable=true;
	dhcp_server_publish(d,server,"lease-declined");
	dhcp_server_store_mark(d,now);
	return 0;
}

static int dispatch(dhcpd*d,dhcp_server*server,const dhcp_packet*request,
	uint32_t source,uint32_t destination,uint64_t now)
{
	uint8_t type;
	if(request->giaddr)return 0;
	if(dhcp_option_find(request,82))return 0;
	if(request->hlen!=6||!memcmp(request->chaddr,
	   (const uint8_t[6]){0},6))return 0;
	if(source&&destination!=UINT32_MAX&&
	   destination!=server->config.address&&destination!=server->config.broadcast&&
	   destination!=request->ciaddr)return 0;
	if(dhcp_packet_message_type(request,&type))return 0;
	if(type==DHCP_DISCOVER||type==DHCP_REQUEST||type==DHCP_RELEASE||
	   type==DHCP_DECLINE)
		if(!rate_allow(server,request->chaddr,now))return 0;
	switch(type){
		case DHCP_DISCOVER:return handle_discover(d,server,request,now);
		case DHCP_REQUEST:return handle_request(d,server,request,now);
		case DHCP_RELEASE:return handle_release(d,server,request,now);
		case DHCP_DECLINE:return handle_decline(d,server,request,now);
		case DHCP_INFORM:
			if(!request->ciaddr)return 0;
			(void)send_reply(server,request,DHCP_ACK,0,
				reply_destination(request,0,false));
			dhcp_server_publish(d,server,"lease-inform");
			return 0;
		default:return 0;
	}
}

int dhcp_server_handle(dhcpd*d,dhcp_server*server,const uint8_t*data,
	size_t length,uint32_t source,uint32_t destination,uint64_t now)
{
	dhcp_packet*packet=malloc(sizeof(*packet));
	int r;
	if(!packet)return ENOMEM;
	r=dhcp_server_packet_parse(data,length,packet,&source,&destination);
	if(!r)r=dispatch(d,server,packet,source,destination,now);
	free(packet);
	return r;
}

int dhcp_server_receive(dhcpd*d,dhcp_server*server)
{
	uint8_t*buffer=malloc(DHCPD_PACKET_MAX);
	uint64_t now=net_now_ms();
	int result=0;
	if(!buffer){
		free(buffer);
		return ENOMEM;
	}
	for(unsigned burst=0;burst<32;burst++){
		uint32_t source=0,destination=0;
		int r;
		ssize_t got=recv(server->socket,buffer,DHCPD_PACKET_MAX,0);
		if(got<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)break;
			result=errno;
			break;
		}
		if(got<=0)break;
		r=dhcp_server_handle(d,server,buffer,(size_t)got,source,destination,
			now);
		if(r==ENOMEM){
			result=r;
			break;
		}
	}
	free(buffer);
	return result;
}

int dhcp_server_poll(dhcpd*d,dhcp_server*server,uint64_t now)
{
	if(!server->running)return 0;
	pending_offer(d,server,now);
	expire_leases(d,server,now);
	return 0;
}

/* When dhcp_server_poll() has work again; UINT64_MAX for never. */
uint64_t dhcp_server_next_deadline(const dhcp_server*server)
{
	uint64_t next=UINT64_MAX;
	if(!server->running)return next;
	for(size_t i=0;i<server->npending;i++)
		next=MIN(next,server->pending[i].next_probe);
	for(size_t i=0;i<server->nleases;i++)
		if(server->leases[i].state!=DHCP_ADDRESS_FREE)
			next=MIN(next,server->leases[i].expire_ms);
	return next;
}

static int create_server_objects(dhcpd*d,dhcp_server*server)
{
	char path[NETD_PATH_MAX];
	cJSON*empty=cJSON_CreateObject();
	ipcbus_writer writer;
	int r;
	if(server->state_prop>=0)return 0;
	if(!empty)return ENOMEM;
	if(snprintf(path,sizeof(path),DHCPD_BUS_PATH"/Servers/%s",
	   server->config.id)>=(int)sizeof(path)){
		cJSON_Delete(empty);
		return ENAMETOOLONG;
	}
	server->state_prop=ipcbus_create_property(d->bus,path,"State",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(server->state_prop<0){
		cJSON_Delete(empty);
		return errno;
	}
	if(ipcbus_chmod(server->state_prop,0444)<0){
		cJSON_Delete(empty);
		return errno;
	}
	server->events=ipcbus_create_channel(d->bus,path,"Events");
	if(server->events<0){
		cJSON_Delete(empty);
		return errno;
	}
	if(ipcbus_chmod(server->events,0444)<0){
		cJSON_Delete(empty);
		return errno;
	}
	server->leases_method=ipcbus_create_method(d->bus,path,"Leases",
		dhcp_server_method_leases,server);
	if(server->leases_method<0||ipcbus_chmod(server->leases_method,0500)<0){
		cJSON_Delete(empty);
		return errno;
	}
	ipcbus_writer_init(&writer,NULL,0);
	net_json_write(&writer,empty);
	cJSON_Delete(empty);
	r=ipcbus_property_set_writer(server->state_prop,&writer);
	ipcbus_writer_fini(&writer);
	return r<0?errno:0;
}

void dhcp_server_publish(dhcpd*d,dhcp_server*server,const char*kind)
{
	cJSON*state=cJSON_CreateObject(),*event=NULL;
	unsigned active=0,offered=0,declined=0;
	if(!server||!state)return;
	for(size_t i=0;i<server->nleases;i++){
		if(server->leases[i].state==DHCP_ADDRESS_BOUND)active++;
		else if(server->leases[i].state==DHCP_ADDRESS_PROBING||
			server->leases[i].state==DHCP_ADDRESS_OFFERED)offered++;
		else if(server->leases[i].state==DHCP_ADDRESS_DECLINED)declined++;
	}
	cJSON_AddStringToObject(state,"id",server->config.id);
	cJSON_AddStringToObject(state,"link",server->config.link);
	cJSON_AddBoolToObject(state,"running",server->running);
	{
		char text[INET_ADDRSTRLEN],text2[INET_ADDRSTRLEN];
		uint32_t address=htonl(server->config.pool_start);
		uint32_t end=htonl(server->config.pool_end);
		if(inet_ntop(AF_INET,&address,text,sizeof(text)))cJSON_AddStringToObject(state,"pool_start",text);
		if(inet_ntop(AF_INET,&end,text2,sizeof(text2)))cJSON_AddStringToObject(state,"pool_end",text2);
	}
	cJSON_AddNumberToObject(state,"active",active);
	cJSON_AddNumberToObject(state,"offered",offered);
	cJSON_AddNumberToObject(state,"declined",declined);
	{
		cJSON*error=cJSON_CreateObject();
		if(error){
			cJSON_AddNumberToObject(error,"code",server->last_error[0]?EIO:0);
			cJSON_AddStringToObject(error,"name",server->last_error[0]?
				"Failed":"None");
			cJSON_AddStringToObject(error,"message",server->last_error);
			cJSON_AddItemToObject(state,"last_error",error);
		}
	}
	if(server->state_prop>=0){
		ipcbus_writer writer;
		ipcbus_writer_init(&writer,NULL,0);
		net_json_write(&writer,state);
		(void)ipcbus_property_set_writer(server->state_prop,&writer);
		ipcbus_writer_fini(&writer);
	}
	event=cJSON_CreateObject();
	if(event){
		cJSON_AddStringToObject(event,"kind",kind?:"state-changed");
		cJSON_AddStringToObject(event,"server",server->config.id);
		cJSON_AddStringToObject(event,"link",server->config.link);
		if(server->events>=0){
			ipcbus_writer writer;
			ipcbus_writer_init(&writer,NULL,0);
			net_json_write(&writer,event);
			(void)ipcbus_send_channel_writer(server->events,&writer);
			ipcbus_writer_fini(&writer);
		}
	}
	/* netd keeps the server list and only listens here; never a client's kind. */
	if(event&&d->events>=0){
		ipcbus_writer writer;
		cJSON_ReplaceItemInObjectCaseSensitive(event,"kind",
			cJSON_CreateString("server-changed"));
		ipcbus_writer_init(&writer,NULL,0);
		net_json_write(&writer,event);
		(void)ipcbus_send_channel_writer(d->events,&writer);
		ipcbus_writer_fini(&writer);
	}
	cJSON_Delete(event);
	cJSON_Delete(state);
}

static cJSON*lease_json(const dhcp_server*server,const dhcp_server_lease*l,
	uint64_t now)
{
	cJSON*item=cJSON_CreateObject();
	char text[INET_ADDRSTRLEN],server_text[INET_ADDRSTRLEN];
	uint32_t address=htonl(l->address),server_address=htonl(
		server->config.address);
	if(!item)return NULL;
	if(inet_ntop(AF_INET,&address,text,sizeof(text)))
		cJSON_AddStringToObject(item,"address",text);
	if(inet_ntop(AF_INET,&server_address,server_text,sizeof(server_text)))
		cJSON_AddStringToObject(item,"server",server_text);
	if(l->hardware_len){
		char*hex=net_hex_encode(l->hardware,l->hardware_len);
		if(hex){cJSON_AddStringToObject(item,"hardware_hex",hex);free(hex);}
	}
	if(l->client_id_len){
		char*hex=net_hex_encode(l->client_id,l->client_id_len);
		if(hex){cJSON_AddStringToObject(item,"client_id_hex",hex);free(hex);}
	}
	if(l->hostname[0])cJSON_AddStringToObject(item,"hostname",l->hostname);
	cJSON_AddStringToObject(item,"state",l->state==DHCP_ADDRESS_BOUND?"bound":
		l->state==DHCP_ADDRESS_OFFERED?"offered":
		l->state==DHCP_ADDRESS_PROBING?"offered":
		l->state==DHCP_ADDRESS_DECLINED?"declined":"free");
	cJSON_AddNumberToObject(item,"acquired_ms",(double)l->acquired_ms);
	cJSON_AddNumberToObject(item,"expire_ms",(double)l->expire_ms);
	cJSON_AddNumberToObject(item,"remaining_ms",l->expire_ms>now?
		(double)(l->expire_ms-now):0);
	return item;
}

int dhcp_server_snapshot_leases(dhcp_server*server,ipcbus_call*call)
{
	cJSON*array=cJSON_CreateArray();
	char*text=NULL;
	size_t size=0;
	void*map=NULL;
	uint64_t now=net_now_ms();
	int fd,r;
	if(!array)return -ENOMEM;
	for(size_t i=0;i<server->nleases;i++){
		if(server->leases[i].state==DHCP_ADDRESS_FREE)continue;
		cJSON*item=lease_json(server,&server->leases[i],now);
		if(item)cJSON_AddItemToArray(array,item);
	}
	text=net_json_print(array,&size);
	cJSON_Delete(array);
	if(!text)return -ENOMEM;
	if((fd=ipcbus_shm_create("dhcp-server-leases",size,&map))<0){
		free(text);
		return -errno;
	}
	memcpy(map,text,size);
	free(text);
	munmap(map,size);
	{
		ipcbus_writer writer;
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"data");
		ipcbus_write_shm(&writer,fd,0,size,false);
		ipcbus_write_key(&writer,"size");
		ipcbus_write_int(&writer,(int64_t)size);
		ipcbus_write_key(&writer,"version");
		ipcbus_write_int(&writer,1);
		ipcbus_write_map_end(&writer);
		r=ipcbus_reply_writer(call,0,&writer);
		ipcbus_writer_fini(&writer);
	}
	close(fd);
	return r<0?-errno:r;
}

int dhcp_server_method_leases(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data)
{
	(void)bus;
	if(!ipcbus_peer_capable(msg,CAP_NET_ADMIN))return -EACCES;
	return dhcp_server_snapshot_leases(data,call);
}

bool dhcp_server_owns(dhcp_server*server,uint32_t address)
{
	return server&&server->configured&&address>=server->config.pool_start&&
		address<=server->config.pool_end;
}
