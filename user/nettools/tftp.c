/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<netdb.h>
#include<poll.h>
#include<time.h>

#define TFTP_PORT_DEFAULT 69U
#define TFTP_BLOCK_DEFAULT 512U
#define TFTP_BLOCK_MIN 8U
#define TFTP_BLOCK_MAX 65464U
#define TFTP_PACKET_MAX 65507U
#define TFTP_TIMEOUT_DEFAULT_MS 1000U
#define TFTP_RETRIES_DEFAULT 5U

enum tftp_opcode{
	TFTP_RRQ=1,
	TFTP_WRQ=2,
	TFTP_DATA=3,
	TFTP_ACK=4,
	TFTP_ERROR=5,
	TFTP_OACK=6,
};

typedef struct tftp_peer{
	struct sockaddr_storage address;
	socklen_t address_length;
	bool transfer_port_known;
}tftp_peer;

static void tftp_help(void){
	puts("Usage: tftp [OPTION...] HOST [PORT]\n\n"
	     "Transfer a file from or to a TFTP server.\n\n"
	     "  -4, --ipv4              use IPv4 only\n"
	     "  -6, --ipv6              use IPv6 only\n"
	     "  -g, --get               receive a file\n"
	     "  -p, --put               send a file\n"
	     "  -l, --local-file FILE   use local FILE ('-' for standard I/O)\n"
	     "  -r, --remote-file FILE  use remote FILE\n"
	     "  -P, --port PORT         use server PORT (default 69)\n"
	     "  -b, --blocksize BYTES   request blocks of 8..65464 bytes\n"
	     "  -t, --timeout SEC       wait SEC for each reply (default 1)\n"
	     "  -R, --retries N         retransmit up to N times (default 5)\n"
	     "  -m, --mode MODE         accept binary/octet mode for compatibility\n"
	     "  -c, --command CMD FILE  run get or put for FILE\n"
	     "  -h, --help              display this help and exit\n\n"
	     "Options may appear before or after HOST; -- ends option parsing.");
}

static uint16_t tftp_get_u16(const uint8_t*buffer){
	return (uint16_t)(((uint16_t)buffer[0]<<8)|buffer[1]);
}

static void tftp_put_u16(uint8_t*buffer,uint16_t value){
	buffer[0]=(uint8_t)(value>>8);
	buffer[1]=(uint8_t)value;
}

static uint64_t tftp_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000ULL+(uint64_t)now.tv_nsec/1000000ULL;
}

static int tftp_parse_duration(const char*text,uint32_t*milliseconds){
	uint64_t whole=0,fraction=0,scale=1;
	bool dot=false,digit=false;
	if(!text||!*text)return -1;
	for(const char*at=text;*at;at++){
		if(*at=='.'){
			if(dot)return -1;
			dot=true;
			continue;
		}
		if(!isdigit((unsigned char)*at))return -1;
		digit=true;
		if(!dot){
			if(whole>(uint64_t)INT_MAX/1000ULL)return -1;
			whole=whole*10ULL+(uint64_t)(*at-'0');
		}else if(scale<1000){
			fraction=fraction*10ULL+(uint64_t)(*at-'0');
			scale*=10ULL;
		}
	}
	if(!digit||whole>(uint64_t)INT_MAX/1000ULL)return -1;
	fraction*=1000ULL/scale;
	whole=whole*1000ULL+fraction;
	if(!whole||whole>INT_MAX)return -1;
	*milliseconds=(uint32_t)whole;
	return 0;
}

static int tftp_parse_port(const char*text,uint16_t*port){
	uint32_t value;
	if(!net_parse_u32(text,&value,10)||!value||value>UINT16_MAX)return -1;
	*port=(uint16_t)value;
	return 0;
}

static int tftp_resolve(
	const char*name,uint16_t port,int family,tftp_peer*peer
){
	struct addrinfo hints={
		.ai_family=family,
		.ai_socktype=SOCK_DGRAM,
		.ai_protocol=IPPROTO_UDP,
	},*results=NULL;
	char service[8];
	int error;
	snprintf(service,sizeof(service),"%u",(unsigned)port);
	error=getaddrinfo(name,service,&hints,&results);
	if(error)return error;
	for(struct addrinfo*entry=results;entry;entry=entry->ai_next){
		if((entry->ai_family!=AF_INET&&entry->ai_family!=AF_INET6)||
		   entry->ai_addrlen>sizeof(peer->address)||!entry->ai_addr)continue;
		memzero(peer,sizeof(*peer));
		memcpy(&peer->address,entry->ai_addr,entry->ai_addrlen);
		peer->address_length=entry->ai_addrlen;
		freeaddrinfo(results);
		return 0;
	}
	freeaddrinfo(results);
	return EAI_NONAME;
}

