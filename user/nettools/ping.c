/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<time.h>

static void ping_help(void){
	puts("Usage: ping [OPTION...] DESTINATION\n\n"
	     "Send ICMP echo requests.\n\n"
	     "  -4, --ipv4             use IPv4\n"
	     "  -c, --count N          stop after N replies\n"
	     "  -i, --interval SEC     wait SEC between requests\n"
	     "  -I, --interface IFACE bind to interface\n"
	     "  -n, --numeric          do not resolve names\n"
	     "  -q, --quiet            summary only\n"
	     "  -s, --size BYTES       payload size\n"
	     "  -t, --ttl N             IP time to live\n"
	     "  -W, --timeout SEC      reply timeout\n"
	     "  -h, --help             display this help and exit");
}

static uint16_t ping_checksum(const void *data,size_t length){
	const uint8_t *bytes=data;
	uint32_t sum=0;
	while(length>=2){sum+=((uint16_t)bytes[0]<<8)|bytes[1];bytes+=2;length-=2;}
	if(length)sum+=(uint16_t)bytes[0]<<8;
	while(sum>>16)sum=(sum&0xffff)+(sum>>16);
	return htons((uint16_t)~sum);
}

static uint64_t parse_duration_ns(const char *text,bool *ok){
	const char *at=text;uint64_t whole=0,fraction=0,scale=1;bool dot=false;
	*ok=false;
	if(!text||!*text)return 0;
	while(*at){
		if(*at=='.'){if(dot)return 0;dot=true;at++;continue;}
		if(*at<'0'||*at>'9')return 0;
		if(!dot){if(whole>UINT64_MAX/10)return 0;whole=whole*10+(uint64_t)(*at-'0');}
		else if(scale<1000000000ULL){fraction=fraction*10+(uint64_t)(*at-'0');scale*=10;}
		at++;
	}
	if(whole>UINT64_MAX/1000000000ULL)return 0;
	*ok=true;
	return whole*1000000000ULL+fraction*(1000000000ULL/scale);
}

