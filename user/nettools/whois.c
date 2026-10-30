/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<netdb.h>
#include<poll.h>
#include<time.h>

#define WHOIS_PORT_DEFAULT 43U
#define WHOIS_TIMEOUT_DEFAULT_MS 10000U
#define WHOIS_REDIRECT_LIMIT 8U
#define WHOIS_RESPONSE_LIMIT (4U*1024U*1024U)

typedef struct whois_referral{
	char host[256];
	uint16_t port;
}whois_referral;

static void whois_help(void){
	puts("Usage: whois [OPTION...] OBJECT...\n\n"
	     "Query a WHOIS directory server.\n\n"
	     "  -4, --ipv4                  use IPv4 only\n"
	     "  -6, --ipv6                  use IPv6 only\n"
	     "  -h, --host HOST             connect to HOST\n"
	     "  -p, --port PORT             connect to PORT (default 43)\n"
	     "  -I, --iana                  start at whois.iana.org\n"
	     "  -i, --display-redirections  display replies from redirecting servers\n"
	     "  -n, --no-recursion          do not follow server referrals\n"
	     "  -t, --timeout SEC           set per-query timeout (default 10)\n"
	     "  -v, --verbose               show queried and redirected servers\n"
	     "  -V, --version               display version information and exit\n"
	     "      --help                  display this help and exit\n\n"
	     "Options may appear before or after OBJECT; -- ends option parsing.");
}

static uint64_t whois_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000ULL+(uint64_t)now.tv_nsec/1000000ULL;
}

static int whois_parse_duration(const char*text,uint32_t*milliseconds){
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
	whole=whole*1000ULL+fraction*(1000ULL/scale);
	if(!whole||whole>INT_MAX)return -1;
	*milliseconds=(uint32_t)whole;
	return 0;
}

static int whois_parse_port(const char*text,uint16_t*port){
	uint32_t value;
	if(!net_parse_u32(text,&value,10)||!value||value>UINT16_MAX)return -1;
	*port=(uint16_t)value;
	return 0;
}

static int whois_wait(int fd,short events,uint64_t deadline){
	for(;;){
		struct pollfd ready={.fd=fd,.events=events};
		uint64_t now=whois_now_ms(),remaining;
		int timeout,result;
		if(now>=deadline)return 0;
		remaining=deadline-now;
		timeout=remaining>(uint64_t)INT_MAX?INT_MAX:(int)remaining;
		if(!timeout)timeout=1;
		result=poll(&ready,1,timeout);
		if(result<0&&errno==EINTR)continue;
		if(result<=0)return result;
		if(ready.revents&POLLNVAL){errno=EBADF;return -1;}
		if(ready.revents&(events|POLLERR|POLLHUP|POLLRDHUP))return 1;
	}
}

static int whois_connect(
	const char*host,uint16_t port,int family,uint64_t deadline,int*name_error
){
	struct addrinfo hints={.ai_family=family,.ai_socktype=SOCK_STREAM,
		.ai_protocol=IPPROTO_TCP},*addresses=NULL;
	char service[8];
	int saved=EHOSTUNREACH;
	snprintf(service,sizeof(service),"%u",(unsigned)port);
	*name_error=getaddrinfo(host,service,&hints,&addresses);
	if(*name_error)return -1;
	for(struct addrinfo*at=addresses;at;at=at->ai_next){
		int fd,error=0,ready;
		socklen_t error_length=sizeof(error);
		if(at->ai_family!=AF_INET&&at->ai_family!=AF_INET6)continue;
		fd=socket(at->ai_family,SOCK_STREAM|SOCK_NONBLOCK,IPPROTO_TCP);
		if(fd<0){saved=errno;continue;}
		if(connect(fd,at->ai_addr,at->ai_addrlen)==0){
			freeaddrinfo(addresses);return fd;
		}
		if(errno!=EINPROGRESS&&errno!=EALREADY){saved=errno;close(fd);continue;}
		ready=whois_wait(fd,POLLOUT,deadline);
		if(ready<=0){saved=ready?errno:ETIMEDOUT;close(fd);continue;}
		if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&error_length)<0){
			saved=errno;close(fd);continue;
		}
		if(error){saved=error;close(fd);continue;}
		freeaddrinfo(addresses);
		return fd;
	}
	freeaddrinfo(addresses);
	errno=saved;
	return -1;
}

