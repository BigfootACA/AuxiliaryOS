/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"

static void ifconfig_help(void){
	puts("Usage: ifconfig [-a] [INTERFACE] [ADDRESS] [netmask MASK] "
	     "[broadcast ADDRESS] [mtu MTU] [hw ether ADDRESS] [up|down]\n\n"
	     "Configure or display network interfaces.\n\n"
	     "  -a, --all       display all interfaces\n"
	     "  -h, --help      display this help and exit");
}

static void show_one(int fd,const char *name){
	struct ifreq request;
	short flags=0;
	uint32_t address,mask,broadcast;
	char text[INET_ADDRSTRLEN],mac[32];
	if(net_get_flags(fd,name,&flags)<0)return;
	printf("%s: flags=%#x",name,(unsigned short)flags);
	if(flags&IFF_UP)put(" UP");
	if(flags&IFF_RUNNING)put(" RUNNING");
	if(flags&IFF_LOOPBACK)put(" LOOPBACK");
	putchar('\n');
	if(net_get_addr(fd,SIOCGIFADDR,name,&address)==0)
		printf("\tinet %s",net_ipv4(address,text,sizeof(text))?:"?");
	if(net_get_addr(fd,SIOCGIFNETMASK,name,&mask)==0)
		printf(" netmask %s",net_ipv4(mask,text,sizeof(text))?:"?");
	if(net_get_addr(fd,SIOCGIFBRDADDR,name,&broadcast)==0)
		printf(" broadcast %s",net_ipv4(broadcast,text,sizeof(text))?:"?");
	if(net_get_addr(fd,SIOCGIFADDR,name,&address)==0)putchar('\n');
	if(net_get_ifreq(fd,SIOCGIFHWADDR,name,&request)==0){
		net_mac((const uint8_t*)request.ifr_hwaddr.sa_data,6,mac,sizeof(mac));
		printf("\tether %s\n",mac);
	}
	if(net_get_ifreq(fd,SIOCGIFMTU,name,&request)==0)
		printf("\tmtu %d\n",request.ifr_mtu);
}

static int show_all(int fd,bool all){
	struct if_nameindex *names;
	if(net_get_names(&names)<0){net_perror("interfaces");return 1;}
	for(size_t i=0;names[i].if_name;i++){
		short flags;
		if(!all&&net_get_flags(fd,names[i].if_name,&flags)==0&&!(flags&IFF_UP))continue;
		show_one(fd,names[i].if_name);
	}
	net_free_names(names);
	return 0;
}

int ifconfig_main(int argc,char **argv){
	static const struct option options[]={
		{"all",no_argument,NULL,'a'},{"help",no_argument,NULL,'h'},{NULL,0,NULL,0},
	};
	int fd,option;
	bool all=false;
	const char *name;
	uint32_t address=0,mask=0,broadcast=0,mtu=0;
	uint8_t mac[6];
	bool set_address=false,set_mask=false,set_broadcast=false,set_mtu=false,set_mac=false;
	bool change_up=false,up=false;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"ah",options,NULL))!=-1){
		if(option=='a')all=true;
		else if(option=='h'){ifconfig_help();return 0;}
		else {ifconfig_help();return 2;}
	}
	if((fd=net_open_admin())<0){net_perror("socket");return 1;}
	if(optind>=argc){int r=show_all(fd,all);close(fd);return r;}
	name=argv[optind++];
	if(optind>=argc){
		short flags;
		if(net_get_flags(fd,name,&flags)<0){net_perror(name);close(fd);return 1;}
		show_one(fd,name);
		close(fd);
		return 0;
	}
	while(optind<argc){
		const char *arg=argv[optind++];
		if(!strcmp(arg,"up")){change_up=true;up=true;continue;}
		if(!strcmp(arg,"down")){change_up=true;up=false;continue;}
		if(!strcmp(arg,"netmask")||!strcmp(arg,"broadcast")||!strcmp(arg,"mtu")||!strcmp(arg,"hw")){
			const char *value;
			if(optind>=argc){net_error("%s: missing value",arg);close(fd);return 2;}
			value=argv[optind++];
			if(!strcmp(arg,"netmask")){
				if(net_parse_prefix(value,&mask,NULL)<0){net_error("invalid netmask '%s'",value);close(fd);return 2;}
				set_mask=true;
			}else if(!strcmp(arg,"broadcast")){
				if(net_parse_ipv4(value,&broadcast)<0){net_error("invalid broadcast '%s'",value);close(fd);return 2;}
				set_broadcast=true;
			}else if(!strcmp(arg,"mtu")){
				if(!net_parse_u32(value,&mtu,10)||!mtu){net_error("invalid mtu '%s'",value);close(fd);return 2;}
				set_mtu=true;
			}else{
				if(strcmp(value,"ether")||optind>=argc||net_parse_mac(argv[optind++],mac)<0){net_error("invalid hardware address");close(fd);return 2;}
				set_mac=true;
			}
			continue;
		}
		if(!set_address&&net_parse_ipv4(arg,&address)==0){set_address=true;continue;}
		net_error("unknown argument '%s'",arg);close(fd);return 2;
	}
	if(set_address&&net_set_addr(fd,SIOCSIFADDR,name,address)<0){net_perror(name);close(fd);return 1;}
	if(set_mask&&net_set_addr(fd,SIOCSIFNETMASK,name,mask)<0){net_perror(name);close(fd);return 1;}
	if(set_broadcast&&net_set_addr(fd,SIOCSIFBRDADDR,name,broadcast)<0){net_perror(name);close(fd);return 1;}
	if(set_mtu){struct ifreq request={0};strlcpy(request.ifr_name,name,sizeof(request.ifr_name));request.ifr_mtu=(int)mtu;if(ioctl(fd,SIOCSIFMTU,&request)<0){net_perror(name);close(fd);return 1;}}
	if(set_mac){struct ifreq request={0};strlcpy(request.ifr_name,name,sizeof(request.ifr_name));request.ifr_hwaddr.sa_family=ARPHRD_ETHER;memcpy(request.ifr_hwaddr.sa_data,mac,6);if(ioctl(fd,SIOCSIFHWADDR,&request)<0){net_perror(name);close(fd);return 1;}}
	if(change_up){short flags;if(net_get_flags(fd,name,&flags)<0||net_set_flags(fd,name,up?(short)(flags|IFF_UP):(short)(flags&~IFF_UP))<0){net_perror(name);close(fd);return 1;}}
	close(fd);
	return 0;
}
