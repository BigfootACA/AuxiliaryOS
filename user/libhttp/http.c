/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A bounded HTTP/1.1 client.
 *
 * The client speaks to one origin per request: it parses the URL, opens one
 * connection, writes one request and reads one response. Redirects are not
 * followed and a resume is not offered, so a caller always knows which
 * origin answered and how much it sent.
 */

#include<http.h>
#include<arpa/inet.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<netdb.h>
#include<netinet/in.h>
#include<poll.h>
#include<signal.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<sys/socket.h>
#include<sys/time.h>
#include<sys/types.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>
#include<mbedtls/ctr_drbg.h>
#include<mbedtls/entropy.h>
#include<mbedtls/error.h>
#include<mbedtls/net_sockets.h>
#include<mbedtls/ssl.h>
#include<mbedtls/x509_crt.h>
#include<psa/crypto.h>

#define HTTP_HEADER_BLOCK_MAX (32U*1024U)
#define HTTP_CHUNK_MAX (64U*1024U)
#define HTTP_USER_AGENT "AuxiliaryOS-http/1"
#define HTTP_RESOLVE_MAX (64U*1024U)
#define HTTP_CA_MAX (4U*1024U*1024U)

typedef struct http_url{
	char*host;
	char*path;
	uint16_t port;
	bool tls;
	bool ipv6;
}http_url;

typedef struct http_tls{
	mbedtls_entropy_context entropy;
	mbedtls_ctr_drbg_context drbg;
	mbedtls_x509_crt ca;
	mbedtls_ssl_config config;
	bool initialized;
	bool ready;
	bool psa_ready;
}http_tls;

typedef struct http_connection{
	int fd;
	uint64_t deadline;
	mbedtls_ssl_context ssl;
	bool tls;
	/* The bytes that arrived together with the header block. */
	char*pending;
	size_t pending_length;
	size_t pending_offset;
}http_connection;

static uint64_t http_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static int http_wait(int fd,short events,uint64_t deadline){
	for(;;){
		struct pollfd descriptor={.fd=fd,.events=events};
		uint64_t now=http_now_ms(),remaining;
		int result,wait;
		if(now>=deadline){errno=ETIMEDOUT;return -1;}
		remaining=deadline-now;
		wait=remaining>(uint64_t)INT_MAX?INT_MAX:(int)remaining;
		do result=poll(&descriptor,1,wait);while(result<0&&errno==EINTR);
		if(result<0)return -1;
		if(!result){errno=ETIMEDOUT;return -1;}
		if(descriptor.revents&POLLNVAL){errno=EBADF;return -1;}
		if(descriptor.revents&(events|POLLERR|POLLHUP))return 0;
	}
}

static bool http_text_safe(const char*text){
	if(!text)return false;
	for(;*text;text++)if((unsigned char)*text<0x20||(unsigned char)*text>0x7e)
		return false;
	return true;
}

/* A request target holds no space and no control character. */
static bool http_url_text_safe(const char*text){
	if(!text)return false;
	for(;*text;text++)if((unsigned char)*text<=0x20||(unsigned char)*text>0x7e)
		return false;
	return true;
}

/*
 * The headers the client writes itself: a package may not bring its own,
 * or the request would carry two hosts or two lengths.
 */
static bool http_header_reserved(const char*name){
	static const char*const names[]={
		"host","content-length","transfer-encoding","connection",NULL,
	};
	for(size_t index=0;names[index];index++)
		if(!strcasecmp(name,names[index]))return true;
	return false;
}

/*
 * A name of a header is a token: letters, digits and a few marks. A value
 * may hold spaces, but no control character, so that no header can carry
 * an end of line and become a second request.
 */
static bool http_name_safe(const char*name){
	if(!name||!name[0])return false;
	for(;*name;name++){
		unsigned char letter=(unsigned char)*name;
		if(isalnum(letter)||letter=='-'||letter=='_'||letter=='.'||letter=='+')
			continue;
		return false;
	}
	return true;
}

static int http_parse_port(const char*text,size_t length,uint16_t*port){
	uint32_t value=0;
	if(!length)return -1;
	for(size_t index=0;index<length;index++){
		if(text[index]<'0'||text[index]>'9')return -1;
		value=value*10U+(uint32_t)(text[index]-'0');
		if(value>UINT16_MAX)return -1;
	}
	if(!value)return -1;
	*port=(uint16_t)value;
	return 0;
}

static void http_url_free(http_url*url){
	if(!url)return;
	free(url->host),free(url->path);
	url->host=NULL,url->path=NULL;
}

