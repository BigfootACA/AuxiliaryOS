/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Networks
 *
 *   network:
 *     interface: eth0 | "eth*"              which, * for any characters; a
 *                                           pattern is each that matches when
 *                                           it starts (required)
 *     up: bool                              the link up, true unless said
 *     mtu: bytes
 *     mac: "aa:bb:cc:dd:ee:ff"
 *     addresses: ["192.0.2.2/24", "2001:db8::2/64"]
 *     routes:
 *       - destination: default | 198.51.100.0/24 | 2001:db8:1::/48
 *         gateway: 192.0.2.1
 *         metric: 100
 *     dhcp: bool                            the kernel's DHCPv4 client on it
 *     dhcp-wait: bool                       starting until a lease comes,
 *                                           within the unit's start timeout
 *     dns:
 *       servers: [192.0.2.53]
 *       search: [example.org]
 *
 * Started, it sets up what it says on each interface, and is running; one
 * waiting for DHCP is running once a lease comes. Stopped, it takes away
 * the addresses and routes it added and stops DHCP, and leaves the link as
 * it is. What every running network says of DNS is written together to
 * /etc/resolv.conf, which is left alone while none says anything of it.
 */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<arpa/inet.h>
#include<net/if.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<netinet/in.h>
#include<sys/ioctl.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<linux/ipv6.h>
#include<linux/ipv6_route.h>
#include<ipcbus-value.h>
#include"esysmgr.h"

#define RESOLV_CONF "/etc/resolv.conf"
#define RESOLV_MARK "# written by esysmgr from its network units\n"
// what was there before it was first written over, put back once none says any
#define RESOLV_SAVED RESOLV_CONF ".esysmgr-saved"
#define KERNEL_NETWORK "/kernel/network"

// an address with its prefix length, or a route's destination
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
	bool up;
	uint32_t mtu;
	bool has_mac;
	uint8_t mac[6];
	prefix*addresses;
	size_t naddresses;
	route*routes;
	size_t nroutes;
	bool dhcp;
	bool dhcp_wait;
	char**dns;
	char**search;

	// the interfaces it set up when it started, what it undoes on each
	char**applied;
	// of those, the addresses and routes it added itself: one there already is another's, left alone
	struct added*added;
	size_t nadded,added_cap;
	// of those, the ones it started DHCP on, which was not on there before: another's it does not stop
	char**dhcp_started;
	bool waiting;
}net;

typedef struct added{
	char interface[IFNAMSIZ];
	bool route;
	size_t index;
}added;

#define NET(u) ((net*)(u)->data)

static void net_free(unit*u){
	net*n=NET(u);
	if(!n)return;
	free(n->interface);
	free(n->addresses);
	free(n->routes);
	strv_free(n->dns);
	strv_free(n->search);
	strv_free(n->applied);
	strv_free(n->dhcp_started);
	free(n->added);
	free(n);
	u->data=NULL;
}

/* ---------------------------------------------------------------- parsing */

#define FAIL(...) do{snprintf(error,len,__VA_ARGS__);return EINVAL;}while(0)

// "address/len", or with no length a host's; false when it is no address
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
		// the default of the gateway's family
		if(!gw||!parse_prefix(gw,&g,false))FAIL("%s: a default route needs a gateway",u->name);
		r->dest.family=g.family;
	}else if(!parse_prefix(dest,&r->dest,true))FAIL("%s: route destination %s is not address/length",u->name,dest);
	if(gw){
		prefix g;
		if(!parse_prefix(gw,&g,false)||g.family!=r->dest.family)FAIL("%s: route gateway %s is not an address of its destination's family",u->name,gw);
		memcpy(r->gateway,g.addr,sizeof(r->gateway));
		r->has_gateway=true;
	}
	if(cfg_get(c,"metric")){
		if(!cfg_long(cfg_get(c,"metric"),&metric)||metric<0||metric>32766)FAIL("%s: route metric is 0 to 32766",u->name);
		r->metric=(uint32_t)metric;
	}
	return 0;
}

