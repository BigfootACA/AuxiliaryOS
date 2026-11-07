/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<linux/filter.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>
#include<netinet/in.h>
#include<net/if.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include<sys/socket.h>
#include<unistd.h>
#include"dhcpd.h"

#define RETRY_MS 4000U
#define MAX_ATTEMPTS 4U
#define PROBE_MS 1000U
#define DECLINE_MS 10000U
#define RX_BURST 32U

#ifdef CONFIG_SELFTEST
unsigned dhcp_test_sent_requests;
#endif

const struct sock_filter dhcp_reply_filter[]={
	{BPF_LD|BPF_B|BPF_ABS,0,0,9},
	{BPF_JMP|BPF_JEQ|BPF_K,0,6,IPPROTO_UDP},
	{BPF_LD|BPF_H|BPF_ABS,0,0,6},
	{BPF_JMP|BPF_JSET|BPF_K,4,0,0x3fff},
	{BPF_LDX|BPF_B|BPF_MSH,0,0,0},
	{BPF_LD|BPF_H|BPF_IND,0,0,2},
	{BPF_JMP|BPF_JEQ|BPF_K,0,1,68},
	{BPF_RET|BPF_K,0,0,0xffff},
	{BPF_RET|BPF_K,0,0,0},
};
const unsigned dhcp_reply_filter_len=
	sizeof(dhcp_reply_filter)/sizeof(dhcp_reply_filter[0]);

static int attach_filter(int fd){
	struct sock_fprog program={
		.len=(unsigned short)dhcp_reply_filter_len,
		.filter=(struct sock_filter*)dhcp_reply_filter,
	};
	if(setsockopt(fd,SOL_SOCKET,SO_ATTACH_FILTER,&program,
	   sizeof(program))<0)return errno;
	return 0;
}

static void state(dhcpd*d,dhcp_client*c,const char*name,const char*reason){
	if(strcmp(c->state,name)||reason)
		strlcpy(c->last_error,reason?: "",sizeof(c->last_error));
	strlcpy(c->state,name,sizeof(c->state));
	dhcp_client_publish(d,c,"state-changed");
}

static int open_packet(dhcp_client*c){
	struct sockaddr_ll address={.sll_family=AF_PACKET,
		.sll_protocol=htons(ETH_P_IP),.sll_ifindex=(int)c->ifindex};
	int r;
	if(c->socket>=0)return 0;
	c->socket=socket(AF_PACKET,SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK,
		htons(ETH_P_IP));
	if(c->socket<0)return errno;
	if((r=attach_filter(c->socket))){
		close(c->socket);c->socket=-1;return r;
	}
	if(bind(c->socket,(struct sockaddr*)&address,sizeof(address))<0){
		int r=errno;
		close(c->socket);c->socket=-1;return r;
	}
	return 0;
}

static int send_request(dhcpd*d,dhcp_client*c,uint32_t type,uint32_t requested,
	uint32_t server){
	struct sockaddr_ll address={.sll_family=AF_PACKET,
		.sll_protocol=htons(ETH_P_IP),.sll_ifindex=(int)c->ifindex,
		.sll_halen=ETH_ALEN,.sll_addr={0xff,0xff,0xff,0xff,0xff,0xff}};
	uint8_t*packet;
	size_t length;
	ssize_t wrote;
	int r;
	(void)d;
	if(!(packet=malloc(DHCPD_PACKET_MAX)))return ENOMEM;
	if((r=open_packet(c))){free(packet);return r;}
	if((r=dhcp_packet_build_request(c,type,requested,server,packet,
		DHCPD_PACKET_MAX,&length))){free(packet);return r;}
	wrote=sendto(c->socket,packet,length,0,(struct sockaddr*)&address,
		sizeof(address));
#ifdef CONFIG_SELFTEST
	dhcp_test_sent_requests++;
#endif
	free(packet);
	return wrote==(ssize_t)length?0:errno;
}