static int http_url_parse(const char*text,http_url*url){
	const char*scheme_end,*authority,*authority_end,*host_start,*host_end;
	const char*port_start=NULL,*path_start,*fragment;
	size_t scheme_length,host_length,path_length;
	bool tls;
	uint16_t port;
	char*path=NULL;
	if(!text||!url||!http_url_text_safe(text)||strlen(text)>HTTP_URL_MAX){
		errno=EINVAL;return -1;
	}
	memset(url,0,sizeof(*url));
	scheme_end=strstr(text,"://");
	if(!scheme_end){
		tls=false;
		authority=text;
	}else{
		scheme_length=(size_t)(scheme_end-text);
		if(scheme_length==4&&!strncasecmp(text,"http",4))tls=false;
		else if(scheme_length==5&&!strncasecmp(text,"https",5))tls=true;
		else {errno=EPROTONOSUPPORT;return -1;}
		authority=scheme_end+3;
	}
	port=tls?443U:80U;
	authority_end=authority+strcspn(authority,"/?#");
	if(authority_end==authority||memchr(authority,'@',
		(size_t)(authority_end-authority))){errno=EINVAL;return -1;}
	if(*authority=='['){
		host_start=authority+1;
		host_end=memchr(host_start,']',(size_t)(authority_end-host_start));
		if(!host_end||host_end==host_start){errno=EINVAL;return -1;}
		if(host_end+1<authority_end){
			if(host_end[1]!=':'){errno=EINVAL;return -1;}
			port_start=host_end+2;
		}
		url->ipv6=true;
	}else{
		const char*colon=memchr(authority,':',(size_t)(authority_end-authority));
		host_start=authority;
		if(colon){
			if(memchr(colon+1,':',(size_t)(authority_end-colon-1))){
				errno=EINVAL;return -1;
			}
			host_end=colon,port_start=colon+1;
		}else host_end=authority_end;
	}
	if(port_start&&http_parse_port(port_start,
		(size_t)(authority_end-port_start),&port)<0){errno=EINVAL;return -1;}
	host_length=(size_t)(host_end-host_start);
	if(!host_length||host_length>NI_MAXHOST){errno=EINVAL;return -1;}
	if(!(url->host=strndup(host_start,host_length)))return -1;
	path_start=authority_end;
	fragment=strchr(path_start,'#');
	path_length=fragment?(size_t)(fragment-path_start):strlen(path_start);
	if(!path_length)path=strdup("/");
	else if(*path_start=='?'){
		path=malloc(path_length+2);
		if(path){
			path[0]='/';
			memcpy(path+1,path_start,path_length);
			path[path_length+1]=0;
		}
	}else path=strndup(path_start,path_length);
	if(!path){http_url_free(url);return -1;}
	url->path=path,url->port=port,url->tls=tls;
	return 0;
}

static int http_socket_error(int fd){
	int error=0;
	socklen_t length=sizeof(error);
	if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&length)<0)return errno;
	return error;
}

typedef struct http_address{
	struct sockaddr_storage storage;
	socklen_t length;
}http_address;

/*
 * The addresses a package may not reach: the loopback, the link local,
 * the private networks, the multicast and the unspecified ones. The IPv4
 * mapped and compatible forms carry one of those inside and are refused
 * with it.
 */
static bool http_v4_blocked(uint32_t address){
	static const struct{uint32_t base,length;}ranges[]={
		{0x00000000U,8},{0x0a000000U,8},{0x7f000000U,8},{0xa9fe0000U,16},
		{0xac100000U,12},{0xc0a80000U,16},{0xe0000000U,4},{0xf0000000U,4},
		{0x64400000U,10},{0xc6120000U,15},{0xc0000000U,24},
	};
	for(size_t index=0;index<sizeof(ranges)/sizeof(*ranges);index++){
		uint32_t mask=ranges[index].length==32?0xffffffffU:
			(0xffffffffU<<(32-ranges[index].length));
		if((address&mask)==(ranges[index].base&mask))return true;
	}
	return false;
}

static bool http_v6_blocked(const unsigned char*address){
	uint32_t embedded;
	/* The unspecified address and the loopback. */
	if(!address[0]&&!address[1]&&!address[2]&&!address[3]&&!address[4]&&
	   !address[5]&&!address[6]&&!address[7]&&!address[8]&&!address[9]&&
	   !address[10]&&!address[11]){
		if(!address[12]&&!address[13]&&!address[14]&&!address[15])return true;
		if(!address[12]&&!address[13]&&!address[14]&&address[15]==1)return true;
	}
	/* fe80::/10, the link local addresses. */
	if(address[0]==0xfe&&(address[1]&0xc0)==0x80)return true;
	/* fc00::/7, the unique local addresses. */
	if((address[0]&0xfe)==0xfc)return true;
	/* ff00::/8, the multicast addresses. */
	if(address[0]==0xff)return true;
	/* NAT64 and 6to4 carry an IPv4 destination in their prefix. */
	if(address[0]==0x00&&address[1]==0x64&&address[2]==0xff&&address[3]==0x9b)
		return true;
	if(address[0]==0x00&&address[1]==0x64&&address[2]==0xff&&address[3]==0x9b&&
	   !address[4]&&!address[5]&&!address[6]&&!address[7]&&!address[8]&&
	   !address[9]&&!address[10]&&!address[11]){
		embedded=((uint32_t)address[12]<<24)|((uint32_t)address[13]<<16)|
			((uint32_t)address[14]<<8)|(uint32_t)address[15];
		return http_v4_blocked(embedded);
	}
	if(address[0]==0x20&&address[1]==0x02){
		embedded=((uint32_t)address[2]<<24)|((uint32_t)address[3]<<16)|
			((uint32_t)address[4]<<8)|(uint32_t)address[5];
		return http_v4_blocked(embedded);
	}
	/* IPv4-mapped and compatible addresses are not accepted as IPv6 peers. */
	if(!address[0]&&!address[1]&&!address[2]&&!address[3]&&!address[4]&&
	   !address[5]&&!address[6]&&!address[7]&&!address[8]&&!address[9]&&
	   (address[10]==0xff&&address[11]==0xff))
		return true;
	if(!address[0]&&!address[1]&&!address[2]&&!address[3]&&!address[4]&&
	   !address[5]&&!address[6]&&!address[7]&&!address[8]&&!address[9]&&
	   !address[10]&&!address[11]){
		embedded=((uint32_t)address[12]<<24)|((uint32_t)address[13]<<16)|
			((uint32_t)address[14]<<8)|(uint32_t)address[15];
		return http_v4_blocked(embedded);
	}
	return false;
}

