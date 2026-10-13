/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<limits.h>
#include<linux/ipv6.h>
#include<linux/ipv6_route.h>

#define IP_PROC_BUFFER_SIZE (64U*1024U)

#define IP_IFA_F_TEMPORARY  0x01U
#define IP_IFA_F_DADFAILED  0x08U
#define IP_IFA_F_DEPRECATED 0x20U
#define IP_IFA_F_TENTATIVE  0x40U
#define IP_IFA_F_PERMANENT  0x80U

#define IP_RT_SCOPE_HOST 0x10U
#define IP_RT_SCOPE_LINK 0x20U
#define IP_RT_SCOPE_SITE 0x40U

static void ip_help(void){
	puts("Usage: ip [OPTIONS] OBJECT [COMMAND [ARGUMENTS]]\n\n"
	     "Objects: link (l), address (a), route (r), neigh (n)\n\n"
	     "  -4                   use IPv4\n"
	     "  -6                   use IPv6\n"
	     "  -f, --family FAMILY  use inet or inet6\n"
	     "  -h, --help           display this help and exit\n\n"
	     "  --                   end global option processing\n\n"
	     "Use 'ip OBJECT help' for object-specific help.");
}

static void ip_link_help(void){
	puts("Usage: ip link show [IFACE]\n       ip link set DEV [up|down] [mtu N] [address MAC] [arp on|off] [promisc on|off]\n\n"
	     "  -h, --help  display this help and exit");
}
static void ip_addr_help(void){
	puts("Usage: ip [-4|-6] address { show | list } [dev IFACE]\n"
	     "       ip [-4|-6] address add ADDRESS[/PREFIX] dev IFACE\n"
	     "       ip [-4|-6] address del ADDRESS[/PREFIX] dev IFACE\n\n"
	     "Show, add, or delete protocol addresses. Prefix defaults to 32 for\n"
	     "IPv4 and 128 for IPv6. OBJECT and COMMAND may be abbreviated.\n\n"
	     "  -h, --help  display this help and exit");
}
static void ip_route_help(void){
	puts("Usage: ip [-4|-6] route { show | list }\n"
	     "              [[to|root|match|exact] PREFIX|default]\n"
	     "              [[dev|oif] IFACE]\n"
	     "       ip -4 route get [to] ADDRESS [[dev|oif] IFACE] [from ADDRESS]\n"
	     "       ip [-4|-6] route { add | del } [to] PREFIX [via GATEWAY]\n"
	     "              [dev IFACE] [metric N]\n\n"
	     "Show, resolve, add, or delete routes. Prefix defaults to 32 for IPv4\n"
	     "and 128 for IPv6. OBJECT and COMMAND may be abbreviated.\n\n"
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

static int ip_read_proc(const char*path,char**out){
	char*buffer;
	size_t length=0;
	if(!path||!out){errno=EINVAL;return -1;}
	*out=NULL;
	if(!(buffer=malloc(IP_PROC_BUFFER_SIZE)))return -1;
	if(net_read_file(path,buffer,IP_PROC_BUFFER_SIZE,&length)<0){
		free(buffer);
		return -1;
	}
	if(length==IP_PROC_BUFFER_SIZE-1){
		free(buffer);
		errno=EOVERFLOW;
		return -1;
	}
	*out=buffer;
	return 0;
}

static int ip_hex_digit(char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static int ip_parse_ipv6_hex(const char*text,struct in6_addr*address){
	if(!text||!address||strlen(text)!=32){errno=EINVAL;return -1;}
	for(size_t i=0;i<16;i++){
		int high=ip_hex_digit(text[i*2]);
		int low=ip_hex_digit(text[i*2+1]);
		if(high<0||low<0){errno=EINVAL;return -1;}
		address->s6_addr[i]=(uint8_t)((high<<4)|low);
	}
	return 0;
}

static int ip_parse_cidr6(
	const char*text,struct in6_addr*address,uint8_t*prefix
){
	char copy[INET6_ADDRSTRLEN+5],*slash;
	uint32_t parsed=128;
	if(!text||!address||!prefix||strlen(text)>=sizeof(copy)){
		errno=EINVAL;
		return -1;
	}
	strlcpy(copy,text,sizeof(copy));
	slash=strchr(copy,'/');
	if(slash){
		*slash++=0;
		if(!*slash||!net_parse_u32(slash,&parsed,10)||parsed>128){
			errno=EINVAL;
			return -1;
		}
	}
	if(inet_pton(AF_INET6,copy,address)!=1){errno=EINVAL;return -1;}
	*prefix=(uint8_t)parsed;
	return 0;
}

static bool ip_ipv6_unspecified(const struct in6_addr*address){
	return address&&IN6_IS_ADDR_UNSPECIFIED(address);
}

static bool ip_ipv6_equal(
	const struct in6_addr*first,const struct in6_addr*second
){
	return first&&second&&!memcmp(first,second,sizeof(*first));
}

static bool ip_ipv6_prefix_match(
	const struct in6_addr*address,const struct in6_addr*prefix,uint8_t length
){
	size_t bytes=length/8;
	unsigned bits=length%8;
	if(!address||!prefix||length>128)return false;
	if(bytes&&memcmp(address->s6_addr,prefix->s6_addr,bytes))return false;
	if(bits){
		uint8_t mask=(uint8_t)(0xffU<<(8-bits));
		if((address->s6_addr[bytes]&mask)!=(prefix->s6_addr[bytes]&mask))
			return false;
	}
	return true;
}

static void ip_ipv6_prefix_apply(struct in6_addr*address,uint8_t length){
	size_t bytes=length/8;
	unsigned bits=length%8;
	if(!address||length>128)return;
	if(bits){
		address->s6_addr[bytes]&=(uint8_t)(0xffU<<(8-bits));
		bytes++;
	}
	if(bytes<sizeof(address->s6_addr))
		memset(address->s6_addr+bytes,0,sizeof(address->s6_addr)-bytes);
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
	const char*name=NULL;
	if(ip_help_requested(argc,argv)){ip_link_help();return 0;}
	if(argc){
		if(argc==1)name=argv[0];
		else if(argc==2&&!strcmp(argv[0],"dev"))name=argv[1];
		else {net_error("invalid link selector");return 2;}
	}
	if(net_get_names(&names)<0){net_perror("interfaces");return 1;}
	if(name){bool found=false;for(size_t i=0;names[i].if_name;i++)if(!strcmp(names[i].if_name,name)){ip_print_link(fd,name);found=true;break;}if(!found){net_error("%s: no such device",name);net_free_names(names);return 1;}}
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
		const char *key=*argv++;argc--;
		if(!strcmp(key,"up")||!strcmp(key,"down")){have_flags=true;if(!strcmp(key,"up"))flags|=IFF_UP;else flags&=~IFF_UP;}
		else if(!strcmp(key,"mtu")){if(!argc||!net_parse_u32(*argv,&mtu,10)){net_error("invalid mtu");return 2;}argv++;argc--;set_mtu=true;}
		else if(!strcmp(key,"address")){if(!argc||net_parse_mac(*argv,mac)<0){net_error("invalid address");return 2;}argv++;argc--;set_mac=true;}
		else if(!strcmp(key,"arp")||!strcmp(key,"promisc")){bool on;if(!argc){net_error("%s: missing state",key);return 2;}on=!strcmp(*argv,"on");if(!on&&strcmp(*argv,"off")){net_error("invalid state");return 2;}if(!strcmp(key,"arp")){if(on)flags&=~IFF_NOARP;else flags|=IFF_NOARP;}else{if(on)flags|=IFF_PROMISC;else flags&=~IFF_PROMISC;}have_flags=true;argv++;argc--;}
		else {net_error("unknown link option '%s'",key);return 2;}
	}
	if(set_mtu){struct ifreq request={0};strlcpy(request.ifr_name,name,sizeof(request.ifr_name));request.ifr_mtu=(int)mtu;if(ioctl(fd,SIOCSIFMTU,&request)<0){net_perror(name);return 1;}}
	if(set_mac){struct ifreq request={0};strlcpy(request.ifr_name,name,sizeof(request.ifr_name));request.ifr_hwaddr.sa_family=ARPHRD_ETHER;memcpy(request.ifr_hwaddr.sa_data,mac,6);if(ioctl(fd,SIOCSIFHWADDR,&request)<0){net_perror(name);return 1;}}
	if(have_flags&&net_set_flags(fd,name,flags)<0){net_perror(name);return 1;}
	return 0;
}

static int ip_addr_load(int fd,struct ifreq**out,size_t*count){
	struct ifconf config={0};
	struct ifreq*requests=NULL;
	size_t capacity;
	if(!out||!count){errno=EINVAL;return -1;}
	*out=NULL,*count=0;
	if(ioctl(fd,SIOCGIFCONF,&config)<0)return -1;
	if(config.ifc_len<0){errno=EIO;return -1;}
	capacity=(size_t)config.ifc_len/sizeof(*requests)+1;
	for(;;){
		struct ifreq*resized;
		if(capacity>(size_t)INT_MAX/sizeof(*requests)){
			free(requests);
			errno=EOVERFLOW;
			return -1;
		}
		resized=realloc(requests,capacity*sizeof(*requests));
		if(!resized){free(requests);return -1;}
		requests=resized;
		config.ifc_req=requests;
		config.ifc_len=(int)(capacity*sizeof(*requests));
		if(ioctl(fd,SIOCGIFCONF,&config)<0){free(requests);return -1;}
		if(config.ifc_len<0){free(requests);errno=EIO;return -1;}
		if((size_t)config.ifc_len<capacity*sizeof(*requests))break;
		if(capacity>(size_t)INT_MAX/sizeof(*requests)/2){
			free(requests);
			errno=EOVERFLOW;
			return -1;
		}
		capacity*=2;
	}
	*out=requests;
	*count=(size_t)config.ifc_len/sizeof(*requests);
	return 0;
}

static int ip_addr_show4(int fd,int argc,char **argv){
	const char*filter=NULL;
	struct ifreq*addresses=NULL;
	size_t address_count=0;
	bool found=false;
	if(ip_help_requested(argc,argv)){ip_addr_help();return 0;}
	if(argc){
		if(argc==1)filter=argv[0];
		else if(argc==2&&!strcmp(argv[0],"dev"))filter=argv[1];
		else {net_error("invalid address selector");return 2;}
	}
	if(ip_addr_load(fd,&addresses,&address_count)<0){
		net_perror("SIOCGIFCONF");
		return 1;
	}
	{
		struct if_nameindex *names;
		if(net_get_names(&names)<0){
			net_perror("interfaces");
			free(addresses);
			return 1;
		}
		for(size_t i=0;names[i].if_name;i++){
			short flags;
			if(filter&&strcmp(filter,names[i].if_name))continue;
			found=true;
			if(net_get_flags(fd,names[i].if_name,&flags)<0)continue;
			ip_print_link(fd,names[i].if_name);
			for(size_t n=0;n<address_count;n++){
				struct aux_ifaddrreq request={0};
				struct sockaddr_in in,mask,broadcast;
				char text[INET_ADDRSTRLEN];
				unsigned prefix=0;
				uint32_t host;
				if(strcmp(addresses[n].ifr_name,names[i].if_name))continue;
				memcpy(&in,&addresses[n].ifr_addr,sizeof(in));
				if(in.sin_family!=AF_INET)continue;
				strlcpy(request.ifar_name,names[i].if_name,sizeof(request.ifar_name));
				memcpy(&request.ifar_addr,&in,sizeof(in));
				if(ioctl(fd,AUX_SIOCGIFADDR,&request)<0)continue;
				memcpy(&mask,&request.ifar_netmask,sizeof(mask));
				memcpy(&broadcast,&request.ifar_broadaddr,sizeof(broadcast));
				host=ntohl(mask.sin_addr.s_addr);
				while(prefix<32&&(host&(0x80000000U>>prefix)))prefix++;
				printf("    inet %s/%u",net_ipv4(
					in.sin_addr.s_addr,text,sizeof(text)
				)?:"?",prefix);
				if(!(flags&IFF_LOOPBACK)&&net_ipv4(
					broadcast.sin_addr.s_addr,text,sizeof(text)
				))printf(" brd %s",text);
				printf(" scope %s %s\n",
					(flags&IFF_LOOPBACK)?"host":"global",names[i].if_name);
				puts("       valid_lft forever preferred_lft forever");
			}
		}
		net_free_names(names);
	}
	free(addresses);
	if(filter&&!found){net_error("%s: no such device",filter);return 1;}
	return 0;
}

static int ip_addr_modify4(int fd,int argc,char **argv,bool deleting){
	struct aux_ifaddrreq request={0};
	struct sockaddr_in in={.sin_family=AF_INET};
	uint32_t address,mask,bcast;
	const char *name=NULL;
	if(ip_help_requested(argc,argv)){ip_addr_help();return 0;}
	if(argc<1||ip_parse_cidr(argv[0],&address,&mask)<0){net_error("invalid address");return 2;}
	argc--;argv++;
	if(argc!=2||strcmp(argv[0],"dev")){net_error("expected dev IFACE");return 2;}
	name=argv[1];
	if(!if_nametoindex(name)){net_perror(name);return 1;}
	bcast=htonl(ntohl(address)|~ntohl(mask));
	strlcpy(request.ifar_name,name,sizeof(request.ifar_name));
	in.sin_addr.s_addr=address;
	memcpy(&request.ifar_addr,&in,sizeof(in));
	in.sin_addr.s_addr=mask;
	memcpy(&request.ifar_netmask,&in,sizeof(in));
	in.sin_addr.s_addr=bcast;
	memcpy(&request.ifar_broadaddr,&in,sizeof(in));
	if(ioctl(fd,deleting?AUX_SIOCDIFADDR:AUX_SIOCAIFADDR,&request)<0){
		net_perror(name);
		return 1;
	}
	return 0;
}

typedef struct ip6_address_record{
	struct in6_addr address;
	uint32_t ifindex;
	uint8_t prefix,scope,flags;
	char iface[IFNAMSIZ];
}ip6_address_record;

static int ip6_address_load(ip6_address_record**out,size_t*count){
	char*buffer=NULL,*line,*next;
	ip6_address_record*records=NULL;
	size_t capacity=0,used=0;
	int result=-1;
	if(!out||!count){errno=EINVAL;return -1;}
	*out=NULL,*count=0;
	if(ip_read_proc("/proc/net/if_inet6",&buffer)<0)return -1;
	for(char*at=buffer;*at;at++)if(*at=='\n')capacity++;
	if(*buffer&&buffer[strlen(buffer)-1]!='\n')capacity++;
	if(capacity&&!(records=calloc(capacity,sizeof(*records))))goto out;
	line=buffer;
	while(line&&*line){
		char*at=line,*address,*index,*prefix,*scope,*flags,*iface,*extra;
		uint32_t parsed_index,parsed_prefix,parsed_scope,parsed_flags;
		next=strchr(line,'\n');
		if(next)*next++=0;
		address=ip_next(&at);index=ip_next(&at);prefix=ip_next(&at);
		scope=ip_next(&at);flags=ip_next(&at);iface=ip_next(&at);
		extra=ip_next(&at);
		if(!address){line=next;continue;}
		if(!index||!prefix||!scope||!flags||!iface||extra||
		   ip_parse_ipv6_hex(address,&records[used].address)<0||
		   !net_parse_u32(index,&parsed_index,16)||!parsed_index||
		   !net_parse_u32(prefix,&parsed_prefix,16)||parsed_prefix>128||
		   !net_parse_u32(scope,&parsed_scope,16)||parsed_scope>UINT8_MAX||
		   !net_parse_u32(flags,&parsed_flags,16)||parsed_flags>UINT8_MAX||
		   strlen(iface)>=sizeof(records[used].iface)){
			errno=EPROTO;
			goto out;
		}
		records[used].ifindex=parsed_index;
		records[used].prefix=(uint8_t)parsed_prefix;
		records[used].scope=(uint8_t)parsed_scope;
		records[used].flags=(uint8_t)parsed_flags;
		strlcpy(records[used].iface,iface,sizeof(records[used].iface));
		used++;
		line=next;
	}
	*out=records,*count=used,records=NULL,result=0;
	out:
	free(records),free(buffer);
	return result;
}

static const char*ip6_address_scope(uint8_t scope){
	if(scope==IP_RT_SCOPE_HOST)return "host";
	if(scope==IP_RT_SCOPE_LINK)return "link";
	if(scope==IP_RT_SCOPE_SITE)return "site";
	return "global";
}

static void ip6_address_print(const ip6_address_record*record){
	char text[INET6_ADDRSTRLEN];
	if(!record||!inet_ntop(
		AF_INET6,&record->address,text,sizeof(text)
	))return;
	printf("    inet6 %s/%u scope %s",text,(unsigned)record->prefix,
		ip6_address_scope(record->scope));
	if(!(record->flags&IP_IFA_F_PERMANENT))printf(" dynamic");
	if(record->flags&IP_IFA_F_TEMPORARY)printf(" temporary");
	if(record->flags&IP_IFA_F_TENTATIVE)printf(" tentative");
	if(record->flags&IP_IFA_F_DADFAILED)printf(" dadfailed");
	if(record->flags&IP_IFA_F_DEPRECATED)printf(" deprecated");
	putchar('\n');
	if(record->flags&IP_IFA_F_PERMANENT)
		puts("       valid_lft forever preferred_lft forever");
}

static int ip_addr_show6(int fd,int argc,char**argv){
	const char*filter=NULL;
	struct if_nameindex*names;
	ip6_address_record*addresses=NULL;
	size_t address_count=0;
	bool found=false;
	if(ip_help_requested(argc,argv)){ip_addr_help();return 0;}
	if(argc){
		if(argc==1)filter=argv[0];
		else if(argc==2&&!strcmp(argv[0],"dev"))filter=argv[1];
		else {net_error("invalid address selector");return 2;}
	}
	if(ip6_address_load(&addresses,&address_count)<0){
		net_perror("/proc/net/if_inet6");
		return 1;
	}
	if(net_get_names(&names)<0){
		net_perror("interfaces");
		free(addresses);
		return 1;
	}
	for(size_t i=0;names[i].if_name;i++){
		const char*name=names[i].if_name;
		if(filter&&strcmp(filter,name))continue;
		found=true;
		ip_print_link(fd,name);
		for(size_t n=0;n<address_count;n++)
			if(!strcmp(addresses[n].iface,name))
				ip6_address_print(&addresses[n]);
	}
	net_free_names(names),free(addresses);
	if(filter&&!found){net_error("%s: no such device",filter);return 1;}
	return 0;
}

static int ip_addr_modify6(int fd,int argc,char**argv,bool deleting){
	struct in6_ifreq request={0};
	const char*address_text=NULL,*name=NULL;
	uint8_t prefix;
	if(ip_help_requested(argc,argv)){ip_addr_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		if(!strcmp(argv[i],"dev")){
			if(name||++i>=argc){net_error("dev: missing or duplicate device");return 2;}
			name=argv[i];
		}else if(!address_text)address_text=argv[i];
		else {net_error("unknown address option '%s'",argv[i]);return 2;}
	}
	if(!address_text||ip_parse_cidr6(
		address_text,&request.ifr6_addr,&prefix
	)<0){net_error("invalid IPv6 address");return 2;}
	if(!name){net_error("expected dev IFACE");return 2;}
	request.ifr6_ifindex=(int)if_nametoindex(name);
	if(request.ifr6_ifindex<=0){errno=ENODEV;net_perror(name);return 1;}
	request.ifr6_prefixlen=prefix;
	if(ioctl(fd,deleting?SIOCDIFADDR:SIOCSIFADDR,&request)<0){
		net_perror(name);
		return 1;
	}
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

static int ip_route_show4(int fd,int argc,char **argv){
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
	if(routes[selected].flags&RTF_REJECT){
		free(routes);errno=EHOSTUNREACH;net_perror("route get");return 1;
	}
	printf("%s",net_ipv4(address,text,sizeof(text))?:"?");
	if(routes[selected].flags&RTF_GATEWAY){
		printf(" via %s",net_ipv4(routes[selected].gateway,text,sizeof(text))?:"?");
	}
	printf(" dev %s",routes[selected].iface);
	if(net_get_addr(fd,SIOCGIFADDR,routes[selected].iface,&source)==0)
		printf(" src %s",net_ipv4(source,source_text,sizeof(source_text))?:"?");
	putchar('\n');free(routes);return 0;
}

static int ip_route_modify4(int fd,int argc,char **argv,bool deleting){
	struct rtentry entry={0};
	const char *device=NULL,*target=NULL;
	uint32_t dest=0,mask=0,gw=0,metric=0;
	bool have_gw=false,have_metric=false;
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		const char *key=argv[i];
		if(!target&&!strcmp(key,"default")){target=key;dest=mask=0;continue;}
		if(!target&&strcmp(key,"via")&&strcmp(key,"gw")&&strcmp(key,"dev")&&strcmp(key,"metric")){
			target=key;continue;
		}
		if(!strcmp(key,"via")||!strcmp(key,"gw")){
			if(++i>=argc||net_parse_ipv4(argv[i],&gw)<0){net_error("%s: invalid gateway",key);return 2;}
			have_gw=true;
		}else if(!strcmp(key,"dev")){
			if(++i>=argc){net_error("dev: missing device");return 2;}device=argv[i];
		}else if(!strcmp(key,"metric")){
			if(++i>=argc||!net_parse_u32(argv[i],&metric,10)||
			   metric>(uint32_t)SHORT_MAX-1U){
				net_error("metric: invalid value");return 2;
			}
			have_metric=true;
		}else {net_error("unknown route option '%s'",key);return 2;}
	}
	if(!target){net_error("missing route prefix");return 2;}
	if(strcmp(target,"default")&&ip_parse_cidr(target,&dest,&mask)<0){net_error("invalid route prefix '%s'",target);return 2;}
	entry.rt_flags=RTF_UP|(have_gw?RTF_GATEWAY:0)|
		(mask==htonl(UINT32_MAX)?RTF_HOST:0);
	entry.rt_metric=have_metric?(short)(metric+1U):0;
	entry.rt_dev=(char*)device;
	ip_route_addr(&entry.rt_dst,dest);ip_route_addr(&entry.rt_genmask,mask);ip_route_addr(&entry.rt_gateway,gw);
	if(ioctl(fd,deleting?SIOCDELRT:SIOCADDRT,&entry)<0){net_perror("route");return 1;}
	return 0;
}

typedef struct ip6_route_record{
	struct in6_addr destination,source,gateway;
	uint8_t prefix,source_prefix;
	uint32_t metric,flags;
	char iface[IFNAMSIZ];
}ip6_route_record;

static int ip6_route_load(ip6_route_record**out,size_t*count){
	char*buffer=NULL,*line,*next;
	ip6_route_record*records=NULL;
	size_t capacity=0,used=0;
	int result=-1;
	if(!out||!count){errno=EINVAL;return -1;}
	*out=NULL,*count=0;
	if(ip_read_proc("/proc/net/ipv6_route",&buffer)<0)return -1;
	for(char*at=buffer;*at;at++)if(*at=='\n')capacity++;
	if(*buffer&&buffer[strlen(buffer)-1]!='\n')capacity++;
	if(capacity&&!(records=calloc(capacity,sizeof(*records))))goto out;
	line=buffer;
	while(line&&*line){
		char*at=line,*destination,*prefix,*source,*source_prefix,*gateway;
		char*metric,*refcount,*use,*flags,*iface,*extra;
		uint32_t parsed_prefix,parsed_source_prefix,parsed_refcount,parsed_use;
		next=strchr(line,'\n');
		if(next)*next++=0;
		destination=ip_next(&at);prefix=ip_next(&at);source=ip_next(&at);
		source_prefix=ip_next(&at);gateway=ip_next(&at);metric=ip_next(&at);
		refcount=ip_next(&at);use=ip_next(&at);flags=ip_next(&at);
		iface=ip_next(&at);extra=ip_next(&at);
		if(!destination){line=next;continue;}
		if(!prefix||!source||!source_prefix||!gateway||!metric||
		   !refcount||!use||!flags||!iface||extra||
		   ip_parse_ipv6_hex(destination,&records[used].destination)<0||
		   ip_parse_ipv6_hex(source,&records[used].source)<0||
		   ip_parse_ipv6_hex(gateway,&records[used].gateway)<0||
		   !net_parse_u32(prefix,&parsed_prefix,16)||parsed_prefix>128||
		   !net_parse_u32(source_prefix,&parsed_source_prefix,16)||
		   parsed_source_prefix>128||
		   !net_parse_u32(metric,&records[used].metric,16)||
		   !net_parse_u32(refcount,&parsed_refcount,16)||
		   !net_parse_u32(use,&parsed_use,16)||
		   !net_parse_u32(flags,&records[used].flags,16)||
		   strlen(iface)>=sizeof(records[used].iface)){
			errno=EPROTO;
			goto out;
		}
		records[used].prefix=(uint8_t)parsed_prefix;
		records[used].source_prefix=(uint8_t)parsed_source_prefix;
		strlcpy(records[used].iface,iface,sizeof(records[used].iface));
		used++;
		line=next;
	}
	*out=records,*count=used,records=NULL,result=0;
	out:
	free(records),free(buffer);
	return result;
}

static void ip6_route_print(const ip6_route_record*route){
	char destination[INET6_ADDRSTRLEN],gateway[INET6_ADDRSTRLEN];
	if(!route)return;
	if(!route->prefix&&ip_ipv6_unspecified(&route->destination))
		printf("default");
	else printf("%s/%u",inet_ntop(
		AF_INET6,&route->destination,destination,sizeof(destination)
	)?:"?",(unsigned)route->prefix);
	if(!ip_ipv6_unspecified(&route->gateway))
		printf(" via %s",inet_ntop(
			AF_INET6,&route->gateway,gateway,sizeof(gateway)
		)?:"?");
	printf(" dev %s",route->iface);
	if(route->flags&RTF_ADDRCONF)printf(" proto ra");
	else if(!(route->flags&RTF_GATEWAY)&&!route->metric)
		printf(" proto kernel");
	if(!(route->flags&RTF_GATEWAY))printf(" scope link");
	if(route->metric)printf(" metric %u",(unsigned)route->metric);
	putchar('\n');
}

static bool ip6_route_contains(
	const ip6_route_record*route,const struct in6_addr*address
){
	return route&&ip_ipv6_prefix_match(
		address,&route->destination,route->prefix
	);
}

static int ip_route_show6(int fd,int argc,char**argv){
	ip6_route_record*routes=NULL;
	size_t count=0;
	const char*device=NULL,*target=NULL;
	struct in6_addr address={0};
	uint8_t prefix=0;
	bool contains=false;
	(void)fd;
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		if(!strcmp(argv[i],"--"))continue;
		if(!strcmp(argv[i],"dev")||!strcmp(argv[i],"oif")){
			if(device||++i>=argc){
				net_error("%s: missing or duplicate device",argv[i-1]);
				return 2;
			}
			device=argv[i];
			continue;
		}
		if(!strcmp(argv[i],"to")||!strcmp(argv[i],"root")||
		   !strcmp(argv[i],"match")||!strcmp(argv[i],"exact")){
			const char*selector=argv[i];
			if(target||++i>=argc){net_error("%s: missing or duplicate prefix",selector);return 2;}
			target=argv[i];
			contains=!strcmp(selector,"to")||!strchr(target,'/');
		}else if(!target){
			target=argv[i];
			contains=!strchr(target,'/');
		}else {net_error("unknown route selector '%s'",argv[i]);return 2;}
	}
	if(target){
		if(!strcmp(target,"default")){
			memset(&address,0,sizeof(address)),prefix=0,contains=false;
		}else if(ip_parse_cidr6(target,&address,&prefix)<0){
			net_error("invalid route prefix '%s'",target);
			return 2;
		}else if(!contains)ip_ipv6_prefix_apply(&address,prefix);
	}
	if(ip6_route_load(&routes,&count)<0){
		net_perror("/proc/net/ipv6_route");
		return 1;
	}
	for(size_t i=0;i<count;i++){
		bool match=true;
		if(device&&strcmp(device,routes[i].iface))match=false;
		if(target){
			if(contains)match=ip6_route_contains(&routes[i],&address);
			else match=routes[i].prefix==prefix&&
				ip_ipv6_equal(&routes[i].destination,&address);
		}
		if(match)ip6_route_print(&routes[i]);
	}
	free(routes);
	return 0;
}

static int ip_route_modify6(int fd,int argc,char**argv,bool deleting){
	struct in6_rtmsg request={0};
	const char*target=NULL,*device=NULL;
	uint32_t metric=IP6_RT_PRIO_USER;
	uint8_t prefix=0;
	bool have_gateway=false;
	if(ip_help_requested(argc,argv)){ip_route_help();return 0;}
	for(int i=0;i<argc;i++){
		const char*key=argv[i];
		if(!strcmp(key,"--"))continue;
		if(!target&&!strcmp(key,"default")){
			target=key;
			continue;
		}
		if(!target&&!strcmp(key,"to")){
			if(++i>=argc){net_error("to: missing prefix");return 2;}
			target=argv[i];
			continue;
		}
		if(!target&&strcmp(key,"via")&&strcmp(key,"gw")&&
		   strcmp(key,"dev")&&strcmp(key,"metric")){
			target=key;
			continue;
		}
		if(!strcmp(key,"via")||!strcmp(key,"gw")){
			if(have_gateway||++i>=argc||inet_pton(
				AF_INET6,argv[i],&request.rtmsg_gateway
			)!=1||ip_ipv6_unspecified(&request.rtmsg_gateway)){
				net_error("%s: invalid or duplicate gateway",key);
				return 2;
			}
			have_gateway=true;
		}else if(!strcmp(key,"dev")){
			if(device||++i>=argc){net_error("dev: missing or duplicate device");return 2;}
			device=argv[i];
		}else if(!strcmp(key,"metric")){
			if(++i>=argc||!net_parse_u32(argv[i],&metric,10)){
				net_error("metric: invalid value");
				return 2;
			}
		}else {net_error("unknown route option '%s'",key);return 2;}
	}
	if(!target){net_error("missing route prefix");return 2;}
	if(strcmp(target,"default")&&ip_parse_cidr6(
		target,&request.rtmsg_dst,&prefix
	)<0){net_error("invalid route prefix '%s'",target);return 2;}
	if(!strcmp(target,"default"))prefix=0;
	ip_ipv6_prefix_apply(&request.rtmsg_dst,prefix);
	if(device){
		request.rtmsg_ifindex=(int)if_nametoindex(device);
		if(request.rtmsg_ifindex<=0){
			errno=ENODEV;
			net_perror(device);
			return 1;
		}
	}
	request.rtmsg_dst_len=prefix;
	request.rtmsg_metric=metric;
	request.rtmsg_flags=RTF_UP|(have_gateway?RTF_GATEWAY:0)|
		(prefix==128?RTF_HOST:0);
	if(ioctl(fd,deleting?SIOCDELRT:SIOCADDRT,&request)<0){
		net_perror("route");
		return 1;
	}
	return 0;
}

static int ip_neigh(int fd,int argc,char **argv){
	bool deleting=false;
	const char *host=NULL,*device=NULL,*hardware=NULL;
	uint8_t mac[6];
	if(argc<1){ip_neigh_help();return 2;}
	if(ip_help_requested(argc,argv)){ip_neigh_help();return 0;}
	if(!strcmp(argv[0],"show")){
		for(int i=1;i<argc;i++){
			if(!strcmp(argv[i],"dev")){
				if(device||++i>=argc){net_error("dev: missing or duplicate device");return 2;}
				device=argv[i];
			}else if(!host)host=argv[i];
			else {net_error("unknown neigh selector '%s'",argv[i]);return 2;}
		}
		if(device){
			char *buffer=malloc(16384),*line,*next;
			size_t length;
			if(!buffer){net_perror("malloc");return 1;}
			if(net_read_file("/proc/net/arp",buffer,16384,&length)<0){
				net_perror("/proc/net/arp");free(buffer);return 1;
			}
			line=buffer;
			while(line&&*line){
				char *at=line,*h,*hw,*dev;
				next=strchr(line,'\n');if(next)*next++=0;
				h=ip_next(&at);
				if(!h||!strcmp(h,"IP address")){line=next;continue;}
				(void)ip_next(&at);(void)ip_next(&at);hw=ip_next(&at);
				(void)ip_next(&at);dev=ip_next(&at);
				if(dev&&!strcmp(dev,device)&&(!host||!strcmp(h,host)))
					printf("%s lladdr %s dev %s\n",h,hw?:"-",dev);
				line=next;
			}
			free(buffer);
			return 0;
		}
		if(host)return arp_main(2,(char*[]){(char*)"arp",(char*)host});
		return arp_main(1,(char*[]){(char*)"arp"});
	}
	if(!strcmp(argv[0],"del")){deleting=true;}else if(!strcmp(argv[0],"add")||!strcmp(argv[0],"replace")){}else{net_error("unknown neigh command '%s'",argv[0]);return 2;}
	for(int i=1;i<argc;i++){
		if(!host){host=argv[i];continue;}
		if(!strcmp(argv[i],"lladdr")){
			if(hardware||++i>=argc){net_error("lladdr: missing or duplicate address");return 2;}
			hardware=argv[i];
		}else if(!strcmp(argv[i],"dev")){
			if(device||++i>=argc){net_error("dev: missing or duplicate device");return 2;}
			device=argv[i];
		}else {net_error("unknown neigh option '%s'",argv[i]);return 2;}
	}
	if(!host||!device||(!deleting&&(!hardware||net_parse_mac(hardware,mac)<0))){net_error("neigh requires ADDRESS dev IFACE and lladdr MAC");return 2;}
	if(deleting&&hardware){net_error("lladdr is not valid for neigh del");return 2;}
	struct arpreq request={0};uint32_t address;if(net_parse_ipv4(host,&address)<0)return 2;struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=address}};memcpy(&request.arp_pa,&in,sizeof(in));strlcpy(request.arp_dev,device,sizeof(request.arp_dev));if(deleting){if(ioctl(fd,SIOCDARP,&request)<0){net_perror("neigh del");return 1;}}else{request.arp_ha.sa_family=ARPHRD_ETHER;memcpy(request.arp_ha.sa_data,mac,6);request.arp_flags=ATF_COM;if(ioctl(fd,SIOCSARP,&request)<0){net_perror("neigh add");return 1;}}return 0;
}

