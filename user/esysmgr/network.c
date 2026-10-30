/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Compatibility for the network units that predate netd
 *
 *   network:
 *     interface: eth0 | "eth*"              which, * for any characters
 *     up: bool                              the link up, true unless said
 *     mtu: bytes
 *     mac: "aa:bb:cc:dd:ee:ff"
 *     addresses: ["192.0.2.2/24", "2001:db8::2/64"]
 *     routes:
 *       - destination: default | 198.51.100.0/24 | 2001:db8:1::/48
 *         gateway: 192.0.2.1
 *         metric: 100
 *     dhcp: bool
 *     dhcp-wait: bool                       starting until a lease comes,
 *                                           within the unit's start timeout
 *     dns:
 *       servers: [192.0.2.53]
 *       search: [example.org]
 *
 * A network unit is an ephemeral netd profile. netd owns link setup,
 * addresses, routes, DHCP and resolv.conf; esysmgr only connects it,
 * waits for the bound lease and lets its reference go when stopped.
 */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<arpa/inet.h>
#include<net/if.h>
#include<net/if_arp.h>
#include<netinet/in.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<ipcbus.h>
#include<ipcbus-value.h>
#include"esysmgr.h"

typedef struct prefix{
	int family;
	uint8_t addr[16];
	uint8_t len;
}prefix;

typedef struct route{
	prefix dest;
	bool has_gateway;
	uint8_t gateway[16];
	uint32_t metric;
}route;

typedef struct net{
	char*interface;
	char**addresses;
	bool up;
	bool dhcp;
	bool dhcp_wait;
	char**dns;
	char**search;
	cfg*config;
	char connection[64];
	bool profile_set;
	bool waiting;
	bool registering;
}net;

#define NET(u) ((net*)(u)->data)

static void net_free(unit*u){
	net*n=NET(u);
	if(!n)return;
	free(n->interface);
	strv_free(n->addresses);
	strv_free(n->dns);
	strv_free(n->search);
	cfg_free(n->config);
	free(n);
	u->data=NULL;
}

/* ---------------------------------------------------------------- parsing */

#define FAIL(...) do{snprintf(error,len,__VA_ARGS__);return EINVAL;}while(0)

static bool parse_prefix(const char*text,prefix*p,bool need_len){
	char buf[INET6_ADDRSTRLEN+8],*slash;
	long l;
	char*end;
	if(strlen(text)>=sizeof(buf))return false;
	memcpy(buf,text,strlen(text)+1);
	if((slash=strchr(buf,'/')))*slash=0;
	else if(need_len)return false;
	memset(p,0,sizeof(*p));
	if(inet_pton(AF_INET,buf,p->addr)==1)p->family=AF_INET;
	else if(inet_pton(AF_INET6,buf,p->addr)==1)p->family=AF_INET6;
	else return false;
	l=p->family==AF_INET?32:128;
	if(slash){
		long v=strtol(slash+1,&end,10);
		if(!slash[1]||*end||v<0||v>l)return false;
		l=v;
	}
	p->len=(uint8_t)l;
	return true;
}

bool net_parse_mac(const char*text,uint8_t*mac){
	unsigned v[6];
	char tail;
	if(sscanf(text,"%x:%x:%x:%x:%x:%x%c",&v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&tail)!=6)return false;
	for(int i=0;i<6;i++){
		if(v[i]>255)return false;
		mac[i]=(uint8_t)v[i];
	}
	return true;
}

static int parse_route(unit*u,const cfg*c,route*r,char*error,size_t len){
	const char*dest,*gw;
	long metric;
	if(c->kind!=CFG_MAP)FAIL("%s: a route is a map",u->name);
	for(size_t i=0;i<c->count;i++)
		if(strcmp(c->keys[i],"destination")&&strcmp(c->keys[i],"gateway")&&strcmp(c->keys[i],"metric"))
			FAIL("%s: a route has no %s",u->name,c->keys[i]);
	memset(r,0,sizeof(*r));
	gw=cfg_str(cfg_get(c,"gateway"));
	if(!(dest=cfg_str(cfg_get(c,"destination")))||!strcmp(dest,"default")){
		prefix g;
		if(!gw||!parse_prefix(gw,&g,false))FAIL("%s: a default route needs a gateway",u->name);
		r->dest.family=g.family;
	}else if(!parse_prefix(dest,&r->dest,true))FAIL("%s: %s is not address/length",u->name,dest);
	if(gw){
		prefix g;
		if(!parse_prefix(gw,&g,false)||g.family!=r->dest.family)FAIL("%s: gateway %s is not of the route's family",u->name,gw);
		memcpy(r->gateway,g.addr,sizeof(r->gateway));
		r->has_gateway=true;
	}
	if(cfg_get(c,"metric")&&(!cfg_long(cfg_get(c,"metric"),&metric)||metric<0||metric>32766))
		FAIL("%s: metric is 0 to 32766",u->name);
	return 0;
}