static uint64_t now_ns(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static void sleep_ns(uint64_t ns){
	struct timespec request={.tv_sec=(time_t)(ns/1000000000ULL),.tv_nsec=(int64_t)(ns%1000000000ULL)};
	(void)nanosleep(&request,NULL);
}

typedef struct ping_probe{
	uint64_t sent_at;
	uint16_t sequence;
	bool active;
}ping_probe;

#define PING_MAX_PENDING 64

static ping_probe *ping_probe_free(ping_probe probes[PING_MAX_PENDING]){
	for(size_t i=0;i<PING_MAX_PENDING;i++)if(!probes[i].active)return &probes[i];
	return NULL;
}

static ping_probe *ping_probe_find(
	ping_probe probes[PING_MAX_PENDING],uint16_t sequence
){
	for(size_t i=0;i<PING_MAX_PENDING;i++)
		if(probes[i].active&&probes[i].sequence==sequence)return &probes[i];
	return NULL;
}

static bool ping_reply_valid(
	const uint8_t *packet,size_t length,uint32_t destination,
	uint16_t identifier,struct iphdr **ip_out,struct icmphdr **icmp_out,
	size_t *icmp_length_out
){
	struct iphdr *ip;
	struct icmphdr *icmp;
	size_t header_length,total,icmp_length;
	if(length<sizeof(*ip))return false;
	ip=(struct iphdr*)packet;
	if(ip->version!=IPVERSION||ip->ihl<5)return false;
	header_length=(size_t)ip->ihl*4;
	if(header_length>length||header_length>UINT16_MAX)return false;
	total=ntohs(ip->tot_len);
	if(total<header_length+sizeof(*icmp)||total>length||
	   ip->protocol!=IPPROTO_ICMP||ip->saddr!=destination||
	   ping_checksum(ip,header_length)!=0)return false;
	icmp=(struct icmphdr*)(packet+header_length);
	icmp_length=total-header_length;
	if(icmp->type!=ICMP_ECHOREPLY||icmp->code!=0||
	   ntohs(icmp->un.echo.id)!=identifier||
	   ping_checksum(icmp,icmp_length)!=0)return false;
	*ip_out=ip,*icmp_out=icmp,*icmp_length_out=icmp_length;
	return true;
}

int ping_main(int argc,char **argv){
	static const struct option options[]={
		{"ipv4",no_argument,NULL,'4'},{"count",required_argument,NULL,'c'},
		{"interval",required_argument,NULL,'i'},{"interface",required_argument,NULL,'I'},
		{"numeric",no_argument,NULL,'n'},{"quiet",no_argument,NULL,'q'},
		{"size",required_argument,NULL,'s'},{"ttl",required_argument,NULL,'t'},
		{"timeout",required_argument,NULL,'W'},{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char *interface=NULL,*destination_text;
	uint32_t destination,count=0,size=56,ttl=IPDEFTTL;
	uint64_t interval=1000000000ULL,timeout=10000000000ULL;
	bool quiet=false,numeric=false,ok;
	int option,fd,status=0,received=0,sent=0;
	uint8_t *receive_buffer=NULL;
	uint16_t identifier=(uint16_t)getpid();
	char address_text[INET_ADDRSTRLEN];
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"4c:i:I:nqs:t:W:h",options,NULL))!=-1){
		switch(option){
		case '4':break;
		case 'c':if(!net_parse_u32(optarg,&count,10)||!count){net_error("invalid count");return 2;}break;
		case 'i':interval=parse_duration_ns(optarg,&ok);if(!ok){net_error("invalid interval");return 2;}break;
		case 'I':interface=optarg;break;
		case 'n':numeric=true;break;
		case 'q':quiet=true;break;
		case 's':if(!net_parse_u32(optarg,&size,10)||
			size>UINT16_MAX-sizeof(struct iphdr)-sizeof(struct icmphdr)){
			net_error("invalid payload size");return 2;
		}break;
		case 't':if(!net_parse_u32(optarg,&ttl,10)||ttl<1||ttl>255){net_error("invalid ttl");return 2;}break;
		case 'W':timeout=parse_duration_ns(optarg,&ok);if(!ok||!timeout){net_error("invalid timeout");return 2;}break;
		case 'h':ping_help();return 0;
		default:ping_help();return 2;
		}
	}
	if(optind>=argc){net_error("missing destination");return 2;}
	destination_text=argv[optind++];
	if(optind<argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
	if(net_parse_ipv4(destination_text,&destination)<0){net_error("%s: name lookup is unavailable",destination_text);return 2;}
	if(!net_ipv4(destination,address_text,sizeof(address_text)))strlcpy(address_text,destination_text,sizeof(address_text));
	if(!quiet)printf("PING %s (%s) %u bytes of data.\n",destination_text,address_text,size);
	(void)numeric;
	fd=socket(AF_INET,SOCK_RAW|SOCK_NONBLOCK,IPPROTO_ICMP);
	if(fd<0){net_perror("socket");return 1;}
	receive_buffer=malloc(65536);
	if(!receive_buffer){net_perror("malloc");close(fd);return 1;}
	if(interface&&setsockopt(fd,SOL_SOCKET,SO_BINDTODEVICE,interface,(socklen_t)(strlen(interface)+1))<0){net_perror(interface);free(receive_buffer);close(fd);return 1;}
	if(setsockopt(fd,SOL_IP,IP_TTL,&ttl,sizeof(ttl))<0){
		net_perror("IP_TTL");free(receive_buffer);close(fd);return 1;
	}
	{
		ping_probe probes[PING_MAX_PENDING]={0};
		struct sockaddr_in target={
			.sin_family=AF_INET,.sin_addr={.s_addr=destination},
		};
		size_t packet_length=sizeof(struct icmphdr)+(size_t)size;
		uint8_t *packet=calloc(1,packet_length);
		uint64_t next_send=now_ns();
		uint32_t sequence=0,pending=0;
		if(!packet){net_perror("calloc");status=1;goto done;}
		while(!count||sequence<count||pending){
			uint64_t current=now_ns();
			ping_probe *probe=ping_probe_free(probes);
			if((!count||sequence<count)&&probe&&current>=next_send){
				struct icmphdr *icmp=(struct icmphdr*)packet;
				memzero(packet,packet_length);
				icmp->type=ICMP_ECHO;
				icmp->un.echo.id=htons(identifier);
				icmp->un.echo.sequence=htons((uint16_t)sequence);
				for(size_t i=sizeof(*icmp);i<packet_length;i++)
					packet[i]=(uint8_t)(i+sequence);
				icmp->checksum=ping_checksum(packet,packet_length);
				if(sendto(fd,packet,packet_length,MSG_DONTWAIT,
					(const struct sockaddr*)&target,sizeof(target))<0){
					if(errno!=EAGAIN&&errno!=EINTR){
						net_perror("sendto");status=1;break;
					}
					next_send=current+1000000ULL;
				}else{
					probe->active=true;
					probe->sequence=(uint16_t)sequence;
					probe->sent_at=current;
					pending++,sent++,sequence++;
					next_send=current+interval;
				}
			}
			for(;;){
				struct sockaddr_in source={0};
				socklen_t source_length=sizeof(source);
				struct iphdr *ip;
				struct icmphdr *reply;
				size_t icmp_length;
				ssize_t length=recvfrom(
					fd,receive_buffer,65536,MSG_DONTWAIT,
					(struct sockaddr*)&source,&source_length
				);
				if(length<0){
					if(errno!=EAGAIN&&errno!=EINTR){
						net_perror("recvfrom");status=1;
					}
					break;
				}
				current=now_ns();
				if(!ping_reply_valid(
					receive_buffer,(size_t)length,destination,identifier,
					&ip,&reply,&icmp_length
				))continue;
				probe=ping_probe_find(probes,ntohs(reply->un.echo.sequence));
				if(!probe)continue;
				if(!quiet){
					double elapsed=(double)(current-probe->sent_at)/1000000.0;
					printf("%zu bytes from %s: icmp_seq=%u ttl=%u time=%.3f ms\n",
						icmp_length,net_ipv4(source.sin_addr.s_addr,address_text,
						sizeof(address_text)),probe->sequence,ip->ttl,elapsed);
				}
				probe->active=false,pending--,received++;
			}
			current=now_ns();
			for(size_t i=0;i<PING_MAX_PENDING;i++){
				if(!probes[i].active||current-probes[i].sent_at<timeout)continue;
				if(!quiet)printf("Request timeout for icmp_seq %u\n",probes[i].sequence);
				probes[i].active=false,pending--;
			}
			if(status)break;
			if(count&&sequence>=count&&!pending)break;
			sleep_ns(1000000ULL);
		}
		free(packet);
	}
	done:
	if(!quiet)printf("--- %s ping statistics ---\n",address_text);
	printf("%u packets transmitted, %u packets received, %u%% packet loss\n",sent,received,sent?(unsigned)((sent-received)*100/sent):100);
	free(receive_buffer);
	close(fd);
	return status||(sent!=received);
}