static bool http_address_blocked(const struct sockaddr*address){
	if(address->sa_family==AF_INET){
		const struct sockaddr_in*in=(const struct sockaddr_in*)address;
		return http_v4_blocked(ntohl(in->sin_addr.s_addr));
	}
	if(address->sa_family==AF_INET6){
		const struct sockaddr_in6*in6=(const struct sockaddr_in6*)address;
		return http_v6_blocked((const unsigned char*)&in6->sin6_addr);
	}
	return true;
}

/* The caller may name the addresses it allows besides the public ones. */
static bool http_address_allowed(
	const struct sockaddr*address,const http_request*request
){
	for(size_t index=0;index<request->allowed_address_count;index++){
		const char*text=request->allowed_addresses[index];
		unsigned char buffer[16];
		int length;
		if(!text||!*text)continue;
		if(address->sa_family==AF_INET){
			length=inet_pton(AF_INET,text,buffer);
			if(length==1&&!memcmp(&((const struct sockaddr_in*)address)->sin_addr,
				buffer,4))return true;
		}
		if(address->sa_family==AF_INET6){
			length=inet_pton(AF_INET6,text,buffer);
			if(length==1&&!memcmp(&((const struct sockaddr_in6*)address)->sin6_addr,
				buffer,16))return true;
		}
	}
	return false;
}

static void http_reap(pid_t child){
	while(waitpid(child,NULL,0)<0&&errno==EINTR);
}

/*
 * Looks the name up in a child, so the deadline of the request also bounds
 * the lookup. The child sends the addresses as text and the parent connects
 * to the address it checked: the name is never looked up a second time, so
 * a second answer cannot move the connection.
 */
static int http_resolve(
	const char*host,uint16_t port,uint64_t deadline,
	http_address*addresses,size_t*count
){
	int fds[2];
	pid_t child;
	char text[HTTP_RESOLVE_MAX];
	size_t used=0,found=0;
	bool full=false;
	if(pipe2(fds,O_CLOEXEC)<0)return -1;
	if((child=fork())<0){close(fds[0]),close(fds[1]);return -1;}
	if(!child){
		struct addrinfo hints={
			.ai_family=AF_UNSPEC,.ai_socktype=SOCK_STREAM,
			.ai_protocol=IPPROTO_TCP,.ai_flags=AI_NUMERICSERV,
		},*results=NULL,*at;
		char service[8];
		close(fds[0]);
		/* A write to a closed pipe must not kill the child. */
		signal(SIGPIPE,SIG_IGN);
		snprintf(service,sizeof(service),"%u",(unsigned)port);
		if(getaddrinfo(host,service,&hints,&results)!=0)_exit(1);
		for(at=results;at;at=at->ai_next){
			char line[INET6_ADDRSTRLEN+8];
			const void*source=NULL;
			int kind=0,written;
			if(at->ai_family==AF_INET){
				source=&((struct sockaddr_in*)at->ai_addr)->sin_addr;
				kind=4;
			}else if(at->ai_family==AF_INET6){
				source=&((struct sockaddr_in6*)at->ai_addr)->sin6_addr;
				kind=6;
			}else continue;
			if(!inet_ntop(at->ai_family,source,line+2,sizeof(line)-2))continue;
			line[0]=(char)('0'+kind),line[1]=' ';
			written=(int)strlen(line);
			line[written]='\n';
			if(write(fds[1],line,(size_t)written+1)<0)_exit(1);
		}
		freeaddrinfo(results);
		_exit(0);
	}
	close(fds[1]);
	for(;;){
		struct pollfd descriptor={.fd=fds[0],.events=POLLIN};
		uint64_t now=http_now_ms();
		ssize_t got;
		int wait,result;
		if(now>=deadline){errno=ETIMEDOUT;goto timeout;}
		wait=(int)MIN(deadline-now,(uint64_t)INT_MAX);
		result=poll(&descriptor,1,wait);
		if(result<0){if(errno==EINTR)continue;goto fail;}
		if(!result){errno=ETIMEDOUT;goto timeout;}
		if(used>=sizeof(text)-1){full=true;break;}
		got=read(fds[0],text+used,sizeof(text)-used-1);
		if(got<0){if(errno==EINTR)continue;goto fail;}
		if(!got)break;
		used+=(size_t)got;
	}
	close(fds[0]);
	http_reap(child);
	/* Every line holds the family of the address and the address itself. */
	{
		char*cursor=text,*limit=text+used;
		while(cursor<limit){
			if(found>=HTTP_ADDRESS_MAX){
				/* More addresses than the policy can look at. */
				full=true;
				break;
			}
			unsigned char buffer[16];
			char*end,*stop;
			long family=strtol(cursor,&end,10);
			int length;
			if(end==cursor||*end!=' '){cursor=end>cursor?end+1:cursor+1;continue;}
			cursor=end+1;
			stop=cursor;
			while(stop<limit&&*stop!='\n')stop++;
			*stop=0;
			length=inet_pton(family==4?AF_INET:family==6?AF_INET6:AF_UNSPEC,
				cursor,buffer);
			cursor=stop<limit?stop+1:limit;
			if(length!=1)continue;
			memset(&addresses[found],0,sizeof(addresses[found]));
			if(family==4){
				struct sockaddr_in*in=(struct sockaddr_in*)&addresses[found].storage;
				in->sin_family=AF_INET;
				memcpy(&in->sin_addr,buffer,4);
				in->sin_port=htons(port);
				addresses[found].length=sizeof(*in);
			}else{
				struct sockaddr_in6*in6=
					(struct sockaddr_in6*)&addresses[found].storage;
				in6->sin6_family=AF_INET6;
				memcpy(&in6->sin6_addr,buffer,16);
				in6->sin6_port=htons(port);
				addresses[found].length=sizeof(*in6);
			}
			found++;
		}
	}
	if(full){errno=EHOSTUNREACH;return -1;}
	if(!found){errno=EHOSTUNREACH;return -1;}
	*count=found;
	return 0;
timeout:
	close(fds[0]);
	kill(child,SIGKILL);
	http_reap(child);
	errno=ETIMEDOUT;
	return -1;
fail:
	close(fds[0]);
	kill(child,SIGKILL);
	http_reap(child);
	return -1;
}