static int net_parse(unit*u,const cfg*c,char*error,size_t len){
	net*n;
	long v;
	if(!c||c->kind!=CFG_MAP)FAIL("%s: a network needs a network: map",u->name);
	if(!(n=calloc(1,sizeof(*n))))return ENOMEM;
	u->data=n;
	n->up=true;
	for(size_t i=0;i<c->count;i++){
		const char*key=c->keys[i];
		const cfg*val=c->items[i];
		if(!strcmp(key,"interface")){
			const char*s=cfg_str(val);
			if(!s||!*s||strlen(s)>=IFNAMSIZ||strchr(s,'/'))FAIL("%s: interface is an interface's name, or a pattern of one",u->name);
			if(!(n->interface=strdup(s)))return ENOMEM;
		}else if(!strcmp(key,"up")){
			if(!cfg_bool(val,&n->up))FAIL("%s: up is true or false",u->name);
		}else if(!strcmp(key,"mtu")){
			if(!cfg_long(val,&v)||v<68||v>65535)FAIL("%s: mtu is 68 to 65535",u->name);
		}else if(!strcmp(key,"mac")){
			uint8_t mac[6];
			if(!cfg_str(val)||!net_parse_mac(cfg_str(val),mac))FAIL("%s: mac is six bytes as aa:bb:cc:dd:ee:ff",u->name);
		}else if(!strcmp(key,"addresses")){
			if(!(n->addresses=cfg_strings(val)))FAIL("%s: addresses is a list of address/length",u->name);
			for(size_t k=0;n->addresses[k];k++){
				prefix p;
				if(!parse_prefix(n->addresses[k],&p,true))FAIL("%s: %s is not address/length",u->name,n->addresses[k]);
			}
		}else if(!strcmp(key,"routes")){
			if(val->kind!=CFG_LIST)FAIL("%s: routes is a list",u->name);
			for(size_t k=0;k<val->count;k++){
				route r;
				if(parse_route(u,val->items[k],&r,error,len))return EINVAL;
			}
		}else if(!strcmp(key,"dhcp")){
			if(!cfg_bool(val,&n->dhcp))FAIL("%s: dhcp is true or false",u->name);
		}else if(!strcmp(key,"dhcp-wait")){
			if(!cfg_bool(val,&n->dhcp_wait))FAIL("%s: dhcp-wait is true or false",u->name);
		}else if(!strcmp(key,"dns")){
			const cfg*s;
			if(val->kind!=CFG_MAP)FAIL("%s: dns is a map of servers and search",u->name);
			for(size_t k=0;k<val->count;k++)
				if(strcmp(val->keys[k],"servers")&&strcmp(val->keys[k],"search"))FAIL("%s: dns has no %s",u->name,val->keys[k]);
			if((s=cfg_get(val,"servers"))){
				prefix p;
				if(!(n->dns=cfg_strings(s)))FAIL("%s: dns servers is a list of addresses",u->name);
				for(size_t k=0;n->dns[k];k++)if(!parse_prefix(n->dns[k],&p,false)||strchr(n->dns[k],'/'))
					FAIL("%s: dns server %s is not an address",u->name,n->dns[k]);
			}
			if((s=cfg_get(val,"search"))){
				if(!(n->search=cfg_strings(s)))FAIL("%s: dns search is a list of domains",u->name);
				for(size_t k=0;n->search[k];k++)if(!*n->search[k]||strpbrk(n->search[k]," \t\n#"))
					FAIL("%s: dns search %s is not a domain",u->name,n->search[k]);
			}
		}else FAIL("%s: a network has no %s",u->name,key);
	}
	if(!n->interface)FAIL("%s: a network needs an interface",u->name);
	if(n->dhcp_wait&&!n->dhcp)FAIL("%s: dhcp-wait needs dhcp",u->name);
	for(size_t i=0;n->dhcp&&n->addresses&&n->addresses[i];i++){
		prefix p;
		if(parse_prefix(n->addresses[i],&p,true)&&p.family==AF_INET)
			FAIL("%s: an IPv4 address of its own does not go with dhcp",u->name);
	}
	if(!(n->config=cfg_dup(c)))return ENOMEM;
	return 0;
}