static int net_parse(unit*u,const cfg*c,char*error,size_t len){
	net*n;
	long v;
	int r;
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
			n->mtu=(uint32_t)v;
		}else if(!strcmp(key,"mac")){
			if(!cfg_str(val)||!net_parse_mac(cfg_str(val),n->mac))FAIL("%s: mac is six bytes as aa:bb:cc:dd:ee:ff",u->name);
			n->has_mac=true;
		}else if(!strcmp(key,"addresses")){
			char**list=cfg_strings(val);
			size_t count=strv_len(list);
			if(!list)FAIL("%s: addresses is a list of address/length",u->name);
			if(!(n->addresses=calloc(count?count:1,sizeof(*n->addresses)))){
				strv_free(list);
				return ENOMEM;
			}
			for(size_t k=0;k<count;k++)if(!parse_prefix(list[k],&n->addresses[k],true)){
				snprintf(error,len,"%s: %s is not address/length",u->name,list[k]);
				strv_free(list);
				return EINVAL;
			}
			n->naddresses=count;
			strv_free(list);
		}else if(!strcmp(key,"routes")){
			if(val->kind!=CFG_LIST)FAIL("%s: routes is a list",u->name);
			if(!(n->routes=calloc(val->count?val->count:1,sizeof(*n->routes))))return ENOMEM;
			for(size_t k=0;k<val->count;k++)if((r=parse_route(u,val->items[k],&n->routes[k],error,len)))return r;
			n->nroutes=val->count;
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
	// the kernel's client leaves an interface with an IPv4 address alone, as having one already
	if(n->dhcp)for(size_t i=0;i<n->naddresses;i++)if(n->addresses[i].family==AF_INET)
		FAIL("%s: an IPv4 address of its own does not go with dhcp, which would then never start",u->name);
	return 0;
}

/* ------------------------------------------------------------------- ioctl */