static int http_connect_socket(
	const http_request*request,const http_url*url,uint64_t deadline
){
	http_address addresses[HTTP_ADDRESS_MAX];
	size_t count=0;
	int last_error=EHOSTUNREACH;
	if(http_resolve(url->host,url->port,deadline,addresses,&count)<0)return -1;
	/* Every address the name resolved to has to pass the policy. */
	for(size_t index=0;index<count;index++){
		const struct sockaddr*address=(const struct sockaddr*)&addresses[index].storage;
		if(http_address_blocked(address)&&
		   !http_address_allowed(address,request)){
			errno=EACCES;
			return -1;
		}
	}
	for(size_t index=0;index<count;index++){
		int fd,result,error;
		fd=socket(addresses[index].storage.ss_family,
			SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,IPPROTO_TCP);
		if(fd<0){last_error=errno;continue;}
		result=connect(fd,(const struct sockaddr*)&addresses[index].storage,
			addresses[index].length);
		if(result<0&&errno!=EINPROGRESS&&errno!=EALREADY&&errno!=EAGAIN){
			last_error=errno;close(fd);continue;
		}
		if(result<0&&http_wait(fd,POLLOUT,deadline)<0){
			last_error=errno;close(fd);continue;
		}
		error=http_socket_error(fd);
		if(error){last_error=error;close(fd);continue;}
		return fd;
	}
	errno=last_error;
	return -1;
}

static int http_read_file(
	const char*path,unsigned char**content,size_t*content_length
){
	unsigned char*buffer=NULL;
	size_t capacity=16384,used=0;
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	if(!(buffer=malloc(capacity+1))){close(fd);return -1;}
	for(;;){
		ssize_t length;
		if(used==capacity){
			unsigned char*resized;
			capacity*=2;
			if(!(resized=realloc(buffer,capacity+1)))goto fail;
			buffer=resized;
		}
		length=read(fd,buffer+used,capacity-used);
		if(length<0&&errno==EINTR)continue;
		if(length<0)goto fail;
		if(!length)break;
		used+=(size_t)length;
		if(used>HTTP_CA_MAX){errno=EFBIG;goto fail;}
	}
	close(fd);
	buffer[used]=0;
	*content=buffer,*content_length=used;
	return 0;
fail:
	{
		int saved=errno;
		close(fd),free(buffer),errno=saved;
		return -1;
	}
}

static int http_tls_load_ca(http_tls*tls,const char*path){
	unsigned char*content;
	size_t length;
	int result;
	if(http_read_file(path,&content,&length)<0)return -1;
	result=mbedtls_x509_crt_parse(&tls->ca,content,
		memmem(content,length,"-----BEGIN CERTIFICATE-----",27)?length+1:length);
	free(content);
	if(result<0){errno=EINVAL;return -1;}
	return 0;
}