/* ---------------------------------------------------------- link helpers */

static int inet_fd(int family){
	return family==AF_INET6?socket(AF_INET6,SOCK_RAW|SOCK_CLOEXEC,IPPROTO_ICMPV6):socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
}

int net_link_set(const char*name,uint32_t mtu,const uint8_t*mac){
	struct ifreq req;
	int fd=inet_fd(AF_INET),r=0;
	if(fd<0)return errno;
	memset(&req,0,sizeof(req));
	snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",name);
	if(mtu){
		req.ifr_mtu=(int)mtu;
		if(ioctl(fd,SIOCSIFMTU,&req)<0)r=errno;
	}
	if(!r&&mac){
		req.ifr_hwaddr.sa_family=ARPHRD_ETHER;
		memcpy(req.ifr_hwaddr.sa_data,mac,6);
		if(ioctl(fd,SIOCSIFHWADDR,&req)<0)r=errno;
	}
	close(fd);
	return r;
}

int net_link_up(const char*name){
	struct ifreq req;
	int fd=inet_fd(AF_INET),r=0;
	if(fd<0)return errno;
	memset(&req,0,sizeof(req));
	snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",name);
	if(ioctl(fd,SIOCGIFFLAGS,&req)<0)r=errno;
	else if(!(req.ifr_flags&IFF_UP)){
		req.ifr_flags|=IFF_UP;
		if(ioctl(fd,SIOCSIFFLAGS,&req)<0)r=errno;
	}
	close(fd);
	return r;
}

bool net_link_is_up(const char*name){
	struct ifreq req;
	int fd=inet_fd(AF_INET);
	bool up=false;
	if(fd<0)return false;
	memset(&req,0,sizeof(req));
	snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",name);
	if(ioctl(fd,SIOCGIFFLAGS,&req)==0)up=(req.ifr_flags&IFF_UP)!=0;
	close(fd);
	return up;
}

int net_link_down(const char*name){
	struct ifreq req;
	int fd=inet_fd(AF_INET),r=0;
	if(fd<0)return errno;
	memset(&req,0,sizeof(req));
	snprintf(req.ifr_name,sizeof(req.ifr_name),"%s",name);
	if(ioctl(fd,SIOCGIFFLAGS,&req)<0)r=errno;
	else if(req.ifr_flags&IFF_UP){
		req.ifr_flags&=~IFF_UP;
		if(ioctl(fd,SIOCSIFFLAGS,&req)<0)r=errno;
	}
	close(fd);
	return r;
}

bool net_matches(const char*pattern,const char*name){
	if(*pattern=='*'){
		for(const char*n=name;;n++){
			if(net_matches(pattern+1,n))return true;
			if(!*n)return false;
		}
	}
	if(!*pattern)return !*name;
	return *pattern==*name&&net_matches(pattern+1,name+1);
}

/* --------------------------------------------------------- netd adapter */

static bool bool_key(const char*key){
	return key&&(!strcmp(key,"up")||!strcmp(key,"dhcp")||
		!strcmp(key,"dhcp-wait"));
}

static bool int_key(const char*key){
	return key&&(!strcmp(key,"mtu")||!strcmp(key,"metric"));
}

static ipcbus_value*cfg_value(const cfg*c,const char*key){
	ipcbus_value*v;
	if(!c)return ipcbus_value_null();
	if(c->kind==CFG_NULL)return ipcbus_value_null();
	if(c->kind==CFG_SCALAR){
		bool b;
		long n;
		if(bool_key(key)&&cfg_bool(c,&b))return ipcbus_value_bool(b);
		if(int_key(key)&&cfg_long(c,&n))return ipcbus_value_int(n);
		return ipcbus_value_string(c->value);
	}
	if(c->kind==CFG_LIST){
		if(!(v=ipcbus_value_array()))return NULL;
		for(size_t i=0;i<c->count;i++){
			ipcbus_value*item=cfg_value(c->items[i],NULL);
			if(!item||ipcbus_value_append(v,item)<0){ipcbus_value_free(v);return NULL;}
		}
		return v;
	}
	if(!(v=ipcbus_value_map()))return NULL;
	for(size_t i=0;i<c->count;i++){
		ipcbus_value*item=cfg_value(c->items[i],c->keys[i]);
		if(!item||ipcbus_value_set(v,c->keys[i],item)<0){ipcbus_value_free(v);return NULL;}
	}
	return v;
}

