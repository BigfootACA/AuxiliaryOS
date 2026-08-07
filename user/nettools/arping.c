/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<time.h>

static void arping_help(void){
	puts("Usage: arping [OPTION...] DESTINATION\n\n"
	     "Send ARP requests and report neighbor replies.\n\n"
	     "  -f, --quit             exit after the first reply\n"
	     "  -q, --quiet            suppress normal output\n"
	     "  -b, --broadcast        use broadcast requests\n"
	     "  -D, --duplicate        duplicate address detection mode\n"
	     "  -c, --count N          stop after N requests\n"
	     "  -w, --timeout SEC      stop after SEC seconds\n"
	     "  -i, --interval SEC     wait SEC seconds between requests\n"
	     "  -I, --interface IFACE select interface\n"
	     "  -s, --source ADDRESS   use source IPv4 address\n"
	     "  -h, --help             display this help and exit\n"
	     "  -V, --version          display version information and exit");
}

static uint16_t arping_checksum(const void*data,size_t length){
	const uint8_t*bytes=data;
	uint32_t sum=0;
	while(length>=2){sum+=((uint16_t)bytes[0]<<8)|bytes[1];bytes+=2;length-=2;}
	if(length)sum+=(uint16_t)bytes[0]<<8;
	while(sum>>16)sum=(sum&0xffffU)+(sum>>16);
	return htons((uint16_t)~sum);
}

static uint64_t arping_now_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000ULL+(uint64_t)ts.tv_nsec/1000000ULL;
}

static int arping_select_device(int fd,const char*requested,char out[IFNAMSIZ]){
	struct if_nameindex*names;
	if(requested){strlcpy(out,requested,IFNAMSIZ);return 0;}
	if(net_get_names(&names)<0)return -1;
	for(size_t i=0;names[i].if_name;i++){
		struct ifreq request;
		short flags;
		if(net_get_flags(fd,names[i].if_name,&flags)<0||
			!(flags&IFF_UP)||(flags&IFF_LOOPBACK))continue;
		if(net_get_ifreq(fd,SIOCGIFHWADDR,names[i].if_name,&request)==0&&
			request.ifr_hwaddr.sa_family==ARPHRD_ETHER){
			strlcpy(out,names[i].if_name,IFNAMSIZ);
			net_free_names(names);return 0;
		}
	}
	net_free_names(names);
	errno=ENODEV;
	return -1;
}

static int arping_send_probe(int fd,uint32_t destination,unsigned sequence){
	struct icmphdr packet={0};
	struct sockaddr_in target={
		.sin_family=AF_INET,.sin_addr={.s_addr=destination},
	};
	packet.type=ICMP_ECHO;
	packet.un.echo.id=htons((uint16_t)getpid());
	packet.un.echo.sequence=htons((uint16_t)sequence);
	packet.checksum=arping_checksum(&packet,sizeof(packet));
	return (int)sendto(fd,&packet,sizeof(packet),MSG_DONTWAIT,
		(const struct sockaddr*)&target,sizeof(target));
}

static int arping_lookup(int fd,const char*device,uint32_t destination,
	uint8_t hardware[6]){
	struct arpreq request={0};
	struct sockaddr_in address={
		.sin_family=AF_INET,.sin_addr={.s_addr=destination},
	};
	memcpy(&request.arp_pa,&address,sizeof(address));
	strlcpy(request.arp_dev,device,sizeof(request.arp_dev));
	if(ioctl(fd,SIOCGARP,&request)<0)return -1;
	memcpy(hardware,request.arp_ha.sa_data,6);
	return 0;
}