static in_port_t tftp_address_port(const struct sockaddr_storage*address){
	if(address->ss_family==AF_INET)
		return ((const struct sockaddr_in*)address)->sin_port;
	return ((const struct sockaddr_in6*)address)->sin6_port;
}

static void tftp_address_set_port(
	struct sockaddr_storage*address,in_port_t port
){
	if(address->ss_family==AF_INET)
		((struct sockaddr_in*)address)->sin_port=port;
	else ((struct sockaddr_in6*)address)->sin6_port=port;
}

static bool tftp_address_equal(
	const struct sockaddr_storage*left,const struct sockaddr_storage*right
){
	if(left->ss_family!=right->ss_family)return false;
	if(left->ss_family==AF_INET)return !memcmp(
		&((const struct sockaddr_in*)left)->sin_addr,
		&((const struct sockaddr_in*)right)->sin_addr,sizeof(struct in_addr)
	);
	if(left->ss_family==AF_INET6){
		const struct sockaddr_in6*left6=(const struct sockaddr_in6*)left;
		const struct sockaddr_in6*right6=(const struct sockaddr_in6*)right;
		return !memcmp(&left6->sin6_addr,&right6->sin6_addr,
			sizeof(struct in6_addr))&&
			left6->sin6_scope_id==right6->sin6_scope_id;
	}
	return false;
}

static int tftp_wait(int fd,short events,uint64_t deadline){
	for(;;){
		struct pollfd ready={.fd=fd,.events=events};
		uint64_t now=tftp_now_ms(),remaining;
		int timeout,result;
		if(now>=deadline)return 0;
		remaining=deadline-now;
		timeout=remaining>(uint64_t)INT_MAX?INT_MAX:(int)remaining;
		if(!timeout)timeout=1;
		result=poll(&ready,1,timeout);
		if(result<0&&errno==EINTR)continue;
		if(result<=0)return result;
		if(ready.revents&POLLNVAL){errno=EBADF;return -1;}
		if(ready.revents&(events|POLLERR|POLLHUP))return 1;
	}
}

static int tftp_send_packet(
	int fd,const tftp_peer*peer,const void*packet,size_t length,
	uint32_t timeout_ms
){
	uint64_t deadline=tftp_now_ms()+(uint64_t)timeout_ms;
	for(;;){
		ssize_t sent=sendto(
			fd,packet,length,MSG_DONTWAIT,
			(const struct sockaddr*)&peer->address,peer->address_length
		);
		if(sent==(ssize_t)length)return 0;
		if(sent>=0){errno=EIO;return -1;}
		if(errno==EINTR)continue;
		if(errno!=EAGAIN)return -1;
		{
			int ready=tftp_wait(fd,POLLOUT,deadline);
			if(ready>0)continue;
			if(!ready)errno=ETIMEDOUT;
			return -1;
		}
	}
}

static bool tftp_source_valid(
	const tftp_peer*peer,const struct sockaddr_storage*source
){
	if(!tftp_address_equal(source,&peer->address))return false;
	return !peer->transfer_port_known||
		tftp_address_port(source)==tftp_address_port(&peer->address);
}

static void tftp_report_error(const uint8_t*packet,size_t length){
	static const char*const messages[]={
		"unspecified error","file not found","access violation","disk full",
		"illegal operation","unknown transfer ID","file already exists",
		"no such user","option negotiation failed",
	};
	uint16_t code=length>=4?tftp_get_u16(packet+2):0;
	char message[256];
	size_t used=0;
	if(length>4){
		while(used<length-4&&used+1<sizeof(message)&&packet[4+used]){
			unsigned char ch=packet[4+used];
			message[used++]=isprint(ch)?(char)ch:'?';
		}
	}
	if(!used&&code<NET_ARRAY_SIZE(messages)){
		strlcpy(message,messages[code],sizeof(message));
		used=strlen(message);
	}
	message[used]=0;
	net_error("server error %u: %s",code,used?message:"unknown error");
}