static int whois_send_query(int fd,const char*object,uint64_t deadline){
	size_t object_length=strlen(object),sent=0,total;
	char*query;
	if(!object_length||strchr(object,'\r')||strchr(object,'\n')){
		errno=EINVAL;
		return -1;
	}
	if(object_length>SIZE_MAX-3){errno=EOVERFLOW;return -1;}
	total=object_length+2;
	query=malloc(total);
	if(!query)return -1;
	memcpy(query,object,object_length);
	query[object_length]='\r';
	query[object_length+1]='\n';
	while(sent<total){
		ssize_t length=send(
			fd,query+sent,total-sent,MSG_DONTWAIT|MSG_NOSIGNAL
		);
		if(length>0){sent+=(size_t)length;continue;}
		if(length==0){errno=EPIPE;free(query);return -1;}
		if(errno==EINTR)continue;
		if(errno!=EAGAIN){free(query);return -1;}
		{
			int ready=whois_wait(fd,POLLOUT,deadline);
			if(ready>0)continue;
			if(!ready)errno=ETIMEDOUT;
			free(query);
			return -1;
		}
	}
	free(query);
	return 0;
}

static int whois_append(
	char**response,size_t*used,size_t*capacity,const char*data,size_t length
){
	size_t required,new_capacity;
	char*resized;
	if(length>WHOIS_RESPONSE_LIMIT-*used){errno=EFBIG;return -1;}
	required=*used+length+1;
	if(required<=*capacity){
		memcpy(*response+*used,data,length);
		*used+=length;
		(*response)[*used]=0;
		return 0;
	}
	new_capacity=*capacity?*capacity:4096;
	while(new_capacity<required){
		if(new_capacity>WHOIS_RESPONSE_LIMIT/2){
			new_capacity=WHOIS_RESPONSE_LIMIT+1;
			break;
		}
		new_capacity*=2;
	}
	resized=realloc(*response,new_capacity);
	if(!resized)return -1;
	*response=resized;
	*capacity=new_capacity;
	memcpy(*response+*used,data,length);
	*used+=length;
	(*response)[*used]=0;
	return 0;
}

static int whois_receive(
	int fd,char**response,size_t*response_length,uint64_t deadline
){
	char chunk[2048],*buffer=NULL;
	size_t used=0,capacity=0;
	for(;;){
		ssize_t length=recv(fd,chunk,sizeof(chunk),MSG_DONTWAIT);
		if(length>0){
			if(whois_append(
				&buffer,&used,&capacity,chunk,(size_t)length
			)<0){free(buffer);return -1;}
			continue;
		}
		if(!length)break;
		if(errno==EINTR)continue;
		if(errno!=EAGAIN){free(buffer);return -1;}
		{
			int ready=whois_wait(fd,POLLIN,deadline);
			if(ready<0){free(buffer);return -1;}
			if(!ready){errno=ETIMEDOUT;free(buffer);return -1;}
		}
	}
	if(!buffer){
		buffer=malloc(1);
		if(!buffer)return -1;
		buffer[0]=0;
	}
	*response=buffer;
	*response_length=used;
	return 0;
}

static int whois_write_all(const char*buffer,size_t length){
	while(length){
		ssize_t written=write(STDOUT_FILENO,buffer,length);
		if(written<0&&errno==EINTR)continue;
		if(written<=0){if(!written)errno=EIO;return -1;}
		buffer+=(size_t)written;
		length-=(size_t)written;
	}
	return 0;
}