static int inet_fd(int family){
	// IPv6's addresses and routes are set through a socket of that family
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

static int link_set(const char*name,const net*n){
	int r=net_link_set(name,n->mtu,n->has_mac?n->mac:NULL);
	return r||!n->up?r:net_link_up(name);
}

static uint32_t mask_of(uint8_t len){
	return htonl(len?0xffffffffu<<(32-len):0);
}

static int address_set(const char*name,const prefix*p,bool add){
	int fd=inet_fd(p->family),r=0;
	if(fd<0)return errno;
	if(p->family==AF_INET){
		struct aux_ifaddrreq req;
		struct sockaddr_in in={.sin_family=AF_INET};
		uint32_t a;
		memset(&req,0,sizeof(req));
		memcpy(&a,p->addr,4);
		snprintf(req.ifar_name,sizeof(req.ifar_name),"%s",name);
		in.sin_addr.s_addr=a;
		memcpy(&req.ifar_addr,&in,sizeof(in));
		in.sin_addr.s_addr=mask_of(p->len);
		memcpy(&req.ifar_netmask,&in,sizeof(in));
		in.sin_addr.s_addr=a|~mask_of(p->len);
		memcpy(&req.ifar_broadaddr,&in,sizeof(in));
		if(ioctl(fd,add?AUX_SIOCAIFADDR:AUX_SIOCDIFADDR,&req)<0)r=errno;
	}else{
		struct in6_ifreq req;
		memset(&req,0,sizeof(req));
		memcpy(&req.ifr6_addr,p->addr,16);
		req.ifr6_prefixlen=p->len;
		if((req.ifr6_ifindex=(int)if_nametoindex(name))<=0)r=ENODEV;
		else if(ioctl(fd,add?SIOCSIFADDR:SIOCDIFADDR,&req)<0)r=errno;
	}
	close(fd);
	// EEXIST: one there already, as good as one added, but not this one's to take away
	return r;
}

static void route_addr(struct sockaddr*sa,const uint8_t*addr){
	struct sockaddr_in in={.sin_family=AF_INET};
	memcpy(&in.sin_addr.s_addr,addr,4);
	memcpy(sa,&in,sizeof(in));
}

static int route_set(const char*name,const route*rt,bool add){
	int fd=inet_fd(rt->dest.family),r=0;
	if(fd<0)return errno;
	if(rt->dest.family==AF_INET){
		struct rtentry e;
		uint8_t mask[4];
		uint32_t m=mask_of(rt->dest.len);
		memset(&e,0,sizeof(e));
		memcpy(mask,&m,4);
		route_addr(&e.rt_dst,rt->dest.addr);
		route_addr(&e.rt_genmask,mask);
		route_addr(&e.rt_gateway,rt->gateway);
		e.rt_flags=RTF_UP|(rt->has_gateway?RTF_GATEWAY:0)|(rt->dest.len==32?RTF_HOST:0);
		// the kernel takes the metric one more than it is shown
		e.rt_metric=(short)(rt->metric+1);
		e.rt_dev=(char*)name;
		if(ioctl(fd,add?SIOCADDRT:SIOCDELRT,&e)<0)r=errno;
	}else{
		struct in6_rtmsg m;
		memset(&m,0,sizeof(m));
		memcpy(&m.rtmsg_dst,rt->dest.addr,16);
		m.rtmsg_dst_len=rt->dest.len;
		if(rt->has_gateway)memcpy(&m.rtmsg_gateway,rt->gateway,16);
		m.rtmsg_metric=rt->metric?rt->metric:IP6_RT_PRIO_USER;
		m.rtmsg_flags=RTF_UP|(rt->has_gateway?RTF_GATEWAY:0)|(rt->dest.len==128?RTF_HOST:0);
		if((m.rtmsg_ifindex=(int)if_nametoindex(name))<=0)r=ENODEV;
		else if(ioctl(fd,add?SIOCADDRT:SIOCDELRT,&m)<0)r=errno;
	}
	close(fd);
	return r;
}

/* --------------------------------------------------------------------- dns */

/*
 * Every running network's servers and search domains, written together,
 * and the file it wrote taken away once none says any, the one it wrote
 * over put back; one it did not write is left alone until one does.
 */
// text appended to *text, *len long and *cap large, which grows; false when out of memory
static bool append(char**text,size_t*len,size_t*cap,const char*a,const char*b){
	size_t need=strlen(a)+strlen(b);
	if(*len+need+1>*cap){
		size_t grown=(*len+need+1)*2;
		char*more=realloc(*text,grown);
		if(!more)return false;
		*text=more;
		*cap=grown;
	}
	*len+=(size_t)snprintf(*text+*len,*cap-*len,"%s%s",a,b);
	return true;
}

// path's text replaced whole with text, never seen half written; false with errno
static bool replace_file(const char*path,const char*text,size_t len){
	char*tmp;
	int fd,e;
	if(asprintf(&tmp,"%s.esysmgr",path)<0)return false;
	if((fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0644))>=0&&
		write(fd,text,len)==(ssize_t)len&&!close(fd)&&!rename(tmp,path)){
		free(tmp);
		return true;
	}
	e=errno;
	if(fd>=0)(void)close(fd);
	(void)unlink(tmp);
	free(tmp);
	errno=e;
	return false;
}

/*
 * Someone else's resolv.conf, old, about to be written over, kept aside:
 * a link as the link it is, so where it led is where it leads again.
 */
static bool resolv_save(const char*old){
	struct stat st;
	char*target;
	ssize_t n;
	bool ok;
	(void)unlink(RESOLV_SAVED);
	if(!lstat(RESOLV_CONF,&st)&&S_ISLNK(st.st_mode)){
		if(!(target=malloc(4096)))return false;
		if((ok=(n=readlink(RESOLV_CONF,target,4095))>=0)){
			target[n]=0;
			ok=!symlink(target,RESOLV_SAVED);
		}
		free(target);
		return ok;
	}
	if(!old){
		errno=EIO;
		return false;
	}
	return replace_file(RESOLV_SAVED,old,strlen(old));
}