static int tftp_send_error(
	int fd,const tftp_peer*peer,uint16_t code,const char*message,
	uint32_t timeout_ms
){
	uint8_t packet[260];
	size_t length=strlen(message);
	if(length>sizeof(packet)-5)length=sizeof(packet)-5;
	tftp_put_u16(packet,TFTP_ERROR);
	tftp_put_u16(packet+2,code);
	memcpy(packet+4,message,length);
	packet[4+length]=0;
	return tftp_send_packet(fd,peer,packet,length+5,timeout_ms);
}

/*
 * Send one protocol packet and wait for the matching block reply.  A return
 * value of 2 denotes OACK, 1 the requested DATA/ACK, 0 a timeout, and -2 a
 * server ERROR.  Invalid or unrelated datagrams do not consume a retry.
 */
static int tftp_exchange(
	int fd,tftp_peer*peer,const uint8_t*send_buffer,size_t send_length,
	uint16_t reply_opcode,uint16_t reply_block,bool allow_oack,
	uint8_t*receive_buffer,size_t receive_capacity,size_t*receive_length,
	uint32_t timeout_ms,uint32_t retries
){
	for(uint32_t attempt=0;attempt<=retries;attempt++){
		uint64_t deadline;
		if(tftp_send_packet(fd,peer,send_buffer,send_length,timeout_ms)<0)return -1;
		deadline=tftp_now_ms()+(uint64_t)timeout_ms;
		for(;;){
			struct sockaddr_storage source={0};
			socklen_t source_length=sizeof(source);
			ssize_t length;
			uint16_t opcode,block=0;
			int ready=tftp_wait(fd,POLLIN,deadline);
			if(ready<0)return -1;
			if(!ready)break;
			length=recvfrom(
				fd,receive_buffer,receive_capacity,MSG_DONTWAIT,
				(struct sockaddr*)&source,&source_length
			);
			if(length<0){
				if(errno==EINTR||errno==EAGAIN)continue;
				return -1;
			}
			if(length<2||source_length<(source.ss_family==AF_INET?
			   sizeof(struct sockaddr_in):sizeof(struct sockaddr_in6))||
			   !tftp_source_valid(peer,&source))continue;
			opcode=tftp_get_u16(receive_buffer);
			if(length>=4)block=tftp_get_u16(receive_buffer+2);
			if(opcode==TFTP_ERROR&&length>=4){
				if(!peer->transfer_port_known){
					tftp_address_set_port(&peer->address,tftp_address_port(&source));
					peer->transfer_port_known=true;
				}
				tftp_report_error(receive_buffer,(size_t)length);
				return -2;
			}
			if(allow_oack&&opcode==TFTP_OACK&&length>2){
				if(!peer->transfer_port_known){
					tftp_address_set_port(&peer->address,tftp_address_port(&source));
					peer->transfer_port_known=true;
				}
				*receive_length=(size_t)length;
				return 2;
			}
			if(opcode==reply_opcode&&length>=4&&block==reply_block){
				if(!peer->transfer_port_known){
					tftp_address_set_port(&peer->address,tftp_address_port(&source));
					peer->transfer_port_known=true;
				}
				*receive_length=(size_t)length;
				return 1;
			}
			if(opcode==TFTP_OACK&&!allow_oack&&peer->transfer_port_known){
				if(tftp_send_packet(
					fd,peer,send_buffer,send_length,timeout_ms
				)<0)return -1;
				continue;
			}
			if(reply_opcode==TFTP_DATA&&opcode==TFTP_DATA&&length>=4&&
			   block==(uint16_t)(reply_block-1)&&peer->transfer_port_known){
				if(tftp_send_packet(
					fd,peer,send_buffer,send_length,timeout_ms
				)<0)return -1;
			}
		}
	}
	errno=ETIMEDOUT;
	return 0;
}

static int tftp_parse_oack(
	const uint8_t*packet,size_t length,uint32_t requested,uint32_t*negotiated
){
	size_t at=2;
	bool found=false;
	while(at<length){
		const uint8_t*name,*value;
		size_t name_length=0,value_length=0;
		char number[16];
		uint32_t parsed;
		name=packet+at;
		while(at<length&&packet[at])at++,name_length++;
		if(!name_length||at>=length)return -1;
		at++;
		value=packet+at;
		while(at<length&&packet[at])at++,value_length++;
		if(!value_length||at>=length)return -1;
		at++;
		if(name_length!=7||strncasecmp((const char*)name,"blksize",7))return -1;
		if(found||value_length>=sizeof(number))return -1;
		memcpy(number,value,value_length);
		number[value_length]=0;
		if(!net_parse_u32(number,&parsed,10)||parsed<TFTP_BLOCK_MIN||
		   parsed>TFTP_BLOCK_MAX||parsed>requested)return -1;
		*negotiated=parsed;
		found=true;
	}
	return found?0:-1;
}