static char*whois_trim(char*text){
	char*end;
	while(*text&&isspace((unsigned char)*text))text++;
	end=text+strlen(text);
	while(end>text&&isspace((unsigned char)end[-1]))end--;
	*end=0;
	return text;
}

static int whois_parse_referral_value(const char*text,whois_referral*referral){
	char value[320],*host,*end,*colon;
	size_t length;
	uint16_t port=WHOIS_PORT_DEFAULT;
	while(*text&&isspace((unsigned char)*text))text++;
	if(!strncasecmp(text,"whois://",8))text+=8;
	else if(!strncasecmp(text,"rwhois://",9))text+=9,port=4321;
	length=0;
	while(text[length]&&!isspace((unsigned char)text[length])&&
	      text[length]!='/'&&text[length]!=';'&&length+1<sizeof(value))length++;
	if(!length||(text[length]&&length+1==sizeof(value)))return -1;
	memcpy(value,text,length);
	value[length]=0;
	host=whois_trim(value);
	end=host+strlen(host);
	while(end>host&&(end[-1]=='.'||end[-1]==','))end--;
	*end=0;
	if(*host=='['){
		char*close=strchr(host,']');
		if(!close)return -1;
		*close=0,host++;
		if(close[1]){
			if(close[1]!=':'||whois_parse_port(close+2,&port)<0)return -1;
		}
	}else if((colon=strrchr(host,':'))&&strchr(host,':')==colon){
		*colon=0;
		if(!*host||whois_parse_port(colon+1,&port)<0)return -1;
	}
	if(!*host||strlen(host)>=sizeof(referral->host))return -1;
	strlcpy(referral->host,host,sizeof(referral->host));
	referral->port=port;
	return 0;
}

static bool whois_find_referral(
	const char*response,size_t response_length,const char*current_host,
	uint16_t current_port,whois_referral*referral
){
	size_t at=0;
	while(at<response_length){
		char line[1024],*text,*value=NULL;
		size_t length=0;
		while(at+length<response_length&&response[at+length]!='\n')length++;
		if(length>=sizeof(line))length=sizeof(line)-1;
		memcpy(line,response+at,length);
		line[length]=0;
		text=whois_trim(line);
		if(!strncasecmp(text,"refer:",6))value=text+6;
		else if(!strncasecmp(text,"referralserver:",15))value=text+15;
		else if(!strncasecmp(text,"whois:",6))value=text+6;
		else{
			char*field=strcasestr(text,"whois server:");
			if(field)value=field+13;
		}
		if(value&&whois_parse_referral_value(value,referral)==0&&
		   (strcasecmp(referral->host,current_host)||
		    referral->port!=current_port))return true;
		while(at<response_length&&response[at]!='\n')at++;
		if(at<response_length)at++;
	}
	return false;
}

static int whois_query_once(
	const char*host,uint16_t port,int family,const char*object,uint32_t timeout_ms,
	char**response,size_t*response_length,int*name_error
){
	uint64_t deadline=whois_now_ms()+(uint64_t)timeout_ms;
	int fd=whois_connect(host,port,family,deadline,name_error),status=-1;
	if(fd<0)return -1;
	if(whois_send_query(fd,object,deadline)<0)goto done;
	if(shutdown(fd,SHUT_WR)<0&&errno!=ENOTCONN)goto done;
	if(whois_receive(fd,response,response_length,deadline)<0)goto done;
	status=0;
	done:
	close(fd);
	return status;
}


