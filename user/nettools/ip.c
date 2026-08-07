/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"

static void ip_help(void){
	puts("Usage: ip [OPTIONS] OBJECT COMMAND\n\n"
	     "Objects: link (l), address (a), route (r), neigh (n)\n"
	     "  -4, --family inet  use IPv4\n"
	     "  -h, --help         display this help and exit\n\n"
	     "Use 'ip OBJECT help' for object-specific help.");
}

static void ip_link_help(void){
	puts("Usage: ip link show [IFACE]\n       ip link set DEV [up|down] [mtu N] [address MAC] [arp on|off] [promisc on|off]\n\n"
	     "  -h, --help  display this help and exit");
}
static void ip_addr_help(void){
	puts("Usage: ip address show [IFACE]\n       ip address add ADDRESS/PREFIX dev IFACE\n       ip address del ADDRESS/PREFIX dev IFACE\n\n"
	     "  -h, --help  display this help and exit");
}
static void ip_route_help(void){
	puts("Usage: ip route { show | list } [PREFIX|default] [dev IFACE]\n"
	     "       ip route get [to] ADDRESS [oif IFACE]\n"
	     "       ip route { add | del } PREFIX [via GATEWAY] [dev IFACE] [metric N] [src ADDRESS]\n\n"
	     "Show, resolve, add, or delete IPv4 routes.\n\n"
	     "  -h, --help  display this help and exit");
}
static void ip_neigh_help(void){
	puts("Usage: ip neigh show [dev IFACE]\n       ip neigh add|replace ADDRESS lladdr MAC dev IFACE\n       ip neigh del ADDRESS dev IFACE\n\n  -h, --help  display this help and exit");
}

static bool ip_help_requested(int argc,char **argv){
	for(int i=0;i<argc;i++)
		if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")||!strcmp(argv[i],"help"))return true;
	return false;
}

static bool ip_word(const char*text,const char*word){
	size_t length;
	if(!text||!text[0]||!word)return false;
	length=strlen(text);
	return !strncmp(text,word,length);
}

enum ip_object_kind{IP_OBJECT_LINK,IP_OBJECT_ADDRESS,IP_OBJECT_ROUTE,IP_OBJECT_NEIGH};

static int ip_object_parse(const char*text){
	unsigned matches=0;
	int result=-1;
	if(!text||!text[0])return -1;
	if(ip_word(text,"link")||ip_word(text,"l"))
		matches++,result=IP_OBJECT_LINK;
	if(ip_word(text,"address")||ip_word(text,"addr")||ip_word(text,"a"))
		matches++,result=IP_OBJECT_ADDRESS;
	if(ip_word(text,"route")||ip_word(text,"r"))
		matches++,result=IP_OBJECT_ROUTE;
	if(ip_word(text,"neigh")||ip_word(text,"neighbor")||ip_word(text,"n"))
		matches++,result=IP_OBJECT_NEIGH;
	return matches==1?result:-1;
}

static char *ip_next(char **at){
	char *value;
	while(*at&&**at&&isspace((unsigned char)**at))(*at)++;
	if(!*at||!**at)return NULL;
	value=*at;while(**at&&!isspace((unsigned char)**at))(*at)++;
	if(**at)*(*at)++=0;
	return value;
}

static int ip_parse_cidr(const char *text,uint32_t *address,uint32_t *mask){
	char copy[40],*slash;unsigned prefix;
	if(!text||strlen(text)>=sizeof(copy)){errno=EINVAL;return -1;}
	strlcpy(copy,text,sizeof(copy));slash=strchr(copy,'/');
	if(slash){*slash++=0;if(!*slash||!net_parse_u32(slash,&prefix,10)||prefix>32){errno=EINVAL;return -1;}}
	else prefix=32;
	if(net_parse_ipv4(copy,address)<0)return -1;
	*mask=prefix?htonl(0xffffffffU<<(32-prefix)):0;
	return 0;
}

static void ip_route_addr(struct sockaddr *address,uint32_t value){
	struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=value}};
	memcpy(address,&in,sizeof(in));
}