static ssize_t tftp_read_block(int fd,uint8_t*buffer,size_t capacity){
	size_t used=0;
	while(used<capacity){
		ssize_t length=read(fd,buffer+used,capacity-used);
		if(length<0&&errno==EINTR)continue;
		if(length<0)return -1;
		if(!length)break;
		used+=(size_t)length;
	}
	return (ssize_t)used;
}

static int tftp_write_all(int fd,const uint8_t*buffer,size_t length){
	while(length){
		ssize_t written=write(fd,buffer,length);
		if(written<0&&errno==EINTR)continue;
		if(written<=0){if(!written)errno=EIO;return -1;}
		buffer+=(size_t)written;
		length-=(size_t)written;
	}
	return 0;
}

static int tftp_make_request(
	uint8_t**packet,size_t*packet_length,uint16_t opcode,
	const char*remote_file,bool request_blocksize,uint32_t blocksize
){
	char number[16];
	size_t remote_length=strlen(remote_file),length;
	int number_length=0;
	uint8_t*buffer,*at;
	if(!remote_length||remote_length>TFTP_PACKET_MAX-9){
		errno=ENAMETOOLONG;
		return -1;
	}
	length=2+remote_length+1+6;
	if(request_blocksize){
		number_length=(int)snprintf(number,sizeof(number),"%u",blocksize);
		if(number_length<=0)return -1;
		length+=8+(size_t)number_length+1;
	}
	if(length>TFTP_PACKET_MAX){errno=ENAMETOOLONG;return -1;}
	buffer=malloc(length);
	if(!buffer)return -1;
	tftp_put_u16(buffer,opcode);
	at=buffer+2;
	memcpy(at,remote_file,remote_length+1);
	at+=remote_length+1;
	memcpy(at,"octet",6);
	at+=6;
	if(request_blocksize){
		memcpy(at,"blksize",8);
		at+=8;
		memcpy(at,number,(size_t)number_length+1);
		at+=(size_t)number_length+1;
	}
	*packet=buffer;
	*packet_length=(size_t)(at-buffer);
	return 0;
}

static int tftp_download(
	int fd,tftp_peer*peer,int local_fd,const char*remote_file,
	bool request_blocksize,uint32_t requested,uint32_t timeout_ms,
	uint32_t retries
){
	size_t capacity=(requested>TFTP_BLOCK_DEFAULT?requested:TFTP_BLOCK_DEFAULT)+5;
	uint8_t*request=NULL,*receive_buffer=NULL;
	size_t request_length=0,receive_length=0;
	uint8_t acknowledge[4];
	const uint8_t*send_buffer;
	size_t send_length;
	uint32_t blocksize=TFTP_BLOCK_DEFAULT;
	uint16_t expected=1;
	bool allow_oack=request_blocksize;
	int status=-1;
	if(tftp_make_request(
		&request,&request_length,TFTP_RRQ,remote_file,
		request_blocksize,requested
	)<0)return -1;
	receive_buffer=malloc(capacity);
	if(!receive_buffer)goto done;
	send_buffer=request;
	send_length=request_length;
	for(;;){
		int result=tftp_exchange(
			fd,peer,send_buffer,send_length,TFTP_DATA,expected,allow_oack,
			receive_buffer,capacity,&receive_length,timeout_ms,retries
		);
		if(result==-2){status=1;goto done;}
		if(result<0)goto done;
		if(!result){net_error("transfer timed out");status=1;goto done;}
		if(result==2){
			if(tftp_parse_oack(
				receive_buffer,receive_length,requested,&blocksize
			)<0){
				(void)tftp_send_error(
					fd,peer,8,"invalid option acknowledgement",timeout_ms
				);
				net_error("invalid option acknowledgement");
				status=1;
				goto done;
			}
			tftp_put_u16(acknowledge,TFTP_ACK);
			tftp_put_u16(acknowledge+2,0);
			send_buffer=acknowledge;
			send_length=sizeof(acknowledge);
			allow_oack=false;
			continue;
		}
		if(request_blocksize&&send_buffer==request)blocksize=TFTP_BLOCK_DEFAULT;
		allow_oack=false;
		if(receive_length<4||receive_length-4>blocksize){
			(void)tftp_send_error(fd,peer,4,"invalid data block",timeout_ms);
			net_error("server sent an invalid data block");
			status=1;
			goto done;
		}
		if(tftp_write_all(local_fd,receive_buffer+4,receive_length-4)<0){
			(void)tftp_send_error(fd,peer,3,"local write failed",timeout_ms);
			net_perror("write");
			status=1;
			goto done;
		}
		tftp_put_u16(acknowledge,TFTP_ACK);
		tftp_put_u16(acknowledge+2,expected);
		send_buffer=acknowledge;
		send_length=sizeof(acknowledge);
		expected++;
		if(receive_length-4<blocksize){
			if(tftp_send_packet(
				fd,peer,acknowledge,sizeof(acknowledge),timeout_ms
			)<0)goto done;
			status=0;
			goto done;
		}
	}
	done:
	free(receive_buffer);
	free(request);
	return status;
}