static uint32_t number(void){
	uint32_t value=0;
	if(getrandom(&value,sizeof(value),0)!=(ssize_t)sizeof(value))
		value=(uint32_t)net_now_ms()^(uint32_t)getpid()^(uint32_t)(uintptr_t)value;
	return value?:1;
}

static int begin(dhcpd*d,dhcp_client*c,bool reboot){
	uint64_t jitter=number()%1001;
	c->xid=number();
	c->attempts=0;
	c->renew_attempts=0;
	c->selected_server=reboot?c->lease.server_raw:0;
	c->offered=0;
	c->requested=reboot?c->lease.address_raw:0;
	c->apply_lease_id=0;c->apply_deadline=0;c->apply_event[0]=0;
	c->deadline=net_now_ms()+jitter;
	state(d,c,reboot?"init-reboot":"init",NULL);
	return 0;
}

static int discover(dhcpd*d,dhcp_client*c){
	uint32_t type=c->requested?DHCP_REQUEST:DHCP_DISCOVER;
	int r;
	c->attempts++;
	c->xid=number();
	c->deadline=net_now_ms()+RETRY_MS;
	state(d,c,c->requested?"init-reboot":"selecting",NULL);
	r=send_request(d,c,type,c->requested,0);
	if(r)strlcpy(c->last_error,strerror(r),sizeof(c->last_error));
	dhcp_client_publish(d,c,"state-changed");
	return r;
}

static int renew(dhcpd*d,dhcp_client*c,bool rebind,uint64_t now){
	uint64_t delay,limit;
	int r;
	if(!strcmp(c->state,"renewing")||!strcmp(c->state,"rebinding")){
		if(c->renew_attempts<4)c->renew_attempts++;
	}else c->renew_attempts=0;
	delay=(uint64_t)RETRY_MS<<c->renew_attempts;
	if(!c->lease.infinite){
		limit=c->lease.expire_ms;
		if(!rebind&&c->lease.rebind_ms&&c->lease.rebind_ms<limit)
			limit=c->lease.rebind_ms;
		if(limit&&now+delay>limit)
			delay=limit>now?limit-now:1;
	}
	c->xid=number();
	c->deadline=now+delay;
	state(d,c,rebind?"rebinding":"renewing",NULL);
	r=send_request(d,c,DHCP_REQUEST,0,0);
	if(r)strlcpy(c->last_error,strerror(r),sizeof(c->last_error));
	return r;
}

static int decline(dhcpd*d,dhcp_client*c,uint64_t now){
	(void)send_request(d,c,DHCP_DECLINE,c->offered,c->selected_server);
	c->lease_valid=false;c->offered=0;c->selected_server=0;c->requested=0;
	memset(&c->lease,0,sizeof(c->lease));
	dhcp_arp_close(c);
	begin(d,c,false);
	// let the server release the declined address before asking again
	c->deadline=now+DECLINE_MS;
	return 0;
}

static int installed(dhcpd*d,dhcp_client*c){
	char text[INET_ADDRSTRLEN];
	uint32_t address=htonl(c->lease.address_raw);
	if(!inet_ntop(AF_INET,&address,text,sizeof(text)))
		return EINVAL;
	strlcpy(c->lease.address,text,sizeof(c->lease.address));
	c->lease_valid=true;
	c->had_lease=false;
	memset(&c->previous,0,sizeof(c->previous));
	c->probing=false;
	c->probe_count=0;
	dhcp_arp_close(c);
	(void)dhcp_lease_save(c);
	state(d,c,"bound",NULL);
	dhcp_client_publish(d,c,c->apply_event[0]?c->apply_event:"bound");
	return 0;
}

static void propose(dhcpd*d,dhcp_client*c,uint64_t now){
	c->probing=false;
	c->probe_count=0;
	c->apply_deadline=now+2000;
	dhcp_arp_close(c);
	state(d,c,"wait-apply",NULL);
	dhcp_client_publish(d,c,"lease-offered");
}