static void resolv_write(void){
	char**servers=calloc(1,sizeof(char*)),**search=calloc(1,sizeof(char*));
	char*text=NULL;
	size_t len=0,cap=0;
	bool any=false,ok;
	for(list*l=units.head;l&&servers&&search;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		net*n;
		if(u->type!=UNIT_NETWORK||!(n=NET(u))||(u->status!=STAT_RUNNING&&u->status!=STAT_STARTING))continue;
		for(size_t i=0;n->dns&&n->dns[i]&&servers;i++)if(!strv_has(servers,n->dns[i]))servers=strv_add(servers,n->dns[i]);
		for(size_t i=0;n->search&&n->search[i]&&search;i++)if(!strv_has(search,n->search[i]))search=strv_add(search,n->search[i]);
	}
	if(!servers||!search)goto out;
	any=servers[0]||search[0];
	{
		struct stat st;
		char*old=read_text(RESOLV_CONF,NULL);
		// a link leading nowhere yet is there too, to be kept
		bool there=!lstat(RESOLV_CONF,&st),ours=old&&!strncmp(old,RESOLV_MARK,strlen(RESOLV_MARK));
		// someone else's, and nothing to say: theirs it stays
		if(!any&&!ours){
			free(old);
			goto out;
		}
		if(!any){
			free(old);
			// what it wrote over back in its place, or nothing where there was nothing
			if(rename(RESOLV_SAVED,RESOLV_CONF)<0)(void)unlink(RESOLV_CONF);
			goto out;
		}
		if(there&&!ours){
			mgr_log(LOG_INFO,"%s is written over with what the network units say",RESOLV_CONF);
			if(!resolv_save(old))mgr_log(LOG_WARN,"cannot keep %s aside as %s: %s",RESOLV_CONF,RESOLV_SAVED,strerror(errno));
		}else if(!there)(void)unlink(RESOLV_SAVED);
		free(old);
	}
	ok=append(&text,&len,&cap,RESOLV_MARK,"");
	for(size_t i=0;ok&&servers[i];i++)ok=append(&text,&len,&cap,"nameserver ",servers[i])&&append(&text,&len,&cap,"\n","");
	if(ok&&search[0]){
		ok=append(&text,&len,&cap,"search","");
		for(size_t i=0;ok&&search[i];i++)ok=append(&text,&len,&cap," ",search[i]);
		ok=ok&&append(&text,&len,&cap,"\n","");
	}
	if(ok&&!replace_file(RESOLV_CONF,text,len))mgr_log(LOG_WARN,"cannot write %s: %s",RESOLV_CONF,strerror(errno));
	out:
	free(text);
	strv_free(servers);
	strv_free(search);
}

/* ---------------------------------------------------------------- the ops */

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

// another network than u has DHCP on name: the lease is that one's too
static bool dhcp_shared(unit*u,const char*name){
	for(list*l=units.head;l;l=list_next(l)){
		unit*o=container_of(l,unit,node);
		net*n;
		if(o!=u&&o->type==UNIT_NETWORK&&(n=NET(o))&&n->dhcp&&strv_has(n->applied,name))return true;
	}
	return false;
}

// whether DHCP on name was started by a network unit, not by someone else
static bool dhcp_ours(const char*name){
	for(list*l=units.head;l;l=list_next(l)){
		unit*o=container_of(l,unit,node);
		net*n;
		if(o->type==UNIT_NETWORK&&(n=NET(o))&&strv_has(n->dhcp_started,name))return true;
	}
	return false;
}

// one it added on name, kept to take away again; false when out of memory
static bool note_added(net*n,const char*name,bool route,size_t index){
	if(n->nadded==n->added_cap){
		size_t cap=n->added_cap?n->added_cap*2:8;
		added*more=realloc(n->added,cap*sizeof(*more));
		if(!more)return false;
		n->added=more;
		n->added_cap=cap;
	}
	n->added[n->nadded]=(added){.route=route,.index=index};
	snprintf(n->added[n->nadded].interface,IFNAMSIZ,"%s",name);
	n->nadded++;
	return true;
}