static int whois_query(
	const char*initial_host,uint16_t initial_port,const char*object,
	int family,uint32_t timeout_ms,bool recurse,bool display_redirects,bool verbose
){
	char host[256];
	uint16_t port=initial_port;
	strlcpy(host,initial_host,sizeof(host));
	for(unsigned depth=0;;depth++){
		whois_referral referral;
		char*response=NULL;
		size_t response_length=0;
		bool redirect;
		if(verbose)printf("[Querying %s:%u '%s']\n",host,port,object);
		int name_error=0;
		if(whois_query_once(
			host,port,family,object,timeout_ms,&response,&response_length,&name_error
		)<0){
			if(name_error)net_error("%s: %s",host,gai_strerror(name_error));
			else net_perror(host);
			free(response);
			return 1;
		}
		redirect=recurse&&depth<WHOIS_REDIRECT_LIMIT&&
			whois_find_referral(
				response,response_length,host,port,&referral
			);
		if(display_redirects||!redirect){
			if(verbose)printf("[%s]\n",host);
			if(whois_write_all(response,response_length)<0){
				net_perror("stdout");free(response);return 1;
			}
			if(response_length&&response[response_length-1]!='\n')putchar('\n');
		}
		free(response);
		if(!redirect)return 0;
		if(verbose)printf("[Redirected to %s:%u]\n",referral.host,referral.port);
		strlcpy(host,referral.host,sizeof(host));
		port=referral.port;
	}
}

int whois_main(int argc,char**argv){
	enum{WHOIS_OPT_HELP=256};
	static const struct option options[]={
		{"ipv4",no_argument,NULL,'4'},
		{"ipv6",no_argument,NULL,'6'},
		{"host",required_argument,NULL,'h'},
		{"port",required_argument,NULL,'p'},
		{"iana",no_argument,NULL,'I'},
		{"display-redirections",no_argument,NULL,'i'},
		{"no-recursion",no_argument,NULL,'n'},
		{"timeout",required_argument,NULL,'t'},
		{"verbose",no_argument,NULL,'v'},
		{"version",no_argument,NULL,'V'},
		{"help",no_argument,NULL,WHOIS_OPT_HELP},
		{NULL,0,NULL,0},
	};
	const char*host="whois.iana.org";
	uint16_t port=WHOIS_PORT_DEFAULT;
	uint32_t timeout_ms=WHOIS_TIMEOUT_DEFAULT_MS;
	bool recurse=true,display_redirects=false,verbose=false;
	int option,status=0,family=AF_UNSPEC;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"46h:p:Iint:vV",options,NULL))!=-1){
		switch(option){
		case '4':
			if(family==AF_INET6){net_error("-4 and -6 are mutually exclusive");return 2;}
			family=AF_INET;break;
		case '6':
			if(family==AF_INET){net_error("-4 and -6 are mutually exclusive");return 2;}
			family=AF_INET6;break;
		case 'h':host=optarg;break;
		case 'p':
			if(whois_parse_port(optarg,&port)<0){
				net_error("invalid port '%s'",optarg);return 2;
			}
			break;
		case 'I':host="whois.iana.org";port=WHOIS_PORT_DEFAULT;recurse=true;break;
		case 'i':display_redirects=true;break;
		case 'n':recurse=false;break;
		case 't':
			if(whois_parse_duration(optarg,&timeout_ms)<0){
				net_error("invalid timeout '%s'",optarg);return 2;
			}
			break;
		case 'v':verbose=true;break;
		case 'V':puts("whois (AuxiliaryOS nettools) 1.0");return 0;
		case WHOIS_OPT_HELP:whois_help();return 0;
		default:whois_help();return 2;
		}
	}
	if(!*host){net_error("empty server name");return 2;}
	if(strlen(host)>=sizeof(((whois_referral*)0)->host)){
		net_error("server name is too long");return 2;
	}
	if(optind>=argc){net_error("missing object");return 2;}
	for(;optind<argc;optind++){
		if(!*argv[optind]||strchr(argv[optind],'\r')||strchr(argv[optind],'\n')){
			net_error("object must not be empty or contain a newline");
			status=2;
			continue;
		}
		if(whois_query(
			host,port,argv[optind],family,timeout_ms,recurse,
			display_redirects,verbose
		)&&status<1)status=1;
	}
	return status;
}