static int probe(dhcpd*d,dhcp_client*c,uint64_t now){
	bool conflict=false;
	int r;
	if(!c->probing){
		c->probing=true;c->probe_count=0;c->probe_deadline=now;
	}
	if((r=dhcp_arp_open(c)))goto retry;
	if(now<c->probe_deadline)return 0;
	if((r=dhcp_arp_check(c,c->lease.address_raw,&conflict)))goto retry;
	if(conflict)return decline(d,c,now);
	if(c->probe_count<3){
		if((r=dhcp_arp_probe(c,c->lease.address_raw)))goto retry;
		c->probe_count++;
		c->probe_deadline=now+PROBE_MS;
		return 0;
	}
	propose(d,c,now);
	return 0;
retry:
	c->probe_deadline=now+PROBE_MS;
	return r;
}

static bool response_acceptable(dhcp_client*c,const dhcp_packet*packet,
	bool rebinding,uint32_t*server){
	unsigned prefix;
	bool fixed=!strcmp(c->state,"requesting")||
		!strcmp(c->state,"init-reboot");
	if(dhcp_packet_server_id(packet,server))return false;
	if(c->selected_server&&*server!=c->selected_server&&!rebinding)
		return false;
	if(!packet->yiaddr)return false;
	if(dhcp_packet_lease_prefix(packet,c,&prefix)||
	   !dhcp_address_usable(packet->yiaddr,prefix))return false;
	if(fixed&&c->requested&&packet->yiaddr!=c->requested)return false;
	return true;
}

void dhcp_client_handle(dhcpd*d,dhcp_client*c,const dhcp_packet*packet,
	uint8_t type){
	bool rebinding=!strcmp(c->state,"rebinding");
	if(type==DHCP_OFFER){
		uint32_t server;
		if(strcmp(c->state,"selecting"))return;
		if(!response_acceptable(c,packet,false,&server)){
			c->selected_server=0;
			return;
		}
		c->selected_server=server;
		c->offered=packet->yiaddr;
		c->requested=packet->yiaddr;
		c->xid=number();
		c->attempts=1;
		c->deadline=net_now_ms()+RETRY_MS;
		state(d,c,"requesting",NULL);
		send_request(d,c,DHCP_REQUEST,c->offered,c->selected_server);
	}else if(type==DHCP_ACK){
		dhcp_lease *lease;
		bool same_lease;
		const char*exchange=c->state;
		int r;
		uint32_t server;
		if(strcmp(c->state,"requesting")&&strcmp(c->state,"renewing")&&
		   !rebinding&&strcmp(c->state,"init-reboot"))return;
		if(!response_acceptable(c,packet,rebinding,&server))return;
		if(!(lease=malloc(sizeof(*lease))))return;
		if((r=dhcp_options_apply(d,c,packet,lease))){
			free(lease);
			return;
		}
		c->selected_server=server;
		same_lease=c->lease_valid&&c->lease.address_raw==packet->yiaddr;
		if((lease->id=++d->next_lease_id)==0)
			lease->id=++d->next_lease_id;
		if(c->lease_valid)c->previous=c->lease;
		c->had_lease=c->lease_valid;
		c->lease=*lease;
		free(lease);
		c->lease_valid=false;
		c->offered=packet->yiaddr;
		c->requested=packet->yiaddr;
		c->apply_lease_id=c->lease.id;
		strlcpy(c->apply_event,!strcmp(exchange,"renewing")?"renewed":
			rebinding?"rebound":"bound",sizeof(c->apply_event));
		dhcp_arp_close(c);
		if(same_lease)propose(d,c,net_now_ms());
		else{
			state(d,c,"probing",NULL);
			probe(d,c,net_now_ms());
		}
	}else if(type==DHCP_NAK){
		uint32_t server;
		if(strcmp(c->state,"requesting")&&strcmp(c->state,"renewing")&&
		   !rebinding&&strcmp(c->state,"init-reboot"))return;
		if(dhcp_packet_server_id(packet,&server)||
		   (c->selected_server&&server!=c->selected_server&&!rebinding))return;
		c->lease_valid=false;c->offered=0;c->selected_server=0;c->requested=0;
		memset(&c->lease,0,sizeof(c->lease));
		dhcp_arp_close(c);
		begin(d,c,false);
		dhcp_client_publish(d,c,"nak");
	}
}