static void ip_link_flag(short flags,short bit,const char*name,bool*first){
	if(!(flags&bit))return;
	printf("%s%s",*first?"":",",name);
	*first=false;
}

static void ip_print_link(int fd,const char *name){
	struct ifreq request;short flags;char mac[32];
	int mtu=0,qlen=1000;
	bool first=true;
	if(net_get_flags(fd,name,&flags)<0)return;
	if(net_get_ifreq(fd,SIOCGIFMTU,name,&request)==0)mtu=request.ifr_mtu;
	if(net_get_ifreq(fd,SIOCGIFTXQLEN,name,&request)==0)qlen=request.ifr_qlen;
	printf("%u: %s: <",if_nametoindex(name),name);
	if(!(flags&IFF_LOOPBACK)&&(flags&IFF_UP)&&!(flags&IFF_RUNNING))
		ip_link_flag(flags,IFF_UP,"NO-CARRIER",&first);
	ip_link_flag(flags,IFF_LOOPBACK,"LOOPBACK",&first);
	ip_link_flag(flags,IFF_BROADCAST,"BROADCAST",&first);
	ip_link_flag(flags,IFF_POINTOPOINT,"POINTOPOINT",&first);
	ip_link_flag(flags,IFF_MULTICAST,"MULTICAST",&first);
	ip_link_flag(flags,IFF_NOARP,"NOARP",&first);
	ip_link_flag(flags,IFF_PROMISC,"PROMISC",&first);
	ip_link_flag(flags,IFF_ALLMULTI,"ALLMULTI",&first);
	ip_link_flag(flags,IFF_UP,"UP",&first);
	ip_link_flag(flags,IFF_RUNNING,"LOWER_UP",&first);
	printf("> mtu %d qdisc %s state %s mode DEFAULT group default qlen %d\n",
		mtu,"noqueue",
		flags&IFF_LOOPBACK?"UNKNOWN":(flags&IFF_RUNNING?"UP":"DOWN"),qlen);
	if(net_get_ifreq(fd,SIOCGIFHWADDR,name,&request)!=0)return;
	if(request.ifr_hwaddr.sa_family==ARPHRD_LOOPBACK){
		strlcpy(mac,"00:00:00:00:00:00",sizeof(mac));
		printf("    link/loopback %s brd %s\n",mac,mac);
	}else{
		net_mac((const uint8_t*)request.ifr_hwaddr.sa_data,6,mac,sizeof(mac));
		printf("    link/ether %s brd ff:ff:ff:ff:ff:ff\n",mac);
	}
}

static int ip_link_show(int fd,int argc,char **argv){
	struct if_nameindex *names;
	if(ip_help_requested(argc,argv)){ip_link_help();return 0;}
	if(net_get_names(&names)<0){net_perror("interfaces");return 1;}
	if(argc){bool found=false;for(size_t i=0;names[i].if_name;i++)if(!strcmp(names[i].if_name,argv[0])){ip_print_link(fd,argv[0]);found=true;break;}if(!found){net_error("%s: no such device",argv[0]);net_free_names(names);return 1;}}
	else for(size_t i=0;names[i].if_name;i++)ip_print_link(fd,names[i].if_name);
	net_free_names(names);return 0;
}

