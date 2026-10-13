/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"

static void arp_help(void){
	puts("Usage: arp [-an] [-i IFACE] [HOST]\n"
	     "       arp -s HOST HWADDR [temp|pub|perm] [-i IFACE]\n"
	     "       arp -d HOST [-i IFACE]\n\n"
	     "Manage the IPv4 ARP cache.\n\n"
	     "  -a, --all       display all entries\n"
	     "  -d, --delete    delete an entry\n"
	     "  -i, --device IFACE select interface\n"
	     "  -n, --numeric   display numeric addresses\n"
	     "  -s, --set       add or replace an entry\n"
	     "  -h, --help      display this help and exit");
}

static char *arp_next(char **at){
	char *value;
	while(*at&&**at&&isspace((unsigned char)**at))(*at)++;
	if(!*at||!**at)return NULL;
	value=*at;
	while(**at&&!isspace((unsigned char)**at))(*at)++;
	if(**at)*(*at)++=0;
	return value;
}

static int arp_show(const char *host_filter,const char *device_filter){
	char *buffer,*line,*next;
	size_t length;
	buffer=malloc(16384);if(!buffer){net_perror("malloc");return 1;}
	if(net_read_file("/proc/net/arp",buffer,16384,&length)<0){net_perror("/proc/net/arp");free(buffer);return 1;}
	line=buffer;
	while(line&&*line){
		char *at=line,*host,*type,*flags,*hardware,*mask,*device;
		next=strchr(line,'\n');if(next)*next++=0;
		host=arp_next(&at);
		if(!host||!strcmp(host,"IP address")){line=next;continue;}
		type=arp_next(&at);flags=arp_next(&at);hardware=arp_next(&at);mask=arp_next(&at);device=arp_next(&at);
		(void)type;(void)mask;
		if(!type||!flags||!hardware||!device){line=next;continue;}
		if((host_filter&&strcmp(host_filter,host))||
		   (device_filter&&strcmp(device_filter,device))){line=next;continue;}
		printf("? (%s) at %s [%s] on %s\n",host,hardware,flags,device);
		line=next;
	}
	free(buffer);
	return 0;
}

static int arp_modify(int fd,bool deleting,const char *host,const char *hardware,const char *device,bool permanent,bool publish){
	struct arpreq request={0};
	uint32_t address;
	uint8_t mac[6];
	struct sockaddr_in in={.sin_family=AF_INET};
	if(!host||net_parse_ipv4(host,&address)<0){net_error("invalid host '%s'",host?:"");return 2;}
	in.sin_addr.s_addr=address;memcpy(&request.arp_pa,&in,sizeof(in));
	if(device)strlcpy(request.arp_dev,device,sizeof(request.arp_dev));
	if(deleting){
		if(!device)request.arp_dev[0]=0;
		if(ioctl(fd,SIOCDARP,&request)<0){net_perror("arp delete");return 1;}
		return 0;
	}
	if(!hardware||net_parse_mac(hardware,mac)<0){net_error("invalid hardware address");return 2;}
	request.arp_ha.sa_family=ARPHRD_ETHER;memcpy(request.arp_ha.sa_data,mac,6);
	request.arp_flags=ATF_COM|(permanent?ATF_PERM:0)|(publish?ATF_PUBL:0);
	if(ioctl(fd,SIOCSARP,&request)<0){net_perror("arp set");return 1;}
	return 0;
}

int arp_main(int argc,char **argv){
	static const struct option options[]={
		{"all",no_argument,NULL,'a'},{"delete",no_argument,NULL,'d'},
		{"device",required_argument,NULL,'i'},{"numeric",no_argument,NULL,'n'},
		{"set",no_argument,NULL,'s'},{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option,fd;bool all=false,deleting=false,setting=false,numeric=false,permanent=false,publish=false;
	const char *device=NULL,*host=NULL,*hardware=NULL;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"adi:nsh",options,NULL))!=-1){
		switch(option){case 'a':all=true;break;case 'd':deleting=true;break;case 'i':device=optarg;break;case 'n':numeric=true;break;case 's':setting=true;break;case 'h':arp_help();return 0;default:arp_help();return 2;}
	}
	(void)numeric;
	if(optind<argc)host=argv[optind++];
	if(setting){
		if(optind>=argc){net_error("missing hardware address");return 2;}
		hardware=argv[optind++];
		while(optind<argc){if(!strcmp(argv[optind],"perm")){permanent=true;optind++;}else if(!strcmp(argv[optind],"pub")){publish=true;optind++;}else if(!strcmp(argv[optind],"temp")){optind++;}else{net_error("unknown argument '%s'",argv[optind]);return 2;}}
	}else if(optind<argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
	fd=net_open_admin();if(fd<0){net_perror("socket");return 1;}
	if(setting||deleting){int r=arp_modify(fd,deleting,host,hardware,device,permanent,publish);close(fd);return r;}
	(void)all;
	{int r=arp_show(host,device);close(fd);return r;}
}