static ssize_t socket_receive(void*private,void*buffer,size_t length){
	return recv(*(int*)private,buffer,length,0);
}

int dhcp_client_receive_burst(dhcpd*d,dhcp_client*c,
	dhcp_receive_func receive,void*private){
	uint8_t*data;dhcp_packet*packet;
	if(!(data=malloc(DHCPD_PACKET_MAX)))return ENOMEM;
	if(!(packet=malloc(sizeof(*packet)))){free(data);return ENOMEM;}
	for(unsigned burst=0;burst<RX_BURST;burst++){
		ssize_t got=receive(private,data,DHCPD_PACKET_MAX);
		uint8_t type;
		int r;
		if(got<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR){
				free(packet);free(data);return 0;
			}
			r=errno;free(packet);free(data);return r;
		}
		if((r=dhcp_packet_parse(data,(size_t)got,c,packet)))continue;
		if(dhcp_packet_message_type(packet,&type))continue;
		dhcp_client_handle(d,c,packet,type);
	}
	free(packet);free(data);
	return 0;
}

int dhcp_client_receive(dhcpd*d,dhcp_client*c){
	return dhcp_client_receive_burst(d,c,socket_receive,&c->socket);
}

void dhcp_client_apply(dhcpd*d,dhcp_client*c,bool accepted,const char*error){
	if(strcmp(c->state,"wait-apply")||c->apply_lease_id!=c->lease.id)return;
	if(accepted){
		installed(d,c);
		return;
	}
	if(c->had_lease){
		c->lease=c->previous;
		c->lease_valid=true;
		c->had_lease=false;
		c->probing=false;
		c->probe_count=0;
		dhcp_arp_close(c);
		state(d,c,"bound",error?:"lease apply failed");
		return;
	}
	{
		bool valid=c->lease_valid;
		c->lease_valid=true;
		(void)send_request(d,c,DHCP_RELEASE,c->lease.address_raw,
			c->selected_server);
		c->lease_valid=valid;
	}
	c->lease_valid=false;c->offered=0;c->selected_server=0;c->requested=0;
	c->probing=false;c->probe_count=0;
	memset(&c->lease,0,sizeof(c->lease));
	dhcp_arp_close(c);
	begin(d,c,false);
	state(d,c,"init",error?:"lease apply failed");
	dhcp_client_publish(d,c,"error");
}

int dhcp_client_poll(dhcpd*d,dhcp_client*c,uint64_t now){
	int r;
	if(!c->started)return 0;
	if(c->socket>=0&&(r=dhcp_client_receive(d,c)))return r;
	if(!strcmp(c->state,"wait-link")){
		if(c->hardware_len==6)begin(d,c,c->lease.address_raw!=0);
		return 0;
	}
	if(!strcmp(c->state,"init")||!strcmp(c->state,"init-reboot")||
	   !strcmp(c->state,"selecting")){
		if(now<c->deadline)return 0;
		if(c->attempts>=MAX_ATTEMPTS){
			if(!strcmp(c->state,"init-reboot")){
				c->requested=0;c->selected_server=0;c->attempts=0;
				return discover(d,c);
			}
			state(d,c,"failed","DHCP timeout");
			dhcp_client_publish(d,c,"error");
			return 0;
		}
		return discover(d,c);
	}
	if(!strcmp(c->state,"requesting")){
		if(now<c->deadline)return 0;
		if(c->attempts++>=MAX_ATTEMPTS){
			state(d,c,"failed","DHCP request timeout");
			dhcp_client_publish(d,c,"error");
			return 0;
		}
		c->deadline=now+RETRY_MS;
		return send_request(d,c,DHCP_REQUEST,c->offered,c->selected_server);
	}
	if(!strcmp(c->state,"probing"))return probe(d,c,now);
	if(!strcmp(c->state,"wait-apply")){
		if(now>=c->apply_deadline)
			dhcp_client_apply(d,c,false,"lease apply timeout");
		return 0;
	}
	if(!strcmp(c->state,"bound")||!strcmp(c->state,"renewing")||
	   !strcmp(c->state,"rebinding")){
		if(c->lease.infinite){
			if(!strcmp(c->state,"bound"))return 0;
			if(now>=c->deadline)
				return renew(d,c,!strcmp(c->state,"rebinding"),now);
			return 0;
		}
		if(now>=c->lease.expire_ms){
			c->lease_valid=false;c->probing=false;c->selected_server=0;
			c->requested=0;
			c->apply_lease_id=0;c->apply_deadline=0;
			memset(&c->lease,0,sizeof(c->lease));
			dhcp_arp_close(c);
			state(d,c,"init","lease expired");
			dhcp_client_publish(d,c,"expired");
			return 0;
		}
		if(!strcmp(c->state,"bound")&&now>=c->lease.rebind_ms)
			return renew(d,c,true,now);
		if(!strcmp(c->state,"bound")&&now>=c->lease.renew_ms)
			return renew(d,c,false,now);
		if((!strcmp(c->state,"renewing")||!strcmp(c->state,"rebinding"))&&
		   now>=c->deadline){
			if(now>=c->lease.rebind_ms)return renew(d,c,true,now);
			return renew(d,c,false,now);
		}
	}
	return 0;
}