static int ip_link_set(int fd,int argc,char **argv){
	const char *name=NULL;short flags;bool have_flags=false;uint32_t mtu;bool set_mtu=false;uint8_t mac[6];bool set_mac=false;
	if(ip_help_requested(argc,argv)){ip_link_help();return 0;}
	if(argc<2||strcmp(argv[0],"dev")){name=argv[0];argv++;argc--;}
	else name=argv[1],argv+=2,argc-=2;
	if(!name){net_error("missing device");return 2;}
	if(net_get_flags(fd,name,&flags)<0){net_perror(name);return 1;}
	while(argc){
		const char *key=*argv++;
		if(!strcmp(key,"up")||!strcmp(key,"down")){have_flags=true;if(!strcmp(key,"up"))flags|=IFF_UP;else flags&=~IFF_UP;}
		else if(!strcmp(key,"mtu")){if(!argc||!net_parse_u32(*argv++,&mtu,10)){net_error("invalid mtu");return 2;}argc--;set_mtu=true;}
		else if(!strcmp(key,"address")){if(!argc||net_parse_mac(*argv++,mac)<0){net_error("invalid address");return 2;}argc--;set_mac=true;}
		else if(!strcmp(key,"arp")||!strcmp(key,"promisc")){bool on;if(!argc){net_error("%s: missing state",key);return 2;}on=!strcmp(*argv,"on");if(!on&&strcmp(*argv,"off")){net_error("invalid state");return 2;}if(!strcmp(key,"arp")){if(on)flags&=~IFF_NOARP;else flags|=IFF_NOARP;}else{if(on)flags|=IFF_PROMISC;else flags&=~IFF_PROMISC;}have_flags=true;argv++;argc--;}
		else {net_error("unknown link option '%s'",key);return 2;}
		argc--;
	}
	if(set_mtu){struct ifreq request={0};strlcpy(request.ifr_name,name,sizeof(request.ifr_name));request.ifr_mtu=(int)mtu;if(ioctl(fd,SIOCSIFMTU,&request)<0){net_perror(name);return 1;}}
	if(set_mac){struct ifreq request={0};strlcpy(request.ifr_name,name,sizeof(request.ifr_name));request.ifr_hwaddr.sa_family=ARPHRD_ETHER;memcpy(request.ifr_hwaddr.sa_data,mac,6);if(ioctl(fd,SIOCSIFHWADDR,&request)<0){net_perror(name);return 1;}}
	if(have_flags&&net_set_flags(fd,name,flags)<0){net_perror(name);return 1;}
	return 0;
}

static int ip_addr_show(int fd,int argc,char **argv){
	if(ip_help_requested(argc,argv)){ip_addr_help();return 0;}
	{
		struct if_nameindex *names;
		if(net_get_names(&names)<0){net_perror("interfaces");return 1;}
		for(size_t i=0;names[i].if_name;i++){
			uint32_t address,mask=0,bcast=0;char text[INET_ADDRSTRLEN];short flags;
			bool have_broadcast;
			if(argc&&strcmp(argc?argv[0]:"",names[i].if_name))continue;
			if(net_get_flags(fd,names[i].if_name,&flags)<0)continue;
			ip_print_link(fd,names[i].if_name);
			if(net_get_addr(fd,SIOCGIFADDR,names[i].if_name,&address)==0){
				net_get_addr(fd,SIOCGIFNETMASK,names[i].if_name,&mask);
				have_broadcast=net_get_addr(
					fd,SIOCGIFBRDADDR,names[i].if_name,&bcast
				)==0;
				unsigned prefix=0;uint32_t host=ntohl(mask);while(prefix<32&&(host&(0x80000000U>>prefix)))prefix++;
				printf("    inet %s/%u",net_ipv4(address,text,sizeof(text))?:"?",prefix);
				if(!(flags&IFF_LOOPBACK)&&have_broadcast&&
				   net_ipv4(bcast,text,sizeof(text)))printf(" brd %s",text);
				printf(" scope %s %s\n",
					(flags&IFF_LOOPBACK)?"host":"global",names[i].if_name);
				puts("       valid_lft forever preferred_lft forever");
			}
		}
		net_free_names(names);
	}
	return 0;
}

static int ip_addr_modify(int fd,int argc,char **argv,bool deleting){
	uint32_t address,mask,bcast;const char *name=NULL;struct if_nameindex *unused;
	if(ip_help_requested(argc,argv)){ip_addr_help();return 0;}
	if(argc<1||ip_parse_cidr(argv[0],&address,&mask)<0){net_error("invalid address");return 2;}
	argc--;argv++;
	if(argc<2||strcmp(argv[0],"dev")){net_error("expected dev IFACE");return 2;}
	name=argv[1];
	if(net_get_names(&unused)<0){net_perror(name);return 1;}net_free_names(unused);
	if(deleting)return net_set_addr(fd,SIOCDIFADDR,name,address)<0?(net_perror(name),1):0;
	bcast=htonl(ntohl(address)|~ntohl(mask));
	if(net_set_addr(fd,SIOCSIFADDR,name,address)<0||net_set_addr(fd,SIOCSIFNETMASK,name,mask)<0||net_set_addr(fd,SIOCSIFBRDADDR,name,bcast)<0){net_perror(name);return 1;}
	return 0;
}