static int tftp_upload(
	int fd,tftp_peer*peer,int local_fd,const char*remote_file,
	bool request_blocksize,uint32_t requested,uint32_t timeout_ms,
	uint32_t retries
){
	size_t capacity=(requested>TFTP_BLOCK_DEFAULT?requested:TFTP_BLOCK_DEFAULT)+5;
	uint8_t*request=NULL,*packet=NULL,*receive_buffer=NULL;
	size_t request_length=0,send_length,receive_length=0;
	const uint8_t*send_buffer;
	uint32_t blocksize=TFTP_BLOCK_DEFAULT;
	uint16_t block=0;
	bool allow_oack=request_blocksize,final_block=false;
	int status=-1;
	if(tftp_make_request(
		&request,&request_length,TFTP_WRQ,remote_file,
		request_blocksize,requested
	)<0)return -1;
	packet=malloc(capacity);
	receive_buffer=malloc(capacity);
	if(!packet||!receive_buffer)goto done;
	send_buffer=request;
	send_length=request_length;
	for(;;){
		int result=tftp_exchange(
			fd,peer,send_buffer,send_length,TFTP_ACK,block,allow_oack,
			receive_buffer,capacity,&receive_length,timeout_ms,retries
		);
		if(result==-2){status=1;goto done;}
		if(result<0)goto done;
		if(!result){net_error("transfer timed out");status=1;goto done;}
		if(result==2){
			if(tftp_parse_oack(
				receive_buffer,receive_length,requested,&blocksize
			)<0){
				(void)tftp_send_error(
					fd,peer,8,"invalid option acknowledgement",timeout_ms
				);
				net_error("invalid option acknowledgement");
				status=1;
				goto done;
			}
		}else if(request_blocksize&&send_buffer==request){
			blocksize=TFTP_BLOCK_DEFAULT;
		}
		allow_oack=false;
		if(send_buffer!=request&&final_block){status=0;goto done;}
		block++;
		tftp_put_u16(packet,TFTP_DATA);
		tftp_put_u16(packet+2,block);
		{
			ssize_t length=tftp_read_block(local_fd,packet+4,blocksize);
			if(length<0)goto done;
			final_block=(size_t)length<blocksize;
			send_length=(size_t)length+4;
		}
		send_buffer=packet;
	}
	done:
	free(receive_buffer);
	free(packet);
	free(request);
	return status;
}