uint64_t dhcp_client_next_deadline(const dhcp_client*c){
	uint64_t deadline=UINT64_MAX;
	if(!c->started||!strcmp(c->state,"wait-link")||
	   !strcmp(c->state,"failed")||!strcmp(c->state,"stopped"))
		return deadline;
	if(!strcmp(c->state,"probing"))return c->probe_deadline;
	if(!strcmp(c->state,"wait-apply"))return c->apply_deadline;
	if(!strcmp(c->state,"init")||!strcmp(c->state,"init-reboot")||
	   !strcmp(c->state,"selecting")||!strcmp(c->state,"requesting")||
	   !strcmp(c->state,"renewing")||!strcmp(c->state,"rebinding"))
		return c->deadline;
	if(!strcmp(c->state,"bound")){
		if(c->lease.renew_ms)deadline=MIN(deadline,c->lease.renew_ms);
		if(c->lease.rebind_ms)deadline=MIN(deadline,c->lease.rebind_ms);
		if(c->lease.expire_ms)deadline=MIN(deadline,c->lease.expire_ms);
	}
	return deadline;
}

int dhcp_client_start(dhcpd*d,dhcp_client*c){
	int r;
	if(c->started)return 0;
	if((r=open_packet(c)))return r;
	c->started=true;
	if(c->hardware_len!=6){state(d,c,"wait-link",NULL);return 0;}
	(void)dhcp_lease_load(c);
	return begin(d,c,c->lease.address_raw!=0);
}

int dhcp_client_stop(dhcpd*d,dhcp_client*c,bool release){
	if(release&&c->lease_valid&&c->socket>=0&&
	   !send_request(d,c,DHCP_RELEASE,0,0))dhcp_lease_clear(c);
	dhcp_arp_close(c);
	if(c->socket>=0)close(c->socket);
	c->socket=-1;c->started=false;c->lease_valid=false;c->probing=false;
	c->had_lease=false;c->apply_lease_id=0;c->apply_deadline=0;
	memset(&c->lease,0,sizeof(c->lease));
	memset(&c->previous,0,sizeof(c->previous));
	state(d,c,"stopped",NULL);
	return 0;
}

int dhcp_client_release(dhcpd*d,dhcp_client*c){
	if(!c->lease_valid||c->socket<0)return 0;
	if(!send_request(d,c,DHCP_RELEASE,0,0))dhcp_lease_clear(c);
	return 0;
}

int dhcp_client_renew(dhcp_client*c){
	if(!c->started||!c->lease_valid)return EINVAL;
	c->xid=number();
	c->deadline=net_now_ms();
	strlcpy(c->state,"renewing",sizeof(c->state));
	(void)dhcp_client_worker_kick(c);
	return 0;
}
