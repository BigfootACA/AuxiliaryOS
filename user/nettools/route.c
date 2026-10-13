/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<limits.h>

static void route_help(void){
	puts("Usage: route [-n] [-A inet] [add|del] TARGET [netmask MASK] "
	     "[gw GATEWAY] [dev IFACE] [metric N]\n\n"
	     "Show or modify the IPv4 routing table.\n\n"
	     "  -n, --numeric    show numeric addresses\n"
	     "  -A, --family inet use IPv4\n"
	     "  -h, --help       display this help and exit");
}

static int route_addr(struct sockaddr *address,uint32_t value){
	struct sockaddr_in in={.sin_family=AF_INET,.sin_addr={.s_addr=value}};
	memcpy(address,&in,sizeof(in));
	return 0;
}

static uint32_t route_default_netmask(uint32_t address){
	uint32_t host=ntohl(address),mask;
	if(IN_CLASSA(host))mask=0xff000000U;
	else if(IN_CLASSB(host))mask=0xffff0000U;
	else mask=0xffffff00U;
	if((host&~mask)==0)return htonl(mask);
	if((host&0xffU)==0)return htonl(0xffffff00U);
	return htonl(UINT32_MAX);
}

static char *route_next(char **at){
	char *value;
	while(*at&&**at&&isspace((unsigned char)**at))(*at)++;
	if(!*at||!**at)return NULL;
	value=*at;
	while(**at&&!isspace((unsigned char)**at))(*at)++;
	if(**at)*(*at)++=0;
	return value;
}

static int route_show(void){
	char *buffer,*line,*next;
	size_t length;
	buffer=malloc(16384);if(!buffer){net_perror("malloc");return 1;}
	if(net_read_file("/proc/net/route",buffer,16384,&length)<0){net_perror("/proc/net/route");free(buffer);return 1;}
	line=buffer;
	while(line&&*line){
		next=strchr(line,'\n');if(next)*next++=0;
		char *at=line,*iface,*destination,*gateway,*flags,*metric,*mask;
		iface=route_next(&at);
		if(!iface||!strcmp(iface,"Iface")){line=next;continue;}
		destination=route_next(&at);gateway=route_next(&at);flags=route_next(&at);
		(void)route_next(&at);(void)route_next(&at);metric=route_next(&at);
		mask=route_next(&at);
		if(!destination||!gateway||!flags||!metric||!mask){line=next;continue;}
		uint32_t d=(uint32_t)strtoul(destination,NULL,16),g=(uint32_t)strtoul(gateway,NULL,16),m=(uint32_t)strtoul(mask,NULL,16),f=(uint32_t)strtoul(flags,NULL,16);
		char dtext[INET_ADDRSTRLEN],gtext[INET_ADDRSTRLEN],mtext[INET_ADDRSTRLEN];
		printf("%-16s %-16s %-16s %-8x %-6u %s\n",net_ipv4(d,dtext,sizeof(dtext))?:"?",(f&RTF_GATEWAY)?(net_ipv4(g,gtext,sizeof(gtext))?:"?"):"0.0.0.0",net_ipv4(m,mtext,sizeof(mtext))?:"?",f,(unsigned)strtoul(metric,NULL,10),iface);
		line=next;
	}
	free(buffer);
	return 0;
}

static int route_modify(int fd,int argc,char **argv,bool deleting){
	struct rtentry entry={0};
	char target[INET_ADDRSTRLEN]={0},device[IFNAMSIZ]={0};
	uint32_t address,mask=0,gateway=0,metric=0;
	bool host=false,network=false,have_gateway=false,have_mask=false,have_metric=false;
	if(argc<1){net_error("missing route target");return 2;}
	if(!strcmp(argv[0],"-net")||!strcmp(argv[0],"net")){network=true;argv++;argc--;}
	else if(!strcmp(argv[0],"-host")||!strcmp(argv[0],"host")){host=true;argv++;argc--;}
	if(argc<1){net_error("invalid route target");return 2;}
	if(!strcmp(argv[0],"default"))address=0,network=true;
	else if(net_parse_ipv4(argv[0],&address)<0){net_error("invalid route target");return 2;}
	strlcpy(target,argv[0],sizeof(target));argv++;argc--;
	while(argc){
		const char *key=argv[0],*value;
		if(!strcmp(key,"netmask")||!strcmp(key,"gw")||!strcmp(key,"gateway")||!strcmp(key,"dev")||!strcmp(key,"metric")){
			if(argc<2){net_error("%s: missing value",key);return 2;}
			value=argv[1];argv+=2;argc-=2;
			if(!strcmp(key,"netmask")){if(net_parse_prefix(value,&mask,NULL)<0){net_error("invalid netmask");return 2;}have_mask=true;}
			else if(!strcmp(key,"gw")||!strcmp(key,"gateway")){if(net_parse_ipv4(value,&gateway)<0){net_error("invalid gateway");return 2;}have_gateway=true;}
			else if(!strcmp(key,"dev")){if(strlen(value)>=sizeof(device)){net_error("invalid device");return 2;}strlcpy(device,value,sizeof(device));}
			else if(!net_parse_u32(value,&metric,10)||
				metric>(uint32_t)SHORT_MAX-1U){net_error("invalid metric");return 2;}
			else have_metric=true;
		}else{net_error("unknown argument '%s'",key);return 2;}
	}
	if(!have_mask)mask=host?htonl(UINT32_MAX):
		address?(network?route_default_netmask(address):htonl(UINT32_MAX)):0;
	if(host)mask=htonl(0xffffffffU);
	entry.rt_flags=RTF_UP|(have_gateway?RTF_GATEWAY:0)|(host?RTF_HOST:0);
	entry.rt_metric=have_metric?(short)(metric+1U):0;
	entry.rt_dev=device[0]?device:NULL;
	route_addr(&entry.rt_dst,address);route_addr(&entry.rt_genmask,mask);route_addr(&entry.rt_gateway,gateway);
	if(ioctl(fd,deleting?SIOCDELRT:SIOCADDRT,&entry)<0){net_perror("route");return 1;}
	return 0;
}

int route_main(int argc,char **argv){
	static const struct option options[]={
		{"numeric",no_argument,NULL,'n'},{"family",required_argument,NULL,'A'},
		{"help",no_argument,NULL,'h'},{NULL,0,NULL,0},
	};
	int option,fd;bool numeric=false;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"nA:eh",options,NULL))!=-1){
		if(option=='n')numeric=true;
		else if(option=='A'){if(strcmp(optarg,"inet")){net_error("unsupported address family '%s'",optarg);return 2;}}
		else if(option=='e')continue;
		else if(option=='h'){route_help();return 0;}
		else {route_help();return 2;}
	}
	(void)numeric;
	fd=net_open_admin();if(fd<0){net_perror("socket");return 1;}
	if(optind>=argc){int r=route_show();close(fd);return r;}
	if(!strcmp(argv[optind],"add")||!strcmp(argv[optind],"del")){
		bool deleting=!strcmp(argv[optind],"del");
		int r=route_modify(fd,argc-optind-1,argv+optind+1,deleting);
		close(fd);return r;
	}
	if(!strcmp(argv[optind],"-n")){close(fd);return route_show();}
	net_error("unknown command '%s'",argv[optind]);close(fd);return 2;
}
