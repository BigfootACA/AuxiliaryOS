/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<time.h>
#include<linux/if_ether.h>
#include<linux/if_packet.h>

typedef struct arping_payload{
	struct arphdr header;
	uint8_t sender_hardware[ETH_ALEN];
	uint32_t sender_protocol;
	uint8_t target_hardware[ETH_ALEN];
	uint32_t target_protocol;
}__attribute__((packed)) arping_payload;

static void arping_help(void){
	puts("Usage: arping [OPTION...] DESTINATION\n\n"
	     "Send ARP requests and report neighbor replies.\n\n"
	     "  -f, --quit             exit after the first reply\n"
	     "  -q, --quiet            suppress normal output\n"
	     "  -b, --broadcast        always use broadcast requests\n"
	     "  -D, --duplicate        duplicate address detection mode\n"
	     "  -U, --unsolicited      send an unsolicited ARP request\n"
	     "  -A, --announce         send an unsolicited ARP reply\n"
	     "  -c, --count N          stop after N requests\n"
	     "  -w, --timeout SEC      stop after SEC seconds\n"
	     "  -i, --interval SEC     wait SEC seconds between requests\n"
	     "  -I, --interface IFACE select interface\n"
	     "  -s, --source ADDRESS   use source IPv4 address\n"
	     "  -h, --help             display this help and exit\n"
	     "  -V, --version          display version information and exit");
}

static uint64_t arping_now_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000ULL+(uint64_t)ts.tv_nsec/1000000ULL;
}