/*
 * name noted among those it started DHCP on; false when out of memory.
 * Grown in place, not by strv_add, which frees what it was given when it
 * fails: those noted before stay known, to be stopped.
 */
static bool note_started(net*n,const char*name){
	size_t k=strv_len(n->dhcp_started);
	char**more=realloc(n->dhcp_started,(k+2)*sizeof(*more)),*copy=more?strdup(name):NULL;
	if(more){
		// still ended where it was until the new one is there
		if(!n->dhcp_started)more[0]=NULL;
		n->dhcp_started=more;
	}
	if(!copy)return false;
	more[k]=copy;
	more[k+1]=NULL;
	return true;
}

// what it set up on name taken away, as far as it can be: what it added itself, last first
static void undo(unit*u,const char*name){
	net*n=NET(u);
	int r;
	for(size_t i=n->nadded;i--;){
		added*a=&n->added[i];
		if(strcmp(a->interface,name))continue;
		if(a->route)(void)route_set(name,&n->routes[a->index],false);
		else (void)address_set(name,&n->addresses[a->index],false);
	}
	if(!strv_has(n->dhcp_started,name))return;
	/*
	 * Another uses it still: it is theirs now, so the last of them to stop
	 * stops it, though they found it on, started by this one.
	 */
	if(dhcp_shared(u,name)){
		for(list*l=units.head;l;l=list_next(l)){
			unit*o=container_of(l,unit,node);
			net*on;
			if(o!=u&&o->type==UNIT_NETWORK&&(on=NET(o))&&on->dhcp&&strv_has(on->applied,name)&&!strv_has(on->dhcp_started,name))
				(void)note_started(on,name);
		}
		return;
	}
	if((r=bus_kernel_call(KERNEL_NETWORK,"DhcpStop","interface",name)))
		mgr_log(LOG_WARN,"%s: %s: cannot stop DHCP: %s",u->name,name,strerror(r));
}

static int apply(unit*u,const char*name){
	net*n=NET(u);
	int r;
	if((r=link_set(name,n))){
		unit_set_reason(u,"%s: cannot set up the link: %s",name,strerror(r));
		return r;
	}
	for(size_t i=0;i<n->naddresses;i++){
		// one there already is as good as one added, but stays its owner's
		if((r=address_set(name,&n->addresses[i],true))==EEXIST)continue;
		if(r||!note_added(n,name,false,i)){
			char text[INET6_ADDRSTRLEN];
			if(!r){
				(void)address_set(name,&n->addresses[i],false);
				r=ENOMEM;
			}
			inet_ntop(n->addresses[i].family,n->addresses[i].addr,text,sizeof(text));
			unit_set_reason(u,"%s: cannot add %s/%u: %s",name,text,n->addresses[i].len,strerror(r));
			return r;
		}
	}
	for(size_t i=0;i<n->nroutes;i++){
		if((r=route_set(name,&n->routes[i],true))==EEXIST)continue;
		if(r||!note_added(n,name,true,i)){
			if(!r){
				(void)route_set(name,&n->routes[i],false);
				r=ENOMEM;
			}
			unit_set_reason(u,"%s: cannot add route %zu: %s",name,i+1,strerror(r));
			return r;
		}
	}
	if(n->dhcp){
		/*
		 * On there already, as one started by hand: another's, left on when
		 * this stops. One another network unit started is theirs together,
		 * stopped by whichever of them stops last.
		 */
		bool on=bus_dhcp_on(name)&&!dhcp_ours(name);
		if((r=bus_kernel_call(KERNEL_NETWORK,"DhcpStart","interface",name))){
			unit_set_reason(u,"%s: cannot start DHCP: %s",name,strerror(r));
			return r;
		}
		if(!on&&!note_started(n,name)){
			(void)bus_kernel_call(KERNEL_NETWORK,"DhcpStop","interface",name);
			unit_set_reason(u,"%s: out of memory",name);
			return ENOMEM;
		}
	}
	return 0;
}

