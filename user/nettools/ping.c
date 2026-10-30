/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<netdb.h>
#include<netinet/icmp6.h>
#include<time.h>

static void ping_help(void){
	puts("Usage: ping [OPTION...] DESTINATION\n\n"
	     "Send ICMP echo requests.\n\n"
	     "  -4, --ipv4             use IPv4\n"
	     "  -6, --ipv6             use IPv6\n"
	     "  -c, --count N          stop after N requests\n"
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

static bool ping6_reply_valid(
	const uint8_t *packet,size_t length,const struct sockaddr_storage *source,
	const struct sockaddr_storage *destination,uint16_t identifier,
	struct icmp6_hdr **icmp_out
){
	const struct sockaddr_in6 *from=(const struct sockaddr_in6*)source;
	const struct sockaddr_in6 *to=(const struct sockaddr_in6*)destination;
	struct icmp6_hdr *icmp;
	if(length<sizeof(*icmp)||source->ss_family!=AF_INET6||
	   destination->ss_family!=AF_INET6||
	   memcmp(&from->sin6_addr,&to->sin6_addr,sizeof(from->sin6_addr)))return false;
	icmp=(struct icmp6_hdr*)packet;
	if(icmp->icmp6_type!=ICMP6_ECHO_REPLY||icmp->icmp6_code!=0||
	   ntohs(icmp->icmp6_id)!=identifier)return false;
	*icmp_out=icmp;
	return true;
}

static int ping_resolve(
	const char *name,int requested_family,struct sockaddr_storage *address,
	socklen_t *address_length,char *numeric,size_t numeric_length
){
	struct addrinfo hints={
		.ai_family=requested_family,.ai_socktype=SOCK_RAW,
	};
	struct addrinfo *results=NULL,*selected=NULL;
	int error=getaddrinfo(name,NULL,&hints,&results);
	if(error){
		net_error("%s: %s",name,gai_strerror(error));
		return -1;
	}
	for(struct addrinfo *at=results;at;at=at->ai_next){
		if(at->ai_family==AF_INET||at->ai_family==AF_INET6){selected=at;break;}
	}
	if(!selected||selected->ai_addrlen>sizeof(*address)){
		freeaddrinfo(results);
		net_error("%s: no usable address",name);
		return -1;
	}
	memzero(address,sizeof(*address));
	memcpy(address,selected->ai_addr,selected->ai_addrlen);
	*address_length=selected->ai_addrlen;
	if(!inet_ntop(
		selected->ai_family,
		selected->ai_family==AF_INET?
			(const void*)&((const struct sockaddr_in*)selected->ai_addr)->sin_addr:
			(const void*)&((const struct sockaddr_in6*)selected->ai_addr)->sin6_addr,
		numeric,(socklen_t)numeric_length
	)){
		freeaddrinfo(results);
		net_perror(name);
		return -1;
	}
	freeaddrinfo(results);
	return 0;
}

static ssize_t ping_receive(
	int fd,int family,uint8_t *buffer,size_t capacity,
	struct sockaddr_storage *source,int *hop_limit
){
	struct iovec vector={.iov_base=buffer,.iov_len=capacity};
	unsigned char control[CMSG_SPACE(sizeof(int))];
	struct msghdr message={
		.msg_name=source,.msg_namelen=sizeof(*source),
		.msg_iov=&vector,.msg_iovlen=1,
	};
	ssize_t length;
	memzero(source,sizeof(*source));
	*hop_limit=-1;
	if(family==AF_INET){
		socklen_t source_length=sizeof(*source);
		return recvfrom(fd,buffer,capacity,MSG_DONTWAIT,
			(struct sockaddr*)source,&source_length);
	}
	message.msg_control=control;
	message.msg_controllen=sizeof(control);
	length=recvmsg(fd,&message,MSG_DONTWAIT);
	if(length<0)return length;
	for(struct cmsghdr *header=CMSG_FIRSTHDR(&message);header;
	    header=CMSG_NXTHDR(&message,header)){
		if(header->cmsg_level==SOL_IPV6&&header->cmsg_type==IPV6_HOPLIMIT&&
		   header->cmsg_len>=CMSG_LEN(sizeof(int))){
			memcpy(hop_limit,CMSG_DATA(header),sizeof(*hop_limit));
			break;
		}
	}
	return length;
}

int ping_main(int argc,char **argv){
	static const struct option options[]={
		{"ipv4",no_argument,NULL,'4'},{"ipv6",no_argument,NULL,'6'},
		{"count",required_argument,NULL,'c'},
		{"interval",required_argument,NULL,'i'},{"interface",required_argument,NULL,'I'},
		{"numeric",no_argument,NULL,'n'},{"quiet",no_argument,NULL,'q'},
		{"size",required_argument,NULL,'s'},{"ttl",required_argument,NULL,'t'},
		{"timeout",required_argument,NULL,'W'},{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char *interface=NULL,*destination_text;
	struct sockaddr_storage destination;
	socklen_t destination_length=0;
	uint32_t count=0,size=56,ttl=IPDEFTTL;
	uint64_t interval=1000000000ULL,timeout=10000000000ULL;
	bool quiet=false,numeric=false,ok;
	int option,fd,status=0,received=0,sent=0;
	int requested_family=AF_UNSPEC,family,protocol;
	uint8_t *receive_buffer=NULL;
	uint16_t identifier=(uint16_t)getpid();
	char address_text[INET6_ADDRSTRLEN];
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"46c:i:I:nqs:t:W:h",options,NULL))!=-1){
		switch(option){
		case '4':requested_family=AF_INET;break;
		case '6':requested_family=AF_INET6;break;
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
	if(ping_resolve(destination_text,requested_family,&destination,
		&destination_length,address_text,sizeof(address_text))<0)return 2;
	family=destination.ss_family;
	protocol=family==AF_INET?IPPROTO_ICMP:IPPROTO_ICMPV6;
	if(!quiet)printf("PING %s (%s) %u bytes of data.\n",destination_text,address_text,size);
	(void)numeric;
	fd=socket(family,SOCK_RAW|SOCK_NONBLOCK,protocol);
	if(fd<0){net_perror("socket");return 2;}
	receive_buffer=malloc(65536);
	if(!receive_buffer){net_perror("malloc");close(fd);return 2;}
	if(interface&&setsockopt(fd,SOL_SOCKET,SO_BINDTODEVICE,interface,(socklen_t)(strlen(interface)+1))<0){net_perror(interface);free(receive_buffer);close(fd);return 2;}
	if(setsockopt(fd,family==AF_INET?SOL_IP:SOL_IPV6,
		family==AF_INET?IP_TTL:IPV6_UNICAST_HOPS,&ttl,sizeof(ttl))<0){
		net_perror(family==AF_INET?"IP_TTL":"IPV6_UNICAST_HOPS");
		free(receive_buffer);close(fd);return 2;
	}
	if(family==AF_INET6){
		int enabled=1;
		if(setsockopt(fd,SOL_IPV6,IPV6_RECVHOPLIMIT,&enabled,sizeof(enabled))<0){
			net_perror("IPV6_RECVHOPLIMIT");
			free(receive_buffer);close(fd);return 2;
		}
	}
	{
		ping_probe probes[PING_MAX_PENDING]={0};
		size_t header_length=family==AF_INET?
			sizeof(struct icmphdr):sizeof(struct icmp6_hdr);
		size_t packet_length=header_length+(size_t)size;
		uint8_t *packet=calloc(1,packet_length);
		uint64_t next_send=now_ns();
		uint32_t sequence=0,pending=0;
		if(!packet){net_perror("calloc");status=2;goto done;}
		while(!count||sequence<count||pending){
			uint64_t current=now_ns();
			ping_probe *probe=ping_probe_free(probes);
			if((!count||sequence<count)&&probe&&current>=next_send){
				memzero(packet,packet_length);
				if(family==AF_INET){
					struct icmphdr *icmp=(struct icmphdr*)packet;
					icmp->type=ICMP_ECHO;
					icmp->un.echo.id=htons(identifier);
					icmp->un.echo.sequence=htons((uint16_t)sequence);
				}else{
					struct icmp6_hdr *icmp=(struct icmp6_hdr*)packet;
					icmp->icmp6_type=ICMP6_ECHO_REQUEST;
					icmp->icmp6_id=htons(identifier);
					icmp->icmp6_seq=htons((uint16_t)sequence);
				}
				for(size_t i=header_length;i<packet_length;i++)
					packet[i]=(uint8_t)(i+sequence);
				if(family==AF_INET)
					((struct icmphdr*)packet)->checksum=
						ping_checksum(packet,packet_length);
				if(sendto(fd,packet,packet_length,MSG_DONTWAIT,
					(const struct sockaddr*)&destination,destination_length)<0){
					if(errno!=EAGAIN&&errno!=EINTR){
						net_perror("sendto");status=2;break;
					}
					next_send=current+1000000ULL;
				}else{
					probe->active=true;
					probe->sequence=(uint16_t)sequence;
					probe->sent_at=now_ns();
					pending++,sent++,sequence++;
					next_send=probe->sent_at+interval;
				}
			}
			for(;;){
				struct sockaddr_storage source;
				struct iphdr *ip;
				struct icmphdr *reply;
				struct icmp6_hdr *reply6;
				size_t icmp_length;
				uint16_t reply_sequence;
				int hop_limit=-1;
				ssize_t length=ping_receive(
					fd,family,receive_buffer,65536,&source,&hop_limit
				);
				if(length<0){
					if(errno!=EAGAIN&&errno!=EINTR){
						net_perror("recvfrom");status=2;
					}
					break;
				}
				current=now_ns();
				if(family==AF_INET){
					uint32_t destination4=
						((struct sockaddr_in*)&destination)->sin_addr.s_addr;
					if(!ping_reply_valid(
						receive_buffer,(size_t)length,destination4,identifier,
						&ip,&reply,&icmp_length
					))continue;
					reply_sequence=ntohs(reply->un.echo.sequence);
					hop_limit=ip->ttl;
				}else{
					if(!ping6_reply_valid(
						receive_buffer,(size_t)length,&source,&destination,
						identifier,&reply6
					))continue;
					reply_sequence=ntohs(reply6->icmp6_seq);
					icmp_length=(size_t)length;
				}
				probe=ping_probe_find(probes,reply_sequence);
				if(!probe)continue;
				if(!quiet){
					char source_text[INET6_ADDRSTRLEN];
					const void *source_address=family==AF_INET?
						(const void*)&((struct sockaddr_in*)&source)->sin_addr:
						(const void*)&((struct sockaddr_in6*)&source)->sin6_addr;
					double elapsed=(double)(current-probe->sent_at)/1000000.0;
					printf("%zu bytes from %s: icmp_seq=%u ttl=%u time=%.3f ms\n",
						icmp_length,inet_ntop(family,source_address,source_text,
							sizeof(source_text))?:"?",probe->sequence,
						(unsigned)(hop_limit<0?0:hop_limit),elapsed);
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
	if(status)return status;
	return received?0:1;
}