static int http_tls_init(http_tls*tls,const char*ca_file){
	static const char*const bundles[]={
		HTTP_CA_BUNDLE,"/etc/ssl/cert.pem",
		"/etc/pki/tls/certs/ca-bundle.crt",NULL,
	};
	static const unsigned char personalization[]="AuxiliaryOS http client";
	int result;
	if(tls->ready)return 0;
	if(!tls->initialized){
		mbedtls_entropy_init(&tls->entropy);
		mbedtls_ctr_drbg_init(&tls->drbg);
		mbedtls_x509_crt_init(&tls->ca);
		mbedtls_ssl_config_init(&tls->config);
		tls->initialized=true;
	}
	if(ca_file){
		if(http_tls_load_ca(tls,ca_file)<0)return -1;
	}else{
		bool loaded=false;
		for(size_t index=0;bundles[index];index++)
			if(http_tls_load_ca(tls,bundles[index])==0){loaded=true;break;}
		if(!loaded){errno=ENOENT;return -1;}
	}
	if(psa_crypto_init()!=PSA_SUCCESS){errno=EIO;return -1;}
	tls->psa_ready=true;
	result=mbedtls_ctr_drbg_seed(&tls->drbg,mbedtls_entropy_func,&tls->entropy,
		personalization,sizeof(personalization)-1);
	if(result){errno=EIO;return -1;}
	result=mbedtls_ssl_config_defaults(&tls->config,MBEDTLS_SSL_IS_CLIENT,
		MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT);
	if(result){errno=EIO;return -1;}
	mbedtls_ssl_conf_rng(&tls->config,mbedtls_ctr_drbg_random,&tls->drbg);
	mbedtls_ssl_conf_authmode(&tls->config,MBEDTLS_SSL_VERIFY_REQUIRED);
	mbedtls_ssl_conf_ca_chain(&tls->config,&tls->ca,NULL);
	tls->ready=true;
	return 0;
}

static void http_tls_free(http_tls*tls){
	if(!tls->initialized)return;
	mbedtls_ssl_config_free(&tls->config);
	mbedtls_x509_crt_free(&tls->ca);
	mbedtls_ctr_drbg_free(&tls->drbg);
	mbedtls_entropy_free(&tls->entropy);
	if(tls->psa_ready)mbedtls_psa_crypto_free();
	memset(tls,0,sizeof(*tls));
}

static int http_tls_send(void*private,const unsigned char*buffer,size_t length){
	http_connection*connection=private;
	ssize_t sent=send(connection->fd,buffer,length,MSG_DONTWAIT|MSG_NOSIGNAL);
	if(sent>=0)return (int)sent;
	if(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK)
		return MBEDTLS_ERR_SSL_WANT_WRITE;
	if(errno==ECONNRESET||errno==EPIPE)return MBEDTLS_ERR_NET_CONN_RESET;
	return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int http_tls_receive(void*private,unsigned char*buffer,size_t length){
	http_connection*connection=private;
	ssize_t received=recv(connection->fd,buffer,length,MSG_DONTWAIT);
	if(received>=0)return (int)received;
	if(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK)
		return MBEDTLS_ERR_SSL_WANT_READ;
	if(errno==ECONNRESET)return MBEDTLS_ERR_NET_CONN_RESET;
	return MBEDTLS_ERR_NET_RECV_FAILED;
}

static int http_connection_open(
	http_connection*connection,const http_request*request,const http_url*url,
	http_tls*tls,uint64_t deadline
){
	int result;
	memset(connection,0,sizeof(*connection));
	connection->fd=-1;
	connection->deadline=deadline;
	if((connection->fd=http_connect_socket(request,url,deadline))<0)return -1;
	if(!url->tls)return 0;
	if(http_tls_init(tls,request->ca_file)<0)goto fail;
	mbedtls_ssl_init(&connection->ssl);
	connection->tls=true;
	if((result=mbedtls_ssl_setup(&connection->ssl,&tls->config))!=0||
	   (result=mbedtls_ssl_set_hostname(&connection->ssl,url->host))!=0){
		errno=EIO;goto fail;
	}
	mbedtls_ssl_set_bio(&connection->ssl,connection,
		http_tls_send,http_tls_receive,NULL);
	for(;;){
		result=mbedtls_ssl_handshake(&connection->ssl);
		if(!result)break;
		if(result==MBEDTLS_ERR_SSL_WANT_READ){
			if(http_wait(connection->fd,POLLIN,deadline)<0)goto fail;
			continue;
		}
		if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
			if(http_wait(connection->fd,POLLOUT,deadline)<0)goto fail;
			continue;
		}
		/* The certificate tells why the peer was not accepted. */
		{
			uint32_t flags=mbedtls_ssl_get_verify_result(&connection->ssl);
			if(flags&MBEDTLS_X509_BADCERT_CN_MISMATCH)errno=EACCES;
			else if(flags)errno=EKEYREJECTED;
			else errno=EIO;
		}
		goto fail;
	}
	return 0;
fail:
	if(connection->tls)mbedtls_ssl_free(&connection->ssl);
	close(connection->fd);
	connection->fd=-1,connection->tls=false;
	return -1;
}

static void http_connection_close(http_connection*connection){
	free(connection->pending);
	connection->pending=NULL;
	connection->pending_length=0;
	connection->pending_offset=0;
	if(connection->fd<0)return;
	if(connection->tls){
		(void)mbedtls_ssl_close_notify(&connection->ssl);
		mbedtls_ssl_free(&connection->ssl);
	}
	close(connection->fd);
	connection->fd=-1,connection->tls=false;
}