typedef struct ip_route_record{
	char iface[IFNAMSIZ];
	uint32_t destination,gateway,netmask,flags,metric;
}ip_route_record;

static unsigned ip_route_prefix(uint32_t mask){
	unsigned prefix=0;
	uint32_t value=ntohl(mask);
	while(prefix<32&&(value&(0x80000000U>>prefix)))prefix++;
	return prefix;
}

static int ip_route_load(ip_route_record **out,size_t *count){
	char *buffer,*line,*next;
	const size_t capacity=256;
	size_t length,used=0;
	ip_route_record *records;
	if(!out||!count){errno=EINVAL;return -1;}
	*out=NULL,*count=0;
	buffer=malloc(16384);
	if(!buffer){net_perror("malloc");return -1;}
	if(net_read_file("/proc/net/route",buffer,16384,&length)<0){
		net_perror("/proc/net/route");free(buffer);return -1;
	}
	records=calloc(capacity,sizeof(*records));
	if(!records){net_perror("calloc");free(buffer);return -1;}
	line=buffer;
	while(line&&*line&&used<capacity){
		char *at=line,*iface,*destination,*gateway,*flags,*metric,*mask;
		next=strchr(line,'\n');if(next)*next++=0;
		iface=ip_next(&at);
		if(!iface||!strcmp(iface,"Iface")){line=next;continue;}
		destination=ip_next(&at);gateway=ip_next(&at);flags=ip_next(&at);
		(void)ip_next(&at);(void)ip_next(&at);metric=ip_next(&at);mask=ip_next(&at);
		if(!destination||!gateway||!flags||!metric||!mask){line=next;continue;}
		strlcpy(records[used].iface,iface,sizeof(records[used].iface));
		records[used].destination=(uint32_t)strtoul(destination,NULL,16);
		records[used].gateway=(uint32_t)strtoul(gateway,NULL,16);
		records[used].flags=(uint32_t)strtoul(flags,NULL,16);
		records[used].metric=(uint32_t)strtoul(metric,NULL,10);
		records[used].netmask=(uint32_t)strtoul(mask,NULL,16);
		used++;
		line=next;
	}
	free(buffer);*out=records;*count=used;return 0;
}

static void ip_route_print(int fd,const ip_route_record *route){
	char destination[INET_ADDRSTRLEN],gateway[INET_ADDRSTRLEN],source[INET_ADDRSTRLEN];
	uint32_t address;
	unsigned prefix;
	if(!route)return;
	prefix=ip_route_prefix(route->netmask);
	if(!prefix)printf("default");
	else printf("%s/%u",net_ipv4(route->destination,destination,sizeof(destination))?:"?",prefix);
	if(route->flags&RTF_GATEWAY)
		printf(" via %s",net_ipv4(route->gateway,gateway,sizeof(gateway))?:"?");
	printf(" dev %s",route->iface);
	if(!(route->flags&RTF_GATEWAY)){
		if(net_get_addr(fd,SIOCGIFADDR,route->iface,&address)==0)
			printf(" proto kernel scope link src %s",net_ipv4(address,source,sizeof(source))?:"?");
	}
	if(route->metric)printf(" metric %u",(unsigned)route->metric);
	putchar('\n');
}

static bool ip_route_contains(const ip_route_record *route,uint32_t address){
	return route&&(ntohl(address)&ntohl(route->netmask))==ntohl(route->destination);
}

static int ip_route_select(const ip_route_record *routes,size_t count,uint32_t address,const char *device){
	int selected=-1;
	unsigned best_prefix=0;
	uint32_t best_metric=UINT32_MAX;
	for(size_t i=0;i<count;i++){
		unsigned prefix;
		if(!(routes[i].flags&RTF_UP)||!ip_route_contains(&routes[i],address))continue;
		if(device&&strcmp(device,routes[i].iface))continue;
		prefix=ip_route_prefix(routes[i].netmask);
		if(selected<0||prefix>best_prefix||
			(prefix==best_prefix&&routes[i].metric<best_metric))
			selected=(int)i,best_prefix=prefix,best_metric=routes[i].metric;
	}
	return selected;
}