static void arping_wait_until(uint64_t deadline){
	uint64_t now;
	while((now=arping_now_ms())<deadline){
		uint64_t remaining=deadline-now;
		usleep((unsigned)MIN(remaining,1ULL)*1000U);
	}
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

static int arping_interface(int fd,const char*name,unsigned*ifindex,uint8_t mac[ETH_ALEN]){
	struct ifreq request;
	if(net_get_ifreq(fd,SIOCGIFINDEX,name,&request)<0)return -1;
	if(request.ifr_ifindex<=0){errno=ENODEV;return -1;}
	*ifindex=(unsigned)request.ifr_ifindex;
	if(net_get_ifreq(fd,SIOCGIFHWADDR,name,&request)<0)return -1;
	if(request.ifr_hwaddr.sa_family!=ARPHRD_ETHER){errno=EAFNOSUPPORT;return -1;}
	memcpy(mac,request.ifr_hwaddr.sa_data,ETH_ALEN);
	return 0;
}

static int arping_send(
	int fd,unsigned ifindex,const uint8_t destination[ETH_ALEN],
	const uint8_t source_mac[ETH_ALEN],uint32_t source,uint32_t target,
	uint16_t operation
){
	arping_payload packet={0};
	struct sockaddr_ll address={
		.sll_family=AF_PACKET,
		.sll_protocol=htons(ETH_P_ARP),
		.sll_ifindex=(int)ifindex,
		.sll_halen=ETH_ALEN,
	};
	packet.header.ar_hrd=htons(ARPHRD_ETHER);
	packet.header.ar_pro=htons(ETH_P_IP);
	packet.header.ar_hln=ETH_ALEN;
	packet.header.ar_pln=sizeof(uint32_t);
	packet.header.ar_op=htons(operation);
	memcpy(packet.sender_hardware,source_mac,ETH_ALEN);
	packet.sender_protocol=source;
	if(operation==ARPOP_REPLY)
		memcpy(packet.target_hardware,destination,ETH_ALEN);
	packet.target_protocol=target;
	memcpy(address.sll_addr,destination,ETH_ALEN);
	return (int)sendto(
		fd,&packet,sizeof(packet),MSG_DONTWAIT,
		(const struct sockaddr*)&address,sizeof(address)
	);
}

static bool arping_packet_valid(
	const arping_payload*packet,const uint8_t local_hardware[ETH_ALEN],
	uint32_t source,uint32_t destination,bool duplicate
){
	uint16_t operation;
	static const uint8_t zero[ETH_ALEN]={0};
	if(ntohs(packet->header.ar_hrd)!=ARPHRD_ETHER||
	   ntohs(packet->header.ar_pro)!=ETH_P_IP||
	   packet->header.ar_hln!=ETH_ALEN||
	   packet->header.ar_pln!=sizeof(uint32_t)||
	   !memcmp(packet->sender_hardware,zero,ETH_ALEN)||
	   (packet->sender_hardware[0]&1)||
	   !memcmp(packet->sender_hardware,local_hardware,ETH_ALEN))return false;
	operation=ntohs(packet->header.ar_op);
	if(operation!=ARPOP_REQUEST&&operation!=ARPOP_REPLY)return false;
	if(duplicate)return packet->sender_protocol==destination||
		(operation==ARPOP_REQUEST&&!packet->sender_protocol&&
		 packet->target_protocol==destination);
	return operation==ARPOP_REPLY&&packet->sender_protocol==destination&&
		packet->target_protocol==source&&
		!memcmp(packet->target_hardware,local_hardware,ETH_ALEN);
}

int arping_main(int argc,char**argv){
	static const struct option options[]={
		{"quit",no_argument,NULL,'f'},
		{"quiet",no_argument,NULL,'q'},
		{"broadcast",no_argument,NULL,'b'},
		{"duplicate",no_argument,NULL,'D'},
		{"unsolicited",no_argument,NULL,'U'},
		{"announce",no_argument,NULL,'A'},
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
	uint32_t count=1,timeout=0,interval=1,destination,source=0;
	bool quit=false,quiet=false,broadcast=false,duplicate=false;
	bool unsolicited=false,announce=false,timeout_set=false;
	bool announcement;
	int option,admin,fd,status=1;
	unsigned ifindex;
	uint8_t source_mac[ETH_ALEN],destination_mac[ETH_ALEN],peer_mac[ETH_ALEN];
	char device[IFNAMSIZ],source_text[INET_ADDRSTRLEN],destination_text[INET_ADDRSTRLEN];
	uint32_t sent_count=0,received_count=0;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"fqbDUAc:w:i:I:s:hV",options,NULL))!=-1){
		switch(option){
		case 'f':quit=true;break;
		case 'q':quiet=true;break;
		case 'b':broadcast=true;break;
		case 'D':duplicate=true;break;
		case 'U':unsolicited=true;break;
		case 'A':announce=true;break;
		case 'c':if(!net_parse_u32(optarg,&count,10)||!count){net_error("invalid count");return 2;}break;
		case 'w':if(!net_parse_u32(optarg,&timeout,10)||!timeout){net_error("invalid timeout");return 2;}timeout_set=true;break;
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
	if(unsolicited&&announce){net_error("--unsolicited and --announce are mutually exclusive");return 2;}
	announcement=unsolicited||announce;
	admin=net_open_admin();
	if(admin<0){net_perror("socket");return 1;}
	if(arping_select_device(admin,device_arg,device)<0){net_perror("interface");close(admin);return 1;}
	if(arping_interface(admin,device,&ifindex,source_mac)<0){net_perror(device);close(admin);return 1;}
	if(duplicate)source=0;
	else if(announcement&&!source_arg)source=destination;
	else if(!source&&net_get_addr(admin,SIOCGIFADDR,device,&source)<0)source=0;
	memset(destination_mac,0xff,sizeof(destination_mac));
	net_ipv4(destination,destination_text,sizeof(destination_text));
	if(source)net_ipv4(source,source_text,sizeof(source_text));
	if(!quiet)printf("ARPING %s from %s %s\n",destination_text,source?source_text:"0.0.0.0",device);
	fd=socket(AF_PACKET,SOCK_DGRAM|SOCK_NONBLOCK,htons(ETH_P_ARP));
	if(fd<0){net_perror("socket");close(admin);return 1;}
	{
		struct sockaddr_ll bind_address={
			.sll_family=AF_PACKET,
			.sll_protocol=htons(ETH_P_ARP),
			.sll_ifindex=(int)ifindex,
		};
		if(bind(fd,(const struct sockaddr*)&bind_address,sizeof(bind_address))<0){
			net_perror("bind");close(fd);close(admin);return 1;
		}
	}
	{
		uint64_t end=timeout_set?
			arping_now_ms()+(uint64_t)timeout*1000ULL:UINT64_MAX;
		uint64_t next_send=arping_now_ms();
		for(unsigned sequence=0;sequence<count;sequence++){
			uint64_t deadline,started;
			bool found=false;
			uint16_t operation=announce?ARPOP_REPLY:ARPOP_REQUEST;
			uint32_t request_target=destination;
			if(next_send>=end)break;
			arping_wait_until(MIN(next_send,end));
			if(arping_now_ms()>=end)break;
			started=arping_now_ms();
			next_send=started+(uint64_t)interval*1000ULL;
			deadline=MIN(end,interval?next_send:started+1);
			if(!broadcast&&!found&&received_count)memcpy(destination_mac,peer_mac,ETH_ALEN);
			if(arping_send(
				fd,ifindex,destination_mac,source_mac,
				source,request_target,operation
			)<0){net_perror("sendto");status=1;break;}
			sent_count++;
			if(announcement){status=0;continue;}
			while(arping_now_ms()<deadline){
				arping_payload packet;
				struct sockaddr_ll address;
				ssize_t length=recvfrom(
					fd,&packet,sizeof(packet),MSG_DONTWAIT,
					(struct sockaddr*)&address,(socklen_t[]){sizeof(address)}
				);
				if(length<0){if(errno!=EAGAIN&&errno!=EINTR)break;usleep(1000);continue;}
				if((size_t)length<sizeof(packet)||!arping_packet_valid(
					&packet,source_mac,source,destination,duplicate
				))continue;
				memcpy(peer_mac,packet.sender_hardware,ETH_ALEN);
				memcpy(destination_mac,packet.sender_hardware,ETH_ALEN);
				if(!quiet){
					char mac[32];
					net_mac(packet.sender_hardware,ETH_ALEN,mac,sizeof(mac));
					printf("Unicast reply from %s [%s] %llu ms%s\n",
						destination_text,mac,
						(unsigned long long)(arping_now_ms()-started),
						duplicate?" DUPLICATE":"");
				}
				found=true;received_count++;status=duplicate?1:0;
				break;
			}
			if(!found&&!quiet&&!announcement)printf("Timeout waiting for %s\n",destination_text);
			if(found&&(quit||duplicate))break;
		}
	}
	if(!quiet)printf("Sent %u probes, received %u replies\n",sent_count,received_count);
	close(fd);close(admin);
	if(duplicate)return received_count?1:0;
	return status;
}