static int netd_register(unit*u){
	net*n=NET(u);
	ipcbus_value*network;
	char state[24]="";
	int r=0;
	if(n->registering)return 0;
	n->registering=true;
	if(!(network=cfg_value(n->config,NULL))){r=ENOMEM;goto out;}
	if((r=bus_netd_profile_set(u->name,network,true)))goto out;
	n->profile_set=true;
	n->connection[0]=0;
	if((r=bus_netd_connect(u->name,n->connection,sizeof(n->connection))))
		goto out;
	if(!bus_netd_connection_state(n->connection,state,sizeof(state)))
		n->waiting=n->dhcp_wait&&strcmp(state,"connected");
	else n->waiting=n->dhcp_wait;
out:
	n->registering=false;
	return r;
}

static void netd_release(unit*u){
	net*n=NET(u);
	n->registering=false;
	if(n->connection[0])(void)bus_netd_disconnect(n->connection,true);
	n->connection[0]=0;
	if(n->profile_set)(void)bus_netd_profile_delete(u->name);
	n->profile_set=false;
	n->waiting=false;
}

static void netd_changed(void){
	bool again=true;
	while(again){
		again=false;
		for(list*l=units.head;l;l=list_next(l)){
			unit*u=container_of(l,unit,node);
			net*n;
			char state[24];
			int r;
			if(u->type!=UNIT_NETWORK||!(n=NET(u))||
			   (u->status!=STAT_STARTING&&u->status!=STAT_RUNNING))continue;
			if(n->registering)continue;
			if(n->connection[0]){
				if((r=bus_netd_connection_state(n->connection,state,
					sizeof(state)))){
					if(r!=ENOENT)n->waiting=n->dhcp_wait;
					else{
						n->connection[0]=0;
						n->profile_set=false;
					}
				}else n->waiting=n->dhcp_wait&&strcmp(state,"connected");
			}
			if(!n->connection[0]&&(r=netd_register(u))){
				mgr_log(LOG_WARN,"%s: cannot apply its network: %s",
					u->name,strerror(r));
				continue;
			}
			if(!n->waiting&&u->status==STAT_STARTING){
				unit_set_active(u,STAT_RUNNING);
				again=true;
				break;
			}
		}
	}
}

static int net_start(unit*u){
	int r;
	bus_on_netd_events(netd_changed);
	if((r=netd_register(u))){
		unit_set_reason(u,"cannot apply its network: %s",strerror(r));
		return r;
	}
	if(!NET(u)->waiting)unit_set_active(u,STAT_RUNNING);
	return 0;
}

static void net_stop(unit*u){
	netd_release(u);
	unit_set_stopped(u,RES_SUCCESS,NULL);
}

static void net_describe(unit*u,void*writer){
	ipcbus_writer*w=writer;
	net*n=NET(u);
	ipcbus_write_key(w,"interface");
	ipcbus_write_string(w,n->interface);
	ipcbus_write_key(w,"interfaces");
	ipcbus_write_array_begin(w);
	if(!strchr(n->interface,'*'))ipcbus_write_string(w,n->interface);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"addresses");
	ipcbus_write_array_begin(w);
	for(size_t i=0;n->addresses&&n->addresses[i];i++)ipcbus_write_string(w,n->addresses[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"dhcp");
	ipcbus_write_bool(w,n->dhcp);
	if(n->waiting){
		ipcbus_write_key(w,"waiting-for");
		ipcbus_write_string(w,"a DHCP lease");
	}
}

int net_uses(unit*u,const char*link){
	net*n=u->type==UNIT_NETWORK?NET(u):NULL;
	if(!n||!n->interface)return 0;
	if(!strchr(n->interface,'*'))return strcmp(n->interface,link)?0:2;
	return net_matches(n->interface,link)?1:0;
}

const unit_ops network_ops={
	.parse=net_parse,
	.start=net_start,
	.stop=net_stop,
	.describe=net_describe,
	.free=net_free,
};