static int ip_route_show(int fd,int argc,char **argv){
	ip_route_record *routes;
	size_t count;
	const char *device=NULL,*target=NULL;
	bool contains=false;
	uint32_t address=0,mask=0;
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		if(!strcmp(argv[i],"dev")||!strcmp(argv[i],"oif")){
			if(++i>=argc){net_error("%s: missing device",argv[i-1]);return 2;}
			device=argv[i];continue;
		}
		if(!strcmp(argv[i],"to")||!strcmp(argv[i],"root")||!strcmp(argv[i],"match")||!strcmp(argv[i],"exact")){
			if(++i>=argc){net_error("%s: missing prefix",argv[i-1]);return 2;}
			target=argv[i];contains=!strcmp(argv[i-1],"to")||!strchr(target,'/');
		}else if(!target)target=argv[i],contains=!strchr(target,'/');
		else {net_error("unknown route selector '%s'",argv[i]);return 2;}
	}
	if(target){
		if(!strcmp(target,"default")){address=0,mask=0;contains=false;}
		else if(ip_parse_cidr(target,&address,&mask)<0){net_error("invalid route prefix '%s'",target);return 2;}
	}
	if(ip_route_load(&routes,&count)<0)return 1;
	for(size_t i=0;i<count;i++){
		bool match=true;
		if(device&&strcmp(device,routes[i].iface))match=false;
		if(target){
			if(contains)match=ip_route_contains(&routes[i],address);
			else match=routes[i].destination==address&&routes[i].netmask==mask;
		}
		if(match)ip_route_print(fd,&routes[i]);
	}
	free(routes);return 0;
}

static int ip_route_get(int fd,int argc,char **argv){
	ip_route_record *routes;
	size_t count;
	const char *device=NULL,*target=NULL;
	uint32_t address,source;
	int selected;
	char text[INET_ADDRSTRLEN],source_text[INET_ADDRSTRLEN];
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		if(!strcmp(argv[i],"to")){if(++i>=argc){net_error("to: missing address");return 2;}target=argv[i];}
		else if(!strcmp(argv[i],"oif")||!strcmp(argv[i],"dev")){
			if(++i>=argc){net_error("%s: missing device",argv[i-1]);return 2;}
			device=argv[i];
		}else if(!strcmp(argv[i],"from")){if(++i>=argc){net_error("from: missing address");return 2;}}
		else if(!target)target=argv[i];
		else {net_error("unknown route get option '%s'",argv[i]);return 2;}
	}
	if(!target||net_parse_ipv4(target,&address)<0){net_error("invalid route address");return 2;}
	if(ip_route_load(&routes,&count)<0)return 1;
	selected=ip_route_select(routes,count,address,device);
	if(selected<0){free(routes);errno=ENETUNREACH;net_perror("route get");return 1;}
	printf("%s",net_ipv4(address,text,sizeof(text))?:"?");
	if(routes[selected].flags&RTF_GATEWAY){
		printf(" via %s",net_ipv4(routes[selected].gateway,text,sizeof(text))?:"?");
	}
	printf(" dev %s",routes[selected].iface);
	if(net_get_addr(fd,SIOCGIFADDR,routes[selected].iface,&source)==0)
		printf(" src %s",net_ipv4(source,source_text,sizeof(source_text))?:"?");
	putchar('\n');free(routes);return 0;
}