static ssize_t http_connection_read(
	http_connection*connection,void*buffer,size_t length
){
	if(connection->pending_offset<connection->pending_length){
		size_t take=MIN(length,
			connection->pending_length-connection->pending_offset
		);
		memcpy(buffer,connection->pending+connection->pending_offset,take);
		connection->pending_offset+=take;
		return (ssize_t)take;
	}
	for(;;){
		int result;
		ssize_t received;
		if(connection->tls){
			result=mbedtls_ssl_read(&connection->ssl,buffer,length);
			if(result>=0)return result;
			if(result==MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)return 0;
			if(result==MBEDTLS_ERR_SSL_WANT_READ){
				if(http_wait(connection->fd,POLLIN,connection->deadline)<0)return -1;
				continue;
			}
			if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
				if(http_wait(connection->fd,POLLOUT,connection->deadline)<0)return -1;
				continue;
			}
			errno=EIO;return -1;
		}
		received=recv(connection->fd,buffer,length,MSG_DONTWAIT);
		if(received>=0)return received;
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK){
			if(http_wait(connection->fd,POLLIN,connection->deadline)<0)return -1;
			continue;
		}
		return -1;
	}
}

static int http_connection_write(
	http_connection*connection,const void*buffer,size_t length
){
	const unsigned char*at=buffer;
	while(length){
		int result;
		ssize_t sent;
		if(connection->tls){
			result=mbedtls_ssl_write(&connection->ssl,at,length);
			if(result>0){at+=result,length-=(size_t)result;continue;}
			if(result==MBEDTLS_ERR_SSL_WANT_READ){
				if(http_wait(connection->fd,POLLIN,connection->deadline)<0)return -1;
				continue;
			}
			if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
				if(http_wait(connection->fd,POLLOUT,connection->deadline)<0)return -1;
				continue;
			}
			errno=EIO;return -1;
		}
		sent=send(connection->fd,at,length,MSG_DONTWAIT|MSG_NOSIGNAL);
		if(sent>0){at+=sent,length-=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			if(http_wait(connection->fd,POLLOUT,connection->deadline)<0)return -1;
			continue;
		}
		return -1;
	}
	return 0;
}

static const char*http_find(const char*haystack,size_t length,const char*needle){
	size_t wanted=strlen(needle);
	size_t index;
	if(wanted>length)return NULL;
	for(index=0;index+wanted<=length;index++)
		if(!memcmp(haystack+index,needle,wanted))return haystack+index;
	return NULL;
}

/* Reads until the end of the header block, keeping what was read. */
static int http_read_headers(
	http_connection*connection,char**block,size_t*block_length
){
	char*buffer=NULL;
	const char*end=NULL;
	size_t capacity=4096,used=0;
	if(!(buffer=malloc(capacity+1)))return -1;
	for(;;){
		ssize_t received;
		if(used==capacity){
			char*resized;
			if(capacity>=HTTP_HEADER_BLOCK_MAX){errno=EFBIG;goto fail;}
			capacity*=2;
			if(!(resized=realloc(buffer,capacity+1)))goto fail;
			buffer=resized;
		}
		received=http_connection_read(connection,buffer+used,capacity-used);
		if(received<0)goto fail;
		if(!received){errno=EPROTO;goto fail;}
		used+=(size_t)received;
		buffer[used]=0;
		end=http_find(buffer,used,"\r\n\r\n");
		if(end)break;
	}
	{
		size_t header_length=(size_t)(end-buffer)+4;
		size_t leftover=used-header_length;
		if(leftover){
			/* The body may arrive in the same piece as the headers. */
			char*pending=malloc(leftover);
			if(!pending){errno=ENOMEM;goto fail;}
			memcpy(pending,end+4,leftover);
			free(connection->pending);
			connection->pending=pending;
			connection->pending_length=leftover;
			connection->pending_offset=0;
		}
		buffer[header_length]=0;
		used=header_length;
	}
	*block=buffer,*block_length=used;
	return 0;
fail:
	{
		int saved=errno;
		free(connection->pending);
		connection->pending=NULL;
		connection->pending_length=0;
		connection->pending_offset=0;
		free(buffer),errno=saved;
		return -1;
	}
}

static int http_header_add(
	http_response*response,const char*name,size_t name_length,
	const char*value,size_t value_length
){
	char*copy;
	if(response->header_count>=HTTP_HEADER_MAX){errno=EFBIG;return -1;}
	if(!(copy=malloc(name_length+value_length+2)))return -1;
	memcpy(copy,name,name_length);
	copy[name_length]=':';
	memcpy(copy+name_length+1,value,value_length);
	copy[name_length+value_length+1]=0;
	response->headers[response->header_count].name=copy;
	response->headers[response->header_count].value=copy+name_length+1;
	response->header_count++;
	return 0;
}