static void undo_all(unit*u){
	net*n=NET(u);
	for(size_t i=0;n->applied&&n->applied[i];i++)undo(u,n->applied[i]);
	strv_free(n->applied);
	n->applied=NULL;
	strv_free(n->dhcp_started);
	n->dhcp_started=NULL;
	n->nadded=0;
}

// a lease came for a network that waits for one
static void on_dhcp(const char*interface,const char*state){
	bool again=true;
	// a lease renewed is one held, as one that was reconfiguring when it started hears of it last
	if(strcmp(state,"bound")&&strcmp(state,"renewed"))return;
	// each that waits on it; the list may change with the dispatch that follows each, so looked at again
	while(again){
		again=false;
		for(list*l=units.head;l;l=list_next(l)){
			unit*u=container_of(l,unit,node);
			net*n;
			if(u->type!=UNIT_NETWORK||!(n=NET(u))||!n->waiting||u->status!=STAT_STARTING||!strv_has(n->applied,interface))continue;
			n->waiting=false;
			unit_set_active(u,STAT_RUNNING);
			again=true;
			break;
		}
	}
}

static int net_start(unit*u){
	net*n=NET(u);
	struct if_nameindex*names=if_nameindex();
	int r=0;
	bool pattern=strchr(n->interface,'*')!=NULL;
	if(!names){
		unit_set_reason(u,"cannot list interfaces: %s",strerror(errno));
		return errno;
	}
	if(!(n->applied=calloc(1,sizeof(char*)))){
		if_freenameindex(names);
		return ENOMEM;
	}
	// heard before DHCP is asked for, so a lease that comes at once is not missed
	if(n->dhcp_wait)bus_on_dhcp(on_dhcp);
	for(struct if_nameindex*i=names;i->if_index&&!r;i++){
		if(pattern?!net_matches(n->interface,i->if_name):strcmp(n->interface,i->if_name))continue;
		// noted first, so a half set up interface is undone too
		if(!(n->applied=strv_add(n->applied,i->if_name)))r=ENOMEM;
		else r=apply(u,i->if_name);
	}
	if_freenameindex(names);
	if(!r&&!n->applied[0]&&!pattern){
		unit_set_reason(u,"there is no interface %s",n->interface);
		r=ENODEV;
	}
	if(r){
		undo_all(u);
		return r;
	}
	if(n->dhcp_wait&&n->applied[0]){
		// one that holds a lease already is not told of it again
		bool bound=false;
		for(size_t i=0;n->applied[i]&&!bound;i++)bound=bus_dhcp_bound(n->applied[i]);
		if(!bound){
			n->waiting=true;
			resolv_write();
			return 0;
		}
	}
	unit_set_active(u,STAT_RUNNING);
	resolv_write();
	return 0;
}

static void net_stop(unit*u){
	net*n=NET(u);
	n->waiting=false;
	undo_all(u);
	unit_set_stopped(u,RES_SUCCESS,NULL);
	resolv_write();
}

static void net_describe(unit*u,void*writer){
	ipcbus_writer*w=writer;
	net*n=NET(u);
	ipcbus_write_key(w,"interface");
	ipcbus_write_string(w,n->interface);
	ipcbus_write_key(w,"interfaces");
	ipcbus_write_array_begin(w);
	for(size_t i=0;n->applied&&n->applied[i];i++)ipcbus_write_string(w,n->applied[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"addresses");
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<n->naddresses;i++){
		char text[INET6_ADDRSTRLEN+8];
		inet_ntop(n->addresses[i].family,n->addresses[i].addr,text,sizeof(text));
		snprintf(text+strlen(text),sizeof(text)-strlen(text),"/%u",n->addresses[i].len);
		ipcbus_write_string(w,text);
	}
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