int tftp_main(int argc,char**argv){
	static const struct option options[]={
		{"ipv4",no_argument,NULL,'4'},
		{"ipv6",no_argument,NULL,'6'},
		{"get",no_argument,NULL,'g'},
		{"put",no_argument,NULL,'p'},
		{"local-file",required_argument,NULL,'l'},
		{"remote-file",required_argument,NULL,'r'},
		{"port",required_argument,NULL,'P'},
		{"blocksize",required_argument,NULL,'b'},
		{"timeout",required_argument,NULL,'t'},
		{"retries",required_argument,NULL,'R'},
		{"mode",required_argument,NULL,'m'},
		{"command",required_argument,NULL,'c'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*local_file=NULL,*remote_file=NULL,*host,*port_option=NULL;
	uint32_t blocksize=TFTP_BLOCK_DEFAULT,timeout_ms=TFTP_TIMEOUT_DEFAULT_MS;
	uint32_t retries=TFTP_RETRIES_DEFAULT;
	uint16_t port=TFTP_PORT_DEFAULT;
	bool get=false,put=false,request_blocksize=false,created=false;
	bool command_mode=false;
	int option,fd=-1,local_fd=-1,status=1,family=AF_UNSPEC;
	tftp_peer peer={0};
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"46gpl:r:P:b:t:R:m:c:h",options,NULL))!=-1){
		switch(option){
		case '4':
			if(family==AF_INET6){net_error("-4 and -6 are mutually exclusive");return 2;}
			family=AF_INET;break;
		case '6':
			if(family==AF_INET){net_error("-4 and -6 are mutually exclusive");return 2;}
			family=AF_INET6;break;
		case 'g':get=true;break;
		case 'p':put=true;break;
		case 'l':local_file=optarg;break;
		case 'r':remote_file=optarg;break;
		case 'P':port_option=optarg;break;
		case 'b':
			if(!net_parse_u32(optarg,&blocksize,10)||
			   blocksize<TFTP_BLOCK_MIN||blocksize>TFTP_BLOCK_MAX){
				net_error("invalid block size '%s'",optarg);return 2;
			}
			request_blocksize=true;
			break;
		case 't':
			if(tftp_parse_duration(optarg,&timeout_ms)<0){
				net_error("invalid timeout '%s'",optarg);return 2;
			}
			break;
		case 'R':
			if(!net_parse_u32(optarg,&retries,10)||retries>1000){
				net_error("invalid retry count '%s'",optarg);return 2;
			}
			break;
		case 'm':
			if(strcasecmp(optarg,"binary")&&strcasecmp(optarg,"octet")){
				net_error("unsupported transfer mode '%s'",optarg);return 2;
			}
			break;
		case 'c':
			if(!strcmp(optarg,"get"))get=true;
			else if(!strcmp(optarg,"put"))put=true;
			else{net_error("invalid command '%s'",optarg);return 2;}
			command_mode=true;
			break;
		case 'h':tftp_help();return 0;
		default:tftp_help();return 2;
		}
	}
	if(get==put){net_error("exactly one of --get and --put is required");return 2;}
	if(optind>=argc){net_error("missing host");return 2;}
	host=argv[optind++];
	if(port_option){
		if(tftp_parse_port(port_option,&port)<0){
			net_error("invalid port '%s'",port_option);return 2;
		}
	}else if(optind<argc&&argc-optind>(command_mode&&!remote_file?1:0)){
		if(tftp_parse_port(argv[optind],&port)<0){
			net_error("invalid port '%s'",argv[optind]);return 2;
		}
		optind++;
	}
	if(command_mode&&!remote_file&&optind<argc)remote_file=argv[optind++];
	if(optind<argc){net_error("unexpected argument '%s'",argv[optind]);return 2;}
	if(remote_file){
		if(!local_file){
			const char*slash=strrchr(remote_file,'/');
			local_file=slash?slash+1:remote_file;
		}
	}else remote_file=local_file;
	if(!local_file||!*local_file||!remote_file||!*remote_file){
		net_error("both local and remote file names must be known");return 2;
	}
	{
		int resolve_error=tftp_resolve(host,port,family,&peer);
		if(resolve_error){
			net_error("%s: %s",host,gai_strerror(resolve_error));return 1;
		}
	}
	fd=socket(peer.address.ss_family,SOCK_DGRAM|SOCK_NONBLOCK,IPPROTO_UDP);
	if(fd<0){net_perror("socket");return 1;}
	if(!strcmp(local_file,"-"))local_fd=get?STDOUT_FILENO:STDIN_FILENO;
	else if(get){
		local_fd=open(local_file,O_WRONLY|O_CREAT|O_TRUNC,0666);
		created=local_fd>=0;
	}else local_fd=open(local_file,O_RDONLY);
	if(local_fd<0){net_perror(local_file);goto done;}
	if(get)status=tftp_download(
		fd,&peer,local_fd,remote_file,request_blocksize,blocksize,
		timeout_ms,retries
	);
	else status=tftp_upload(
		fd,&peer,local_fd,remote_file,request_blocksize,blocksize,
		timeout_ms,retries
	);
	if(status<0){net_perror("tftp");status=1;}
	done:
	if(local_fd>=0&&local_fd!=STDIN_FILENO&&local_fd!=STDOUT_FILENO)close(local_fd);
	close(fd);
	if(status&&get&&created)unlink(local_file);
	return status;
}