static int http_parse_headers(http_response*response,char*block,size_t length){
	char*line=block;
	char*end=block+length;
	char*status=block;
	if(length<12||strncmp(block,"HTTP/1.",7)){errno=EPROTO;return -1;}
	status+=9;
	if(!isdigit((unsigned char)*status)){errno=EPROTO;return -1;}
	response->status=(unsigned)strtoul(status,NULL,10);
	/* Skip the status line and read the header fields. */
	while(line<end){
		char*next=memchr(line,'\n',(size_t)(end-line));
		char*stop;
		char*name,*value;
		size_t name_length,value_length;
		if(!next)break;
		stop=next;
		if(stop>line&&stop[-1]=='\r')stop--;
		*stop=0;
		if(line==block){line=next+1;continue;}
		if(!*line){line=next+1;break;}
		name=line;
		value=strchr(name,':');
		if(!value){errno=EPROTO;return -1;}
		name_length=(size_t)(value-name);
		value++;
		while(*value==' '||*value=='\t')value++;
		value_length=strlen(value);
		if(http_header_add(response,name,name_length,value,value_length)<0)
			return -1;
		line=next+1;
	}
	return 0;
}

static int http_body_reserve(
	char**body,size_t*length,size_t*capacity,size_t size,size_t maximum
){
	char*resized;
	size_t wanted;
	if(size>maximum-*length){errno=EFBIG;return -1;}
	if(*length+size>=*capacity){
		wanted=*capacity?*capacity:4096;
		while(wanted<*length+size)wanted*=2;
		if(!(resized=realloc(*body,wanted+1)))return -1;
		*body=resized,*capacity=wanted;
	}
	return 0;
}

static int http_body_append(
	char**body,size_t*length,size_t*capacity,
	const void*data,size_t size,size_t maximum
){
	if(http_body_reserve(body,length,capacity,size,maximum)<0)return -1;
	memcpy(*body+*length,data,size);
	*length+=size;
	(*body)[*length]=0;
	return 0;
}

/*
 * Reads one line of a chunked body. The line has to end with a CRLF: a line
 * feed alone would let a server hide a header of its own in the framing.
 */
static int http_chunk_line(http_connection*connection,char*line,size_t size){
	size_t used=0;
	for(;;){
		ssize_t received=http_connection_read(connection,line+used,1);
		if(received<0)return -1;
		if(!received){errno=EPROTO;return -1;}
		if(line[used]=='\n'){
			if(!used||line[used-1]!='\r'){errno=EPROTO;return -1;}
			line[used-1]=0;
			return 0;
		}
		if(used+1>=size){errno=EFBIG;return -1;}
		used++;
	}
}

static int http_read_chunked(
	http_connection*connection,char**body,size_t*length,size_t*capacity,
	size_t maximum
){
	char line[64];
	for(;;){
		unsigned long size;
		char*stop;
		ssize_t received;
		if(http_chunk_line(connection,line,sizeof(line))<0)return -1;
		errno=0;
		size=strtoul(line,&stop,16);
		if(errno||stop==line){errno=EPROTO;return -1;}
		/* What follows the size is a chunk extension, nothing else. */
		if(*stop&&*stop!=';'){errno=EPROTO;return -1;}
		if(!size)break;
		if(size>HTTP_CHUNK_MAX){errno=EFBIG;return -1;}
		if(http_body_reserve(body,length,capacity,size,maximum)<0)return -1;
		{
			size_t got=0;
			while(got<size){
				received=http_connection_read(connection,*body+*length+got,
					size-got);
				if(received<0)return -1;
				if(!received){errno=EPROTO;return -1;}
				got+=(size_t)received;
			}
			*length+=size;
			(*body)[*length]=0;
		}
		/* The chunk ends with a CRLF of its own. */
		for(int index=0;index<2;index++){
			char last;
			received=http_connection_read(connection,&last,1);
			if(received<0)return -1;
			if(!received){errno=EPROTO;return -1;}
			if(last!=(index?'\n':'\r')){errno=EPROTO;return -1;}
		}
	}
	/* The last chunk is followed by the trailer and a final CRLF. */
	for(;;){
		if(http_chunk_line(connection,line,sizeof(line))<0)return -1;
		if(!line[0])break;
	}
	return 0;
}

void http_response_free(http_response*response){
	if(!response)return;
	for(size_t index=0;index<response->header_count;index++)
		free((char*)response->headers[index].name);
	free(response->body);
	memset(response,0,sizeof(*response));
}

/*
 * True when a header carries a token, as Transfer-Encoding carries chunked.
 * The value is walked with its end in sight: the pointer never steps over
 * the end of the string, so a value that ends in a token does not read
 * past it.
 */
static bool http_header_has_token(
	const http_response*response,const char*name,const char*token
){
	const char*value=http_response_header(response,name);
	const char*end;
	size_t length;
	if(!value||!token)return false;
	length=strlen(token);
	end=value+strlen(value);
	while(value<end){
		const char*found;
		/* The separators before a token are spaces, tabs and commas. */
		while(value<end&&(*value==' '||*value=='\t'||*value==','))value++;
		if(value>=end)break;
		found=value;
		while(value<end&&*value!=','&&*value!=' '&&*value!='\t')value++;
		if((size_t)(value-found)==length&&!strncasecmp(found,token,length))
			return true;
	}
	return false;
}