int arping_main(int argc,char**argv){
	static const struct option options[]={
		{"quit",no_argument,NULL,'f'},
		{"quiet",no_argument,NULL,'q'},
		{"broadcast",no_argument,NULL,'b'},
		{"duplicate",no_argument,NULL,'D'},
		{"count",required_argument,NULL,'c'},
		{"timeout",required_argument,NULL,'w'},
		{"interval",required_argument,NULL,'i'},
		{"interface",required_argument,NULL,'I'},
		{"source",required_argument,NULL,'s'},
		{"help",no_argument,NULL,'h'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	const char*device_arg=NULL,*source_arg=NULL,*destination_arg;
	uint32_t count=1,timeout=5,interval=1,destination,source=0;
	bool quit=false,quiet=false,broadcast=false,duplicate=false;
	int option,fd,status=1;
	char device[IFNAMSIZ],source_text[INET_ADDRSTRLEN],destination_text[INET_ADDRSTRLEN];
	uint8_t hardware[6];
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"fqbDc:w:i:I:s:hV",options,NULL))!=-1){
		switch(option){
		case 'f':quit=true;break;
		case 'q':quiet=true;break;
		case 'b':broadcast=true;break;
		case 'D':duplicate=true;break;
		case 'c':if(!net_parse_u32(optarg,&count,10)||!count){net_error("invalid count");return 2;}break;
		case 'w':if(!net_parse_u32(optarg,&timeout,10)||!timeout){net_error("invalid timeout");return 2;}break;
		case 'i':if(!net_parse_u32(optarg,&interval,10)){net_error("invalid interval");return 2;}break;
		case 'I':device_arg=optarg;break;
		case 's':source_arg=optarg;break;
		case 'h':arping_help();return 0;
		case 'V':puts("arping (AuxiliaryOS nettools) 1.0");return 0;
		default:arping_help();return 2;
		}
	}
	if(optind>=argc){net_error("missing destination");return 2;}
	destination_arg=argv[optind++];
	if(optind<argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
	if(net_parse_ipv4(destination_arg,&destination)<0){net_error("invalid destination '%s'",destination_arg);return 2;}
	if(source_arg&&net_parse_ipv4(source_arg,&source)<0){net_error("invalid source '%s'",source_arg);return 2;}
	fd=net_open_admin();
	if(fd<0){net_perror("socket");return 1;}
	if(arping_select_device(fd,device_arg,device)<0){net_perror("interface");close(fd);return 1;}
	if(!source&&net_get_addr(fd,SIOCGIFADDR,device,&source)<0)source=0;
	(void)broadcast;
	if(!quiet){
		net_ipv4(destination,destination_text,sizeof(destination_text));
		if(source)net_ipv4(source,source_text,sizeof(source_text));
		printf("ARPING %s from %s %s\n",destination_text,
			source?source_text:"0.0.0.0",device);
	}
	{
		int raw=socket(AF_INET,SOCK_RAW|SOCK_NONBLOCK,IPPROTO_ICMP);
		uint64_t end=arping_now_ms()+(uint64_t)timeout*1000ULL;
		if(raw<0){net_perror("socket");close(fd);return 1;}
		if(setsockopt(raw,SOL_SOCKET,SO_BINDTODEVICE,device,
			(socklen_t)(strlen(device)+1))<0){net_perror(device);close(raw);close(fd);return 1;}
		if(source&&bind(raw,(const struct sockaddr*)&(struct sockaddr_in){
			.sin_family=AF_INET,.sin_addr={.s_addr=source},
		},sizeof(struct sockaddr_in))<0){net_perror("bind");close(raw);close(fd);return 1;}
		for(unsigned sequence=0;sequence<count&&arping_now_ms()<end;sequence++){
			uint64_t deadline=MIN(end,arping_now_ms()+1000ULL);
			bool found=false;
			if(arping_send_probe(raw,destination,sequence)<0){
				if(errno!=EAGAIN){net_perror("sendto");status=1;break;}
			}
			while(arping_now_ms()<deadline){
				if(arping_lookup(fd,device,destination,hardware)==0){
					char mac[32];net_mac(hardware,6,mac,sizeof(mac));
					if(!quiet)printf("Unicast reply from %s [%s] %s\n",
						destination_arg,mac,duplicate?"DUPLICATE":"");
					found=true;status=duplicate?1:0;break;
				}
				usleep(10000);
			}
			if(found&&(quit||duplicate))break;
			if(!found&&!quiet)printf("Timeout waiting for %s\n",destination_arg);
			if(sequence+1<count&&interval)
				usleep((unsigned)MIN(interval,UINT_MAX/1000000U)*1000000U);
		}
		close(raw);
	}
	close(fd);
	return status;
}