int ip_main(int argc,char **argv){
	static const struct option options[]={
		{"family",required_argument,NULL,'f'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option,fd,family=AF_INET;
	const char*object;
	int object_kind;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"46f:h",options,NULL))!=-1){
		if(option=='h'){ip_help();return 0;}
		if(option=='4'){family=AF_INET;continue;}
		if(option=='6'){family=AF_INET6;continue;}
		if(option=='f'){
			if(!strcmp(optarg,"inet")||!strcmp(optarg,"ipv4")||
			   !strcmp(optarg,"4"))family=AF_INET;
			else if(!strcmp(optarg,"inet6")||!strcmp(optarg,"ipv6")||
			        !strcmp(optarg,"6"))family=AF_INET6;
			else{
				net_error("unknown address family '%s'",optarg);
				return 2;
			}
			continue;
		}
		ip_help();
		return 2;
	}
	if(optind>=argc){ip_help();return 2;}
	object=argv[optind++];
	if((object_kind=ip_object_parse(object))<0){net_error("unknown or ambiguous object '%s'",object);return 2;}
	if(ip_help_requested(argc-optind,argv+optind)){
		if(object_kind==IP_OBJECT_LINK)ip_link_help();
		else if(object_kind==IP_OBJECT_ADDRESS)ip_addr_help();
		else if(object_kind==IP_OBJECT_ROUTE)ip_route_help();
		else ip_neigh_help();
		return 0;
	}
	fd=family==AF_INET6?
		socket(AF_INET6,SOCK_RAW,IPPROTO_ICMPV6):net_open_admin();
	if(fd<0){net_perror("socket");return 1;}
	int result;
	if(object_kind==IP_OBJECT_LINK){
		if(optind<argc&&ip_word(argv[optind],"show")&&strlen(argv[optind])>=2)
			result=ip_link_show(fd,argc-optind-1,argv+optind+1);
		else if(optind<argc&&ip_word(argv[optind],"set")&&strlen(argv[optind])>=2)
			result=ip_link_set(fd,argc-optind-1,argv+optind+1);
		else result=ip_link_show(fd,argc-optind,argv+optind);
	}else if(object_kind==IP_OBJECT_ADDRESS){
		if(optind>=argc||ip_word(argv[optind],"show")||
		   ip_word(argv[optind],"list"))
			result=family==AF_INET6?
				ip_addr_show6(fd,optind<argc?argc-optind-1:0,
					optind<argc?argv+optind+1:NULL):
				ip_addr_show4(fd,optind<argc?argc-optind-1:0,
					optind<argc?argv+optind+1:NULL);
		else if(ip_word(argv[optind],"add"))
			result=family==AF_INET6?
				ip_addr_modify6(fd,argc-optind-1,argv+optind+1,false):
				ip_addr_modify4(fd,argc-optind-1,argv+optind+1,false);
		else if(ip_word(argv[optind],"delete"))
			result=family==AF_INET6?
				ip_addr_modify6(fd,argc-optind-1,argv+optind+1,true):
				ip_addr_modify4(fd,argc-optind-1,argv+optind+1,true);
		else result=family==AF_INET6?
			ip_addr_show6(fd,argc-optind,argv+optind):
			ip_addr_show4(fd,argc-optind,argv+optind);
	}else if(object_kind==IP_OBJECT_ROUTE){
		if(optind<argc&&!strcmp(argv[optind],"--"))optind++;
		if(optind>=argc)
			result=family==AF_INET6?ip_route_show6(fd,0,NULL):
				ip_route_show4(fd,0,NULL);
		else if(ip_word(argv[optind],"show")||ip_word(argv[optind],"list"))
			result=family==AF_INET6?
				ip_route_show6(fd,argc-optind-1,argv+optind+1):
				ip_route_show4(fd,argc-optind-1,argv+optind+1);
		else if(ip_word(argv[optind],"add"))
			result=family==AF_INET6?
				ip_route_modify6(fd,argc-optind-1,argv+optind+1,false):
				ip_route_modify4(fd,argc-optind-1,argv+optind+1,false);
		else if(ip_word(argv[optind],"delete"))
			result=family==AF_INET6?
				ip_route_modify6(fd,argc-optind-1,argv+optind+1,true):
				ip_route_modify4(fd,argc-optind-1,argv+optind+1,true);
		else if(ip_word(argv[optind],"get")){
			if(family==AF_INET6){
				net_error("route get is not valid with family inet6");
				result=2;
			}else result=ip_route_get(fd,argc-optind-1,argv+optind+1);
		}else {
			result=family==AF_INET6?
				ip_route_show6(fd,argc-optind,argv+optind):
				ip_route_show4(fd,argc-optind,argv+optind);
		}
	}else if(family==AF_INET6){
		net_error("neigh is not valid with family inet6");
		result=2;
	}else result=ip_neigh(fd,argc-optind,argv+optind);
	close(fd);return result;
}