const char*http_response_header(const http_response*response,const char*name){
	if(!response||!name)return NULL;
	for(size_t index=0;index<response->header_count;index++){
		const char*header=response->headers[index].name;
		size_t length=strlen(name);
		if(!strncasecmp(header,name,length)&&header[length]==':')
			return response->headers[index].value;
	}
	return NULL;
}

int http_perform(const http_request*request,http_response*response){
	http_url url={0};
	http_tls tls={0};
	http_connection connection={0};
	char*block=NULL;
	size_t block_length=0;
	char*body=NULL;
	size_t body_length=0,body_capacity=0;
	const char*method,*content_length;
	size_t maximum;
	uint32_t timeout;
	uint64_t deadline;
	int result=-1;

	if(!request||!request->url||!response){errno=EINVAL;return -1;}
	memset(response,0,sizeof(*response));
	method=request->method&&*request->method?request->method:"GET";
	if(!http_name_safe(method)){errno=EINVAL;goto done;}
	for(size_t index=0;index<request->header_count;index++){
		const char*name=request->headers[index].name;
		if(!http_name_safe(name)||!http_text_safe(request->headers[index].value)||
		   http_header_reserved(name)){
			errno=EINVAL;
			goto done;
		}
		/* The same name twice is one header with two values. */
		for(size_t other=0;other<index;other++)
			if(!strcasecmp(name,request->headers[other].name)){
				errno=EINVAL;
				goto done;
			}
	}
	timeout=request->timeout_ms?request->timeout_ms:HTTP_TIMEOUT_DEFAULT;
	if(timeout>HTTP_TIMEOUT_MAX)timeout=HTTP_TIMEOUT_MAX;
	deadline=http_now_ms()+(uint64_t)timeout;
	maximum=request->max_body?request->max_body:HTTP_BODY_MAX;
	if(http_url_parse(request->url,&url)<0)goto done;
	if(http_connection_open(&connection,request,&url,&tls,deadline)<0)goto done;
	{
		char head[HTTP_URL_MAX+512];
		int length=snprintf(head,sizeof(head),
			"%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\n"
			"Accept: */*\r\nConnection: close\r\n",
			method,url.path,url.host,HTTP_USER_AGENT);
		if(length<0||length>=(int)sizeof(head)){errno=ENAMETOOLONG;goto done;}
		if(http_connection_write(&connection,head,(size_t)length)<0)goto done;
	}
	for(size_t index=0;index<request->header_count;index++){
		char line[1024];
		int length=snprintf(line,sizeof(line),"%s: %s\r\n",
			request->headers[index].name,request->headers[index].value);
		if(length<0||length>=(int)sizeof(line)){errno=ENAMETOOLONG;goto done;}
		if(http_connection_write(&connection,line,(size_t)length)<0)goto done;
	}
	if(request->body_length){
		char line[64];
		int length=snprintf(line,sizeof(line),"Content-Length: %zu\r\n",
			request->body_length);
		if(length<0||length>=(int)sizeof(line)){errno=ENAMETOOLONG;goto done;}
		if(http_connection_write(&connection,line,(size_t)length)<0)goto done;
	}
	/* The header block ends before the body follows it. */
	if(http_connection_write(&connection,"\r\n",2)<0)goto done;
	if(request->body_length&&
	   http_connection_write(&connection,request->body,request->body_length)<0)
		goto done;
	if(http_read_headers(&connection,&block,&block_length)<0)goto done;
	if(http_parse_headers(response,block,block_length)<0)goto done;
	content_length=http_response_header(response,"Content-Length");
	if(content_length&&http_response_header(response,"Transfer-Encoding")){
		/*
		 * Two ways of framing one body: the answer is not read at
		 * all, whichever of the two the server meant.
		 */
		errno=EPROTO;
		goto done;
	}
	if(content_length){
		char*end=NULL;
		unsigned long length=strtoul(content_length,&end,10);
		if(!end||end==content_length||*end){errno=EPROTO;goto done;}
		if(length>maximum){errno=EFBIG;goto done;}
		while(body_length<length){
			char chunk[4096];
			size_t wanted=length-body_length;
			ssize_t received;
			if(wanted>sizeof(chunk))wanted=sizeof(chunk);
			received=http_connection_read(&connection,chunk,wanted);
			if(received<0)goto done;
			if(!received){errno=EPROTO;goto done;}
			if(http_body_append(&body,&body_length,&body_capacity,
				chunk,(size_t)received,maximum)<0)goto done;
		}
	}else if(http_header_has_token(response,"Transfer-Encoding","chunked")){
		if(http_read_chunked(&connection,&body,&body_length,&body_capacity,
			maximum)<0)goto done;
	}else{
		for(;;){
			char chunk[4096];
			ssize_t received=http_connection_read(&connection,chunk,sizeof(chunk));
			if(received<0)goto done;
			if(!received)break;
			if(http_body_append(&body,&body_length,&body_capacity,
				chunk,(size_t)received,maximum)<0)goto done;
		}
	}
	response->body=body,response->body_length=body_length;
	body=NULL;
	result=0;
done:
	free(block),free(body);
	http_connection_close(&connection);
	http_tls_free(&tls);
	http_url_free(&url);
	if(result<0)http_response_free(response);
	return result;
}