static int ip_route_modify(int fd,int argc,char **argv,bool deleting){
	struct rtentry entry={0};
	const char *device=NULL,*target=NULL;
	uint32_t dest=0,mask=0,gw=0,source=0,metric=0;
	bool have_gw=false,have_source=false;
	ip_route_record *routes=NULL;
	size_t count=0;
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		const char *key=argv[i];
		if(!target&&!strcmp(key,"default")){target=key;dest=mask=0;continue;}
		if(!target&&strcmp(key,"via")&&strcmp(key,"gw")&&strcmp(key,"dev")&&strcmp(key,"metric")&&strcmp(key,"src")){
			target=key;continue;
		}
		if(!strcmp(key,"via")||!strcmp(key,"gw")){
			if(++i>=argc||net_parse_ipv4(argv[i],&gw)<0){net_error("%s: invalid gateway",key);return 2;}
			have_gw=true;
		}else if(!strcmp(key,"dev")){
			if(++i>=argc){net_error("dev: missing device");return 2;}device=argv[i];
		}else if(!strcmp(key,"metric")){
			if(++i>=argc||!net_parse_u32(argv[i],&metric,10)){net_error("metric: invalid value");return 2;}
		}else if(!strcmp(key,"src")){
			if(++i>=argc||net_parse_ipv4(argv[i],&source)<0){net_error("src: invalid address");return 2;}
			have_source=true;
		}else {net_error("unknown route option '%s'",key);return 2;}
	}
	if(!target){net_error("missing route prefix");return 2;}
	if(strcmp(target,"default")&&ip_parse_cidr(target,&dest,&mask)<0){net_error("invalid route prefix '%s'",target);return 2;}
	if(!device){
		if(ip_route_load(&routes,&count)<0)return 1;
		int selected=ip_route_select(routes,count,have_gw?gw:dest,NULL);
		if(selected>=0)device=routes[selected].iface;
	}
	if(!device){free(routes);net_error("missing device");return 2;}
	entry.rt_flags=RTF_UP|(have_gw?RTF_GATEWAY:0);
	entry.rt_metric=(short)metric;entry.rt_dev=(char*)device;
	entry.rt_pad3=have_source?(unsigned long)source:0;
	ip_route_addr(&entry.rt_dst,dest);ip_route_addr(&entry.rt_genmask,mask);ip_route_addr(&entry.rt_gateway,gw);
	if(ioctl(fd,deleting?SIOCDELRT:SIOCADDRT,&entry)<0){net_perror("route");free(routes);return 1;}
	free(routes);return 0;
}

static int ip_neigh(int fd,int argc,char **argv){
	bool deleting=false;const char *host=NULL,*device=NULL,*hardware=NULL;uint8_t mac[6];
	if(argc<1){ip_neigh_help();return 2;}
	if(ip_help_requested(argc,argv)){ip_neigh_help();return 0;}
	if(!strcmp(argv[0],"show")){for(int i=1;i<argc;i++)if(!strcmp(argv[i],"dev")&&i+1<argc)device=argv[++i];else if(i==1)host=argv[i];if(device){char *buffer=malloc(16384),*line,*next;size_t length;if(!buffer){net_perror("malloc");return 1;}if(net_read_file("/proc/net/arp",buffer,16384,&length)<0){net_perror("/proc/net/arp");free(buffer);return 1;}line=buffer;while(line&&*line){char *at=line,*h,*hw,*dev;next=strchr(line,'\n');if(next)*next++=0;h=ip_next(&at);if(!h||!strcmp(h,"IP address")){line=next;continue;}(void)ip_next(&at);(void)ip_next(&at);hw=ip_next(&at);(void)ip_next(&at);dev=ip_next(&at);if(h&&dev&&!strcmp(dev,device)&&(!host||!strcmp(h,host)))printf("%s lladdr %s dev %s\n",h,hw?:"-",dev);line=next;}free(buffer);return 0;}if(host)return arp_main(2,(char*[]){(char*)"arp",(char*)host});return arp_main(1,(char*[]){(char*)"arp"});}
	if(!strcmp(argv[0],"del")){deleting=true;}else if(!strcmp(argv[0],"add")||!strcmp(argv[0],"replace")){}else{net_error("unknown neigh command '%s'",argv[0]);return 2;}
	for(int i=1;i<argc;i++){if(!host)host=argv[i];else if(!strcmp(argv[i],"lladdr")&&i+1<argc)hardware=argv[++i];else if(!strcmp(argv[i],"dev")&&i+1<argc)device=argv[++i];}
	if(!host||!device||(!deleting&&(!hardware||net_parse_mac(hardware,mac)<0))){net_error("neigh requires ADDRESS dev IFACE and lladdr MAC");return 2;}
	struct arpreq request={0};uint32_t address;if(net_parse_ipv4(host,&address)<0)return 2;struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=address}};memcpy(&request.arp_pa,&in,sizeof(in));strlcpy(request.arp_dev,device,sizeof(request.arp_dev));if(deleting){if(ioctl(fd,SIOCDARP,&request)<0){net_perror("neigh del");return 1;}}else{request.arp_ha.sa_family=ARPHRD_ETHER;memcpy(request.arp_ha.sa_data,mac,6);request.arp_flags=ATF_COM;if(ioctl(fd,SIOCSARP,&request)<0){net_perror("neigh add");return 1;}}return 0;
}

int ip_main(int argc,char **argv){
	enum{IP_OPT_FAMILY=256};
	static const struct option options[]={
		{"family",required_argument,NULL,IP_OPT_FAMILY},{"help",no_argument,NULL,'h'},{NULL,0,NULL,0},
	};
	int option,fd;const char *object;int object_kind;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"+4h",options,NULL))!=-1){if(option=='h'){ip_help();return 0;}if(option=='4')continue;if(option==IP_OPT_FAMILY){if(strcmp(optarg,"inet")){net_error("unsupported address family '%s'",optarg);return 2;}}else{ip_help();return 2;}}
	if(optind>=argc){ip_help();return 2;}
	object=argv[optind++];
	if((object_kind=ip_object_parse(object))<0){net_error("unknown or ambiguous object '%s'",object);return 2;}
	fd=net_open_admin();if(fd<0){net_perror("socket");return 1;}
	int result;
	if(object_kind==IP_OBJECT_LINK){
		if(optind<argc&&ip_word(argv[optind],"show")&&strlen(argv[optind])>=2)
			result=ip_link_show(fd,argc-optind-1,argv+optind+1);
		else if(optind<argc&&ip_word(argv[optind],"set")&&strlen(argv[optind])>=2)
			result=ip_link_set(fd,argc-optind-1,argv+optind+1);
		else result=ip_link_show(fd,argc-optind,argv+optind);
	}else if(object_kind==IP_OBJECT_ADDRESS){
		if(optind>=argc||(ip_word(argv[optind],"show")&&strlen(argv[optind])>=2))
			result=ip_addr_show(fd,optind<argc?argc-optind-1:0,optind<argc?argv+optind+1:NULL);
		else if(ip_word(argv[optind],"add")&&strlen(argv[optind])>=2)
			result=ip_addr_modify(fd,argc-optind-1,argv+optind+1,false);
		else if(ip_word(argv[optind],"del")&&strlen(argv[optind])>=2)
			result=ip_addr_modify(fd,argc-optind-1,argv+optind+1,true);
		else result=ip_addr_show(fd,argc-optind,argv+optind);
	}else if(object_kind==IP_OBJECT_ROUTE){
		if(optind<argc&&!strcmp(argv[optind],"--"))optind++;
		if(optind>=argc)
			result=ip_route_show(fd,0,NULL);
		else if((ip_word(argv[optind],"show")&&strlen(argv[optind])>=2)||
			(ip_word(argv[optind],"list")&&strlen(argv[optind])>=2))
			result=ip_route_show(fd,argc-optind-1,argv+optind+1);
		else if(ip_word(argv[optind],"add")&&strlen(argv[optind])>=2)
			result=ip_route_modify(fd,argc-optind-1,argv+optind+1,false);
		else if(ip_word(argv[optind],"del")&&strlen(argv[optind])>=2)
			result=ip_route_modify(fd,argc-optind-1,argv+optind+1,true);
		else if(ip_word(argv[optind],"get")&&strlen(argv[optind])>=2){
			result=ip_route_get(fd,argc-optind-1,argv+optind+1);
		}else {
			result=ip_route_show(fd,argc-optind,argv+optind);
		}
	}else result=ip_neigh(fd,argc-optind,argv+optind);
	close(fd);return result;
}
