/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"nettools.h"
#include<netdb.h>
#include<poll.h>
#include<signal.h>
#include<sys/stat.h>
#include<time.h>
#include<mbedtls/ctr_drbg.h>
#include<mbedtls/entropy.h>
#include<mbedtls/error.h>
#include<mbedtls/net_sockets.h>
#include<mbedtls/ssl.h>
#include<mbedtls/x509_crt.h>
#include<mbedtls/sha256.h>
#include<psa/crypto.h>
#include<psa/crypto_extra.h>
#include"shared/http.h"

#define WGET_BUFFER_SIZE 8192U
#define WGET_HEADER_LIMIT (64U*1024U)
#define WGET_CA_LIMIT (16U*1024U*1024U)
#define WGET_TIMEOUT_DEFAULT 30000U
#define WGET_REDIRECT_DEFAULT 3U
#define WGET_ATTEMPT_DEFAULT (10ULL*60ULL*1000ULL)

typedef struct wget_options{
	const char*output;
	const char*directory_prefix;
	const char*ca_file;
	const char*user_agent;
	unsigned char*post_body;
	size_t post_length;
	char**headers;
	size_t header_count;
	uint32_t connect_timeout;
	uint32_t read_timeout;
	unsigned redirects;
	int family;
	bool no_check_certificate;
	bool continue_download;
	bool quiet;
	bool server_response;
	bool spider;
}wget_options;

static volatile sig_atomic_t wget_cancelled;

static void wget_cancel_signal(int signal_number){
	(void)signal_number;
	wget_cancelled=1;
}

#if 0
typedef struct wget_url{
	char*host;
	char*path;
	uint16_t port;
	bool tls;
	bool ipv6_literal;
}wget_url;

typedef struct wget_tls{
	mbedtls_entropy_context entropy;
	mbedtls_ctr_drbg_context drbg;
	mbedtls_x509_crt ca;
	mbedtls_ssl_config config;
	bool initialized;
	bool ready;
	bool psa_ready;
}wget_tls;

typedef struct wget_connection{
	int fd;
	uint32_t timeout;
	mbedtls_ssl_context ssl;
	bool tls;
}wget_connection;

typedef struct wget_reader{
	wget_connection*connection;
	unsigned char data[WGET_BUFFER_SIZE];
	char line[WGET_BUFFER_SIZE];
	size_t offset;
	size_t length;
}wget_reader;

typedef struct wget_response{
	char*location;
	uint64_t content_length;
	uint64_t content_range_start;
	uint64_t content_range_end;
	unsigned status;
	bool chunked;
	bool have_content_length;
	bool have_content_range;
	bool content_range_satisfied;
}wget_response;

#endif

static void wget_help(void){
	puts("Usage: wget [OPTION...] URL...\n\n"
	     "Retrieve a file over HTTP, HTTPS, or FTP. HTTPS verifies the certificate\n"
	     "chain and server hostname by default.\n\n"
	     "  -4, --inet4-only             connect using IPv4 only\n"
	     "  -6, --inet6-only             connect using IPv6 only\n"
	     "  -c, --continue               resume an interrupted download\n"
	     "  -O, --output-document FILE   write to FILE ('-' means standard output)\n"
	     "  -P, --directory-prefix DIR   save files below DIR\n"
	     "  -q, --quiet                  suppress normal status output\n"
	     "  -S, --server-response        print response headers\n"
	     "  -T, --timeout SEC            set connect and read timeout\n"
	     "      --connect-timeout SEC    set connection timeout\n"
	     "      --read-timeout SEC       set response timeout\n"
	     "      --max-redirect N         follow at most N redirects (default 10)\n"
	     "      --header TEXT            add an HTTP request header (repeatable)\n"
	     "      --post-data TEXT         send TEXT using HTTP POST\n"
	     "      --post-file FILE         send FILE using HTTP POST\n"
	     "  -U, --user-agent TEXT        identify as TEXT to the server\n"
	     "      --spider                 check existence without downloading\n"
	     "      --ca-certificate FILE    trust PEM certificates in FILE\n"
	     "      --no-check-certificate   disable certificate and hostname checks\n"
	     "  -V, --version                display version information and exit\n"
	     "  -h, --help                   display this help and exit\n\n"
	     "Options may appear before or after URL. -- ends option parsing.");
}

static int wget_parse_seconds(const char*text,uint32_t*milliseconds){
	uint64_t whole=0,fraction=0,scale=1,total;
	bool dot=false,digit=false;
	if(!text||!*text||*text=='-')goto invalid;
	for(const char*at=text;*at;at++){
		if(*at=='.'){
			if(dot)goto invalid;
			dot=true;
			continue;
		}
		if(!isdigit((unsigned char)*at))goto invalid;
		digit=true;
		if(!dot){
			if(whole>((uint64_t)UINT32_MAX/1000ULL)/10ULL)goto invalid;
			whole=whole*10ULL+(uint64_t)(*at-'0');
		}else if(scale<1000){
			fraction=fraction*10ULL+(uint64_t)(*at-'0');
			scale*=10ULL;
		}
	}
	if(!digit)goto invalid;
	total=whole*1000ULL+(scale>1?(fraction*1000ULL+scale-1)/scale:0);
	if(!total||total>UINT32_MAX)goto invalid;
	*milliseconds=(uint32_t)total;
	return 0;
invalid:
	errno=EINVAL;
	return -1;
}

static int wget_parse_unsigned(const char*text,unsigned*value){
	unsigned long parsed;
	char*end;
	if(!text||!*text||*text=='-')goto invalid;
	errno=0;
	parsed=strtoul(text,&end,10);
	if(errno||*end||parsed>1000UL)goto invalid;
	*value=(unsigned)parsed;
	return 0;
invalid:
	errno=EINVAL;
	return -1;
}

static bool wget_text_safe(const char*text){
	if(!text)return false;
	for(;*text;text++)if((unsigned char)*text<0x20||*text==0x7f)return false;
	return true;
}

static int wget_add_header(wget_options*options,const char*header){
	char**resized;
	const char*colon;
	if(!wget_text_safe(header)||!(colon=strchr(header,':'))||colon==header){
		errno=EINVAL;
		return -1;
	}
	resized=realloc(options->headers,
		(options->header_count+1)*sizeof(*options->headers));
	if(!resized)return -1;
	options->headers=resized;
	if(!(options->headers[options->header_count]=strdup(header)))return -1;
	options->header_count++;
	return 0;
}

static void wget_options_free(wget_options*options){
	for(size_t index=0;index<options->header_count;index++)
		free(options->headers[index]);
	free(options->headers);
	free(options->post_body);
}

static int wget_read_file(const char*path,unsigned char**content,size_t*length){
	unsigned char*buffer=NULL;
	size_t capacity=16384,used=0;
	int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return -1;
	if(!(buffer=malloc(capacity+1))){close(fd);return -1;}
	for(;;){
		ssize_t got;
		if(used==capacity){
			unsigned char*resized;
			if(capacity>=16U*1024U*1024U){errno=EFBIG;goto fail;}
			capacity*=2U;
			if(capacity>16U*1024U*1024U)capacity=16U*1024U*1024U;
			if(!(resized=realloc(buffer,capacity+1)))goto fail;
			buffer=resized;
		}
		got=read(fd,buffer+used,capacity-used);
		if(got<0&&errno==EINTR)continue;
		if(got<0)goto fail;
		if(!got)break;
		used+=(size_t)got;
	}
	close(fd),buffer[used]=0;
	*content=buffer,*length=used;
	return 0;
fail:
	{
		int saved=errno;
		close(fd),free(buffer),errno=saved;
		return -1;
	}
}

#if 0
static void wget_url_free(wget_url*url){
	if(!url)return;
	free(url->host),free(url->path);
	memzero(url,sizeof(*url));
}

static int wget_parse_port(const char*text,size_t length,uint16_t*port){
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

static int wget_url_parse(const char*text,wget_url*url){
	const char*scheme_end,*authority,*authority_end,*host_start,*host_end;
	const char*port_start=NULL,*path_start,*fragment;
	size_t scheme_length,host_length,path_length;
	bool tls;
	uint16_t port;
	char*path=NULL;
	if(!text||!url||!wget_uri_safe(text)){errno=EINVAL;return -1;}
	memzero(url,sizeof(*url));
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
		url->ipv6_literal=true;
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
	if(port_start&&wget_parse_port(port_start,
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
		if(path){path[0]='/';memcpy(path+1,path_start,path_length);path[path_length+1]=0;}
	}else path=strndup(path_start,path_length);
	if(!path){wget_url_free(url);return -1;}
	url->path=path,url->port=port,url->tls=tls;
	return 0;
}

static int wget_url_origin(const wget_url*url,char**origin){
	bool default_port=url->port==(url->tls?443U:80U);
	if(url->ipv6_literal)return asprintf(origin,default_port?"%s://[%s]":
		"%s://[%s]:%u",url->tls?"https":"http",url->host,
		(unsigned)url->port)<0?-1:0;
	return asprintf(origin,default_port?"%s://%s":"%s://%s:%u",
		url->tls?"https":"http",url->host,(unsigned)url->port)<0?-1:0;
}

static int wget_redirect_url(
	const wget_url*base,const char*location,wget_url*redirect
){
	char*absolute=NULL,*origin=NULL,*path=NULL;
	const char*query,*scheme,*delimiter;
	int result=-1;
	if(!location||!wget_text_safe(location)){errno=EPROTO;return -1;}
	while(*location==' '||*location=='\t')location++;
	if(wget_url_origin(base,&origin)<0)return -1;
	if(location[0]=='/'&&location[1]=='/'){
		if(asprintf(&absolute,"%s:%s",base->tls?"https":"http",location)<0)
			goto done;
	}else if(location[0]=='/'){
		if(asprintf(&absolute,"%s%s",origin,location)<0)goto done;
	}else if(location[0]=='?'){
		query=strchr(base->path,'?');
		if(!(path=strndup(base->path,query?(size_t)(query-base->path):
			strlen(base->path))))goto done;
		if(asprintf(&absolute,"%s%s%s",origin,path,location)<0)goto done;
	}else if(!location[0]||location[0]=='#'){
		if(asprintf(&absolute,"%s%s%s",origin,base->path,location)<0)goto done;
	}else if((scheme=strstr(location,"://"))&&
	         (!(delimiter=strpbrk(location,"/?#"))||scheme<delimiter)){
		free(origin);
		return wget_url_parse(location,redirect);
	}else{
		char*slash;
		query=strchr(base->path,'?');
		if(!(path=strndup(base->path,query?(size_t)(query-base->path):
			strlen(base->path))))goto done;
		slash=strrchr(path,'/');
		if(slash)slash[1]=0;
		else strlcpy(path,"/",strlen(path)+1);
		if(asprintf(&absolute,"%s%s%s",origin,path,location)<0)goto done;
	}
	result=wget_url_parse(absolute,redirect);
done:
	free(path),free(origin),free(absolute);
	return result;
}


static int wget_wait(int fd,short events,uint32_t timeout){
	uint64_t deadline=wget_now_ms()+(uint64_t)timeout;
	for(;;){
		struct pollfd descriptor={.fd=fd,.events=events};
		uint64_t now=wget_now_ms(),remaining;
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

static int wget_socket_error(int fd){
	int error=0;
	socklen_t length=sizeof(error);
	if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&length)<0)return errno;
	return error;
}

static int wget_connect_socket(
	const wget_url*url,const wget_options*options
){
	struct addrinfo hints={
		.ai_family=options->family,.ai_socktype=SOCK_STREAM,
		.ai_protocol=IPPROTO_TCP,.ai_flags=AI_NUMERICSERV,
	},*addresses=NULL;
	char service[8];
	int lookup,last_error=EHOSTUNREACH;
	snprintf(service,sizeof(service),"%u",(unsigned)url->port);
	lookup=getaddrinfo(url->host,service,&hints,&addresses);
	if(lookup){net_error("%s: %s",url->host,gai_strerror(lookup));return -1;}
	for(struct addrinfo*at=addresses;at;at=at->ai_next){
		int fd,result,error;
		if(at->ai_family!=AF_INET&&at->ai_family!=AF_INET6)continue;
		fd=socket(at->ai_family,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,
			IPPROTO_TCP);
		if(fd<0){last_error=errno;continue;}
		result=connect(fd,at->ai_addr,at->ai_addrlen);
		if(result<0&&errno!=EINPROGRESS&&errno!=EALREADY&&errno!=EAGAIN){
			last_error=errno;close(fd);continue;
		}
		if(result<0&&wget_wait(fd,POLLOUT,options->connect_timeout)<0){
			last_error=errno;close(fd);continue;
		}
		error=wget_socket_error(fd);
		if(error){last_error=error;close(fd);continue;}
		freeaddrinfo(addresses);
		return fd;
	}
	freeaddrinfo(addresses);
	errno=last_error;
	return -1;
}

static int wget_tls_send(void*private,const unsigned char*buffer,size_t length){
	wget_connection*connection=private;
	ssize_t sent=send(connection->fd,buffer,length,MSG_DONTWAIT|MSG_NOSIGNAL);
	if(sent>=0)return (int)sent;
	if(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK)
		return MBEDTLS_ERR_SSL_WANT_WRITE;
	if(errno==ECONNRESET||errno==EPIPE)return MBEDTLS_ERR_NET_CONN_RESET;
	return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int wget_tls_receive(void*private,unsigned char*buffer,size_t length){
	wget_connection*connection=private;
	ssize_t received=recv(connection->fd,buffer,length,MSG_DONTWAIT);
	if(received>=0)return (int)received;
	if(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK)
		return MBEDTLS_ERR_SSL_WANT_READ;
	if(errno==ECONNRESET)return MBEDTLS_ERR_NET_CONN_RESET;
	return MBEDTLS_ERR_NET_RECV_FAILED;
}

static void wget_tls_error(const char*operation,int error){
	char message[192];
	mbedtls_strerror(error,message,sizeof(message));
	net_error("TLS %s failed: -0x%04x: %s",operation,
		(unsigned)(-error),message);
}

static int wget_read_file(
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
			if(capacity>=WGET_CA_LIMIT){errno=EFBIG;goto fail;}
			capacity*=2;
			if(capacity>WGET_CA_LIMIT)capacity=WGET_CA_LIMIT;
			if(!(resized=realloc(buffer,capacity+1)))goto fail;
			buffer=resized;
		}
		length=read(fd,buffer+used,capacity-used);
		if(length<0&&errno==EINTR)continue;
		if(length<0)goto fail;
		if(!length)break;
		used+=(size_t)length;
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

static int wget_tls_load_ca(wget_tls*tls,const char*path){
	unsigned char*content;
	size_t length;
	int result;
	if(wget_read_file(path,&content,&length)<0)return -1;
	result=mbedtls_x509_crt_parse(&tls->ca,content,
		memmem(content,length,"-----BEGIN CERTIFICATE-----",27)?length+1:length);
	free(content);
	if(result<0){wget_tls_error("CA parse",result);errno=EINVAL;return -1;}
	return 0;
}

static int wget_tls_init(wget_tls*tls,const wget_options*options){
	static const char*const defaults[]={
		"/etc/ssl/certs/ca-certificates.crt","/etc/ssl/cert.pem",
		"/etc/pki/tls/certs/ca-bundle.crt",NULL,
	};
	static const unsigned char personalization[]="AuxiliaryOS wget";
	int result;
	if(tls->ready)return 0;
	if(!tls->initialized){
		mbedtls_entropy_init(&tls->entropy);
		mbedtls_ctr_drbg_init(&tls->drbg);
		mbedtls_x509_crt_init(&tls->ca);
		mbedtls_ssl_config_init(&tls->config);
		tls->initialized=true;
	}
	if(psa_crypto_init()!=PSA_SUCCESS){net_error("cannot initialize PSA crypto");return -1;}
	tls->psa_ready=true;
	result=mbedtls_ctr_drbg_seed(&tls->drbg,mbedtls_entropy_func,&tls->entropy,
		personalization,sizeof(personalization)-1);
	if(result){wget_tls_error("random initialization",result);return -1;}
	if(!options->no_check_certificate){
		if(options->ca_file){
			if(wget_tls_load_ca(tls,options->ca_file)<0){
				net_perror(options->ca_file);return -1;
			}
		}else{
			bool loaded=false;
			for(size_t index=0;defaults[index];index++)
				if(wget_tls_load_ca(tls,defaults[index])==0){loaded=true;break;}
			if(!loaded){
				net_error("no CA certificate bundle found; use --ca-certificate");
				return -1;
			}
		}
	}
	result=mbedtls_ssl_config_defaults(&tls->config,MBEDTLS_SSL_IS_CLIENT,
		MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT);
	if(result){wget_tls_error("configuration",result);return -1;}
	mbedtls_ssl_conf_rng(&tls->config,mbedtls_ctr_drbg_random,&tls->drbg);
	mbedtls_ssl_conf_authmode(&tls->config,options->no_check_certificate?
		MBEDTLS_SSL_VERIFY_NONE:MBEDTLS_SSL_VERIFY_REQUIRED);
	if(!options->no_check_certificate)
		mbedtls_ssl_conf_ca_chain(&tls->config,&tls->ca,NULL);
	tls->ready=true;
	return 0;
}

static void wget_tls_free(wget_tls*tls){
	if(!tls->initialized)return;
	mbedtls_ssl_config_free(&tls->config);
	mbedtls_x509_crt_free(&tls->ca);
	mbedtls_ctr_drbg_free(&tls->drbg);
	mbedtls_entropy_free(&tls->entropy);
	if(tls->psa_ready)mbedtls_psa_crypto_free();
	memzero(tls,sizeof(*tls));
}

static int wget_connection_open(
	wget_connection*connection,const wget_url*url,const wget_options*options,
	wget_tls*tls
){
	int result;
	memzero(connection,sizeof(*connection));
	connection->fd=-1;
	connection->timeout=options->read_timeout;
	if((connection->fd=wget_connect_socket(url,options))<0){
		net_perror(url->host);return -1;
	}
	if(!url->tls)return 0;
	if(wget_tls_init(tls,options)<0)goto fail;
	mbedtls_ssl_init(&connection->ssl);
	connection->tls=true;
	if((result=mbedtls_ssl_setup(&connection->ssl,&tls->config))!=0||
	   (result=mbedtls_ssl_set_hostname(&connection->ssl,url->host))!=0){
		wget_tls_error("setup",result);goto fail;
	}
	mbedtls_ssl_set_bio(&connection->ssl,connection,
		wget_tls_send,wget_tls_receive,NULL);
	for(;;){
		result=mbedtls_ssl_handshake(&connection->ssl);
		if(!result)break;
		if(result==MBEDTLS_ERR_SSL_WANT_READ){
			if(wget_wait(connection->fd,POLLIN,options->connect_timeout)<0)goto fail_io;
			continue;
		}
		if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
			if(wget_wait(connection->fd,POLLOUT,options->connect_timeout)<0)goto fail_io;
			continue;
		}
		wget_tls_error("handshake",result);
		if(!options->no_check_certificate){
			uint32_t flags=mbedtls_ssl_get_verify_result(&connection->ssl);
			char details[512];
			if(flags&&mbedtls_x509_crt_verify_info(details,sizeof(details),"",flags)>0)
				net_error("certificate verification: %s",details);
		}
		goto fail;
	}
	return 0;
fail_io:
	net_perror("TLS handshake");
fail:
	if(connection->tls)mbedtls_ssl_free(&connection->ssl);
	close(connection->fd);
	connection->fd=-1,connection->tls=false;
	return -1;
}

static void wget_connection_close(wget_connection*connection){
	if(connection->fd<0)return;
	if(connection->tls){
		(void)mbedtls_ssl_close_notify(&connection->ssl);
		mbedtls_ssl_free(&connection->ssl);
	}
	close(connection->fd);
	connection->fd=-1,connection->tls=false;
}

static ssize_t wget_connection_read(
	wget_connection*connection,void*buffer,size_t length
){
	for(;;){
		int result;
		ssize_t received;
		if(connection->tls){
			result=mbedtls_ssl_read(&connection->ssl,buffer,length);
			if(result>=0)return result;
			if(result==MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)return 0;
			if(result==MBEDTLS_ERR_SSL_WANT_READ){
				if(wget_wait(connection->fd,POLLIN,connection->timeout)<0)return -1;
				continue;
			}
			if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
				if(wget_wait(connection->fd,POLLOUT,connection->timeout)<0)return -1;
				continue;
			}
			wget_tls_error("read",result);errno=EIO;return -1;
		}
		received=recv(connection->fd,buffer,length,MSG_DONTWAIT);
		if(received>=0)return received;
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK){
			if(wget_wait(connection->fd,POLLIN,connection->timeout)<0)return -1;
			continue;
		}
		return -1;
	}
}

static int wget_connection_write(
	wget_connection*connection,const void*buffer,size_t length
){
	const unsigned char*at=buffer;
	while(length){
		int result;
		ssize_t sent;
		if(connection->tls){
			result=mbedtls_ssl_write(&connection->ssl,at,length);
			if(result>0)sent=result;
			else if(result==MBEDTLS_ERR_SSL_WANT_READ){
				if(wget_wait(connection->fd,POLLIN,connection->timeout)<0)return -1;
				continue;
			}else if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
				if(wget_wait(connection->fd,POLLOUT,connection->timeout)<0)return -1;
				continue;
			}else {wget_tls_error("write",result);errno=EIO;return -1;}
		}else{
			sent=send(connection->fd,at,length,MSG_DONTWAIT|MSG_NOSIGNAL);
			if(sent<0&&errno==EINTR)continue;
			if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
				if(wget_wait(connection->fd,POLLOUT,connection->timeout)<0)return -1;
				continue;
			}
			if(sent<0)return -1;
		}
		if(!sent){errno=EPIPE;return -1;}
		at+=(size_t)sent,length-=(size_t)sent;
	}
	return 0;
}

static ssize_t wget_reader_read(wget_reader*reader,void*buffer,size_t length){
	unsigned char*out=buffer;
	size_t copied=0;
	while(length){
		if(reader->offset<reader->length){
			size_t chunk=MIN(length,reader->length-reader->offset);
			memcpy(out+copied,reader->data+reader->offset,chunk);
			reader->offset+=chunk,copied+=chunk,length-=chunk;
			continue;
		}
		if(copied)break;
		return wget_connection_read(reader->connection,buffer,length);
	}
	return (ssize_t)copied;
}

static int wget_reader_exact(wget_reader*reader,void*buffer,size_t length){
	unsigned char*out=buffer;
	size_t done=0;
	while(done<length){
		ssize_t received=wget_reader_read(reader,out+done,length-done);
		if(received<0)return -1;
		if(!received){errno=ECONNRESET;return -1;}
		done+=(size_t)received;
	}
	return 0;
}

static int wget_reader_line(wget_reader*reader,char*line,size_t capacity){
	size_t used=0;
	if(!capacity){errno=EINVAL;return -1;}
	for(;;){
		unsigned char*newline;
		size_t available,chunk;
		if(reader->offset==reader->length){
			ssize_t received=wget_connection_read(reader->connection,
				reader->data,sizeof(reader->data));
			if(received<0)return -1;
			if(!received){errno=ECONNRESET;return -1;}
			reader->offset=0,reader->length=(size_t)received;
		}
		available=reader->length-reader->offset;
		newline=memchr(reader->data+reader->offset,'\n',available);
		chunk=newline?(size_t)(newline-(reader->data+reader->offset))+1:available;
		if(used+chunk>=capacity){errno=EMSGSIZE;return -1;}
		memcpy(line+used,reader->data+reader->offset,chunk);
		reader->offset+=chunk,used+=chunk;
		if(!newline)continue;
		used--;
		if(used&&line[used-1]=='\r')used--;
		for(size_t index=0;index<used;index++)
			if(!line[index]||line[index]=='\r'||
			   (((unsigned char)line[index]<0x20&&line[index]!='\t')||
			    (unsigned char)line[index]==0x7f)){
				errno=EPROTO;
				return -1;
			}
		line[used]=0;
		return (int)used;
	}
}

static char*wget_trim(char*text){
	char*end;
	while(*text==' '||*text=='\t')text++;
	end=text+strlen(text);
	while(end>text&&(end[-1]==' '||end[-1]=='\t'))*--end=0;
	return text;
}

static int wget_parse_decimal(const char**cursor,uint64_t*value);

static int wget_parse_content_length(const char*text,uint64_t*value){
	const char*at=text;
	if(wget_parse_decimal(&at,value)<0)return -1;
	while(*at==' '||*at=='\t')at++;
	return *at?-1:0;
}

static int wget_parse_decimal(const char**cursor,uint64_t*value){
	const char*at=*cursor;
	uint64_t parsed=0;
	if(!isdigit((unsigned char)*at))return -1;
	do{
		unsigned digit=(unsigned)(*at-'0');
		if(parsed>(UINT64_MAX-digit)/10U)return -1;
		parsed=parsed*10U+digit;
		at++;
	}while(isdigit((unsigned char)*at));
	*cursor=at;
	*value=parsed;
	return 0;
}

static int wget_parse_content_range(
	const char*text,bool*satisfied,uint64_t*start,uint64_t*end
){
	const char*at=text;
	uint64_t first,last,complete=0;
	bool complete_known;
	if(strncasecmp(at,"bytes",5)||!isspace((unsigned char)at[5]))return -1;
	at+=5;
	while(*at==' '||*at=='\t')at++;
	if(*at=='*'){
		at++;
		if(*at++!='/')return -1;
		if(wget_parse_decimal(&at,&complete)<0)return -1;
		while(*at==' '||*at=='\t')at++;
		if(*at)return -1;
		*satisfied=false;
		*start=*end=0;
		return 0;
	}
	if(wget_parse_decimal(&at,&first)<0||*at++!='-'||
	   wget_parse_decimal(&at,&last)<0||last<first||*at++!='/')return -1;
	complete_known=*at!='*';
	if(complete_known){
		if(wget_parse_decimal(&at,&complete)<0||last>=complete)return -1;
	}else at++;
	while(*at==' '||*at=='\t')at++;
	if(*at)return -1;
	*satisfied=true;
	*start=first;
	*end=last;
	return 0;
}

static bool wget_header_name(const char*name){
	if(!*name)return false;
	for(;*name;name++){
		unsigned char value=(unsigned char)*name;
		if(isalnum(value)||strchr("!#$%&'*+-.^_`|~",value))continue;
		return false;
	}
	return true;
}

static int wget_transfer_encoding(const char*text,bool*chunked){
	const char*at=text;
	unsigned tokens=0;
	while(*at){
		const char*start;
		size_t length;
		while(*at==' '||*at=='\t')at++;
		if(!*at)break;
		start=at;
		while(*at&&*at!=',')at++;
		length=(size_t)(at-start);
		while(length&&(start[length-1]==' '||start[length-1]=='\t'))length--;
		if(length!=7||strncasecmp(start,"chunked",7)||tokens)return -1;
		tokens++;
		if(*at==',')at++;
	}
	if(tokens!=1)return -1;
	*chunked=true;
	return 0;
}

static int wget_response_read(
	wget_reader*reader,wget_response*response,const wget_options*options
){
	char*line=reader->line;
	unsigned informational=0;
	for(;;){
		size_t total;
		int length=wget_reader_line(reader,line,WGET_BUFFER_SIZE);
		if(length<0)return -1;
		total=(size_t)length+2;
		if(options->server_response)fprintf(stderr,"  %s\n",line);
		if(length<12||strncmp(line,"HTTP/1.",7)||
		   (line[7]!='0'&&line[7]!='1')||line[8]!=' '||
		   !isdigit((unsigned char)line[9])||
		   !isdigit((unsigned char)line[10])||
		   !isdigit((unsigned char)line[11])||
		   (length>12&&line[12]!=' ')){errno=EPROTO;return -1;}
		response->status=(unsigned)(line[9]-'0')*100U+
			(unsigned)(line[10]-'0')*10U+(unsigned)(line[11]-'0');
		for(;;){
			char*colon,*name,*value;
			length=wget_reader_line(reader,line,WGET_BUFFER_SIZE);
			if(length<0)return -1;
			total+=(size_t)length+2;
			if(total>WGET_HEADER_LIMIT){errno=EMSGSIZE;return -1;}
			if(options->server_response)fprintf(stderr,"  %s\n",line);
			if(!length)break;
			if((line[0]==' '||line[0]=='\t')||!(colon=strchr(line,':'))){
				errno=EPROTO;return -1;
			}
			*colon=0,name=line,value=wget_trim(colon+1);
			if(!wget_header_name(name)){errno=EPROTO;return -1;}
			if(!strcasecmp(name,"Location")){
				char*copy=strdup(value);
				if(!copy)return -1;
				free(response->location),response->location=copy;
			}else if(!strcasecmp(name,"Content-Length")){
				uint64_t parsed;
				if(wget_parse_content_length(value,&parsed)<0||
				   (response->have_content_length&&response->content_length!=parsed)){
					errno=EPROTO;return -1;
				}
				response->content_length=parsed,response->have_content_length=true;
			}else if(!strcasecmp(name,"Content-Range")){
				uint64_t start,end;
				bool satisfied;
				if(wget_parse_content_range(value,&satisfied,&start,&end)<0||
				   (response->have_content_range&&
				    (response->content_range_satisfied!=satisfied||
				     response->content_range_start!=start||
				     response->content_range_end!=end))){
					errno=EPROTO;return -1;
				}
				response->content_range_start=start;
				response->content_range_end=end;
				response->content_range_satisfied=satisfied;
				response->have_content_range=true;
			}else if(!strcasecmp(name,"Transfer-Encoding")){
				if(response->chunked||
				   wget_transfer_encoding(value,&response->chunked)<0){
					errno=EPROTO;return -1;
				}
			}
		}
		if(response->status<100||response->status>=200||response->status==101)
			return 0;
		if(++informational>8){errno=EPROTO;return -1;}
		free(response->location);
		response->location=NULL;
		response->content_length=0;
		response->content_range_start=0;
		response->content_range_end=0;
		response->chunked=false;
		response->have_content_length=false;
		response->have_content_range=false;
		response->content_range_satisfied=false;
	}
}

static int wget_write_all(int fd,const void*buffer,size_t length){
	const unsigned char*at=buffer;
	while(length){
		ssize_t written=write(fd,at,length);
		if(written<0&&errno==EINTR)continue;
		if(written<0)return -1;
		if(!written){errno=EIO;return -1;}
		at+=(size_t)written,length-=(size_t)written;
	}
	return 0;
}

static int wget_copy_exact(wget_reader*reader,int output,uint64_t length){
	unsigned char*buffer=(unsigned char*)reader->line;
	while(length){
		size_t wanted=length>WGET_BUFFER_SIZE?WGET_BUFFER_SIZE:(size_t)length;
		ssize_t received=wget_reader_read(reader,buffer,wanted);
		if(received<0)return -1;
		if(!received){errno=ECONNRESET;return -1;}
		if(output>=0&&wget_write_all(output,buffer,(size_t)received)<0)return -1;
		length-=(uint64_t)received;
	}
	return 0;
}

static int wget_chunk_size(const char*line,uint64_t*size){
	uint64_t value=0;
	unsigned digits=0;
	for(;*line&&*line!=';'&&*line!=' '&&*line!='\t';line++){
		unsigned digit;
		if(*line>='0'&&*line<='9')digit=(unsigned)(*line-'0');
		else if(*line>='a'&&*line<='f')digit=(unsigned)(*line-'a'+10);
		else if(*line>='A'&&*line<='F')digit=(unsigned)(*line-'A'+10);
		else return -1;
		if(value>(UINT64_MAX-digit)/16U)return -1;
		value=value*16U+digit,digits++;
	}
	if(!digits)return -1;
	while(*line==' '||*line=='\t')line++;
	if(*line&&*line!=';')return -1;
	*size=value;
	return 0;
}

static int wget_copy_chunked(
	wget_reader*reader,int output,const wget_options*options
){
	char*line=reader->line;
	unsigned char ending[2];
	for(;;){
		uint64_t size;
		if(wget_reader_line(reader,line,WGET_BUFFER_SIZE)<0||
		   wget_chunk_size(line,&size)<0){errno=EPROTO;return -1;}
		if(!size){
			size_t total=0;
			for(;;){
				int length=wget_reader_line(reader,line,WGET_BUFFER_SIZE);
				char*colon;
				if(length<0)return -1;
				total+=(size_t)length+2;
				if(total>WGET_HEADER_LIMIT){errno=EMSGSIZE;return -1;}
				if(options->server_response&&length)fprintf(stderr,"  %s\n",line);
				if(!length)return 0;
				if(line[0]==' '||line[0]=='\t'||!(colon=strchr(line,':'))){
					errno=EPROTO;return -1;
				}
				*colon=0;
				if(!wget_header_name(line)){errno=EPROTO;return -1;}
			}
		}
		if(wget_copy_exact(reader,output,size)<0)return -1;
		if(wget_reader_exact(reader,ending,sizeof(ending))<0||
		   ending[0]!='\r'||ending[1]!='\n'){errno=EPROTO;return -1;}
	}
}

static int wget_copy_to_eof(wget_reader*reader,int output){
	unsigned char*buffer=(unsigned char*)reader->line;
	for(;;){
		ssize_t received=wget_reader_read(reader,buffer,WGET_BUFFER_SIZE);
		if(received<0)return -1;
		if(!received)return 0;
		if(output>=0&&wget_write_all(output,buffer,(size_t)received)<0)return -1;
	}
}

#endif

typedef http_url wget_url;
typedef http_tls wget_tls;
typedef http_connection wget_connection;
typedef http_reader wget_reader;
typedef http_response wget_response;

typedef struct wget_target{
	int dirfd;
	char*name;
}wget_target;

#define wget_url_parse http_url_parse
#define wget_url_free http_url_free
#define wget_redirect_url http_redirect_url
#define wget_response_read http_response_read
#define wget_connection_close http_connection_close
#define wget_tls_free http_tls_free
#define wget_copy_exact http_copy_exact
#define wget_copy_chunked http_copy_chunked
#define wget_copy_to_eof http_copy_to_eof

static void wget_target_free(wget_target*target){
	if(!target)return;
	if(target->dirfd>=0)close(target->dirfd);
	free(target->name);
	target->dirfd=-1,target->name=NULL;
}

static int wget_open_directory(const char*path,bool create){
	const char*at=path;
	int dir,next;
	if(!path||!*path){errno=EINVAL;return -1;}
	dir=open(path[0]=='/'?"/":".",O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
	if(dir<0)return -1;
	if(!strcmp(path,"."))return dir;
	while(*at){
		char component[256];
		const char*slash;
		struct stat info;
		size_t length;
		while(*at=='/')at++;
		if(!*at)break;
		slash=strchr(at,'/');
		length=slash?(size_t)(slash-at):strlen(at);
		if(!length||length>=sizeof(component)||(length==2&&
			!strncmp(at,"..",2))){
			errno=EACCES;goto fail;
		}
		if(length==1&&!strncmp(at,".",1)){
			at=slash?slash+1:at+length;
			continue;
		}
		memcpy(component,at,length),component[length]=0;
		if(fstatat(dir,component,&info,AT_SYMLINK_NOFOLLOW)<0){
			if(!create||errno!=ENOENT)goto fail;
			if(mkdirat(dir,component,0777)<0&&errno!=EEXIST)goto fail;
			if(fstatat(dir,component,&info,AT_SYMLINK_NOFOLLOW)<0)goto fail;
		}
		if(!S_ISDIR(info.st_mode)){errno=ELOOP;goto fail;}
		if((next=openat(dir,component,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)
			goto fail;
		close(dir),dir=next,at=slash?slash+1:at+length;
	}
	return dir;
fail:
	{int saved=errno;close(dir);errno=saved;}
	return -1;
}

static int wget_target_open(const char*path,wget_target*target){
	const char*slash;
	char*parent=NULL;
	if(!path||!target||!path[0]){errno=EINVAL;return -1;}
	target->dirfd=-1,target->name=NULL;
	if(!strcmp(path,"-")){
		if(!(target->name=strdup(path)))return -1;
		return 0;
	}
	slash=strrchr(path,'/');
	if(slash){
		if(!slash[1]||!strcmp(slash+1,".")||!strcmp(slash+1,".."))goto invalid;
		if(slash==path)parent=strdup("/");
		else if(!(parent=strndup(path,(size_t)(slash-path))))return -1;
		target->name=strdup(slash+1);
	}else{
		if(!strcmp(path,".")||!strcmp(path,".."))goto invalid;
		parent=strdup(".");
		target->name=strdup(path);
	}
	if(!target->name||!target->name[0])goto failed;
	if((target->dirfd=wget_open_directory(parent,false))<0)goto failed;
	free(parent);
	return 0;
invalid:
	errno=EACCES;
failed:
	{int saved=errno;free(parent);wget_target_free(target);errno=saved;}
	return -1;
}

static int wget_target_name(const wget_target*target,const char*suffix,char**name){
	if(!target||target->dirfd<0||!target->name||!name){errno=EINVAL;return -1;}
	return asprintf(name,"%s%s",target->name,suffix)<0?-1:0;
}

static int wget_stat_regular(const wget_target*target,const char*name,struct stat*info){
	struct stat current;
	if(!info)info=&current;
	if(fstatat(target->dirfd,name,info,AT_SYMLINK_NOFOLLOW)<0)return -1;
	if(!S_ISREG(info->st_mode)||info->st_nlink!=1||info->st_uid!=geteuid()){
		errno=ELOOP;return -1;
	}
	return 0;
}

static int wget_open_regular(const wget_target*target,const char*name,int flags,
	struct stat*info){
	struct stat before,after;
	int fd;
	if(wget_stat_regular(target,name,&before)<0)return -1;
	if((fd=openat(target->dirfd,name,flags|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK))<0)return -1;
	if(fstat(fd,&after)<0||!S_ISREG(after.st_mode)||after.st_nlink!=1||
		after.st_uid!=geteuid()||after.st_dev!=before.st_dev||after.st_ino!=before.st_ino){
		int saved=errno?errno:ELOOP;close(fd);errno=saved;return -1;
	}
	if(info)*info=after;
	return fd;
}

static int wget_parse_port(const char*text,size_t length,uint16_t*port){
	uint32_t value=0;
	if(!length)return -1;
	for(size_t index=0;index<length;index++){
		if(text[index]<'0'||text[index]>'9'||value>UINT16_MAX/10U)return -1;
		value=value*10U+(uint32_t)(text[index]-'0');
		if(value>UINT16_MAX)return -1;
	}
	if(!value)return -1;
	*port=(uint16_t)value;
	return 0;
}

static bool wget_is_redirect(unsigned status){
	return status==301||status==302||status==303||status==307||status==308;
}

static char*wget_filename(const wget_url*url){
	const char*start=strrchr(url->path,'/'),*end=strchr(url->path,'?');
	size_t length;
	start=start?start+1:url->path;
	if(!end||end<start)end=url->path+strlen(url->path);
	length=(size_t)(end-start);
	return length?strndup(start,length):strdup("index.html");
}

static char*wget_output_name(const wget_url*url,const wget_options*options){
	char*name,*joined;
	if(options->output)return strdup(options->output);
	if(!(name=wget_filename(url)))return NULL;
	if(!options->directory_prefix||!strcmp(options->directory_prefix,"."))return name;
	if(asprintf(&joined,"%s%s%s",options->directory_prefix,
		options->directory_prefix[strlen(options->directory_prefix)-1]=='/'?"":"/",
		name)<0)joined=NULL;
	free(name);
	return joined;
}

#if 0
static int wget_request(
	wget_connection*connection,const wget_url*url,const wget_options*options,
	uint64_t resume_offset,bool send_post
){
	char*request=NULL;
	size_t length=0,capacity=0;
	bool default_port=url->port==(url->tls?443U:80U);
	int result=-1;
#define WGET_APPEND(...) do{ \
	char*part=NULL; \
	int part_length=asprintf(&part,__VA_ARGS__); \
	if(part_length<0)goto done; \
	if(length+(size_t)part_length+1>capacity){ \
		size_t next=capacity?capacity:512; \
		char*resized; \
		while(next<length+(size_t)part_length+1)next*=2; \
		if(!(resized=realloc(request,next))){free(part);goto done;} \
		request=resized,capacity=next; \
	} \
	memcpy(request+length,part,(size_t)part_length); \
	length+=(size_t)part_length,request[length]=0; \
	free(part); \
}while(0)
	WGET_APPEND("%s %s HTTP/1.1\r\n",options->spider?"HEAD":
		send_post?"POST":"GET",url->path);
	if(url->ipv6_literal)WGET_APPEND(default_port?"Host: [%s]\r\n":
		"Host: [%s]:%u\r\n",url->host,(unsigned)url->port);
	else WGET_APPEND(default_port?"Host: %s\r\n":"Host: %s:%u\r\n",
		url->host,(unsigned)url->port);
	WGET_APPEND("User-Agent: %s\r\n",options->user_agent);
	WGET_APPEND("Accept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n");
	if(resume_offset)WGET_APPEND("Range: bytes=%llu-\r\n",
		(unsigned long long)resume_offset);
	if(send_post)WGET_APPEND("Content-Type: application/x-www-form-urlencoded\r\n"
		"Content-Length: %zu\r\n",options->post_length);
	for(size_t index=0;index<options->header_count;index++)
		WGET_APPEND("%s\r\n",options->headers[index]);
	WGET_APPEND("\r\n");
	if(send_post&&options->post_length){
		char*resized;
		if(options->post_length>SIZE_MAX-length-1)goto done;
		if(length+options->post_length+1>capacity){
			size_t next=length+options->post_length+1;
			if(!(resized=realloc(request,next)))goto done;
			request=resized,capacity=next;
		}
		memcpy(request+length,options->post_body,options->post_length);
		length+=options->post_length,request[length]=0;
	}
	result=wget_connection_write(connection,request,length);
done:
	free(request);
	return result;
#undef WGET_APPEND
}

static bool wget_is_redirect(unsigned status){
	return status==301||status==302||status==303||status==307||status==308;
}

#endif

typedef struct wget_ftp_url{
	char*host;
	char*user;
	char*password;
	char*path;
	uint16_t port;
}wget_ftp_url;

static void wget_ftp_url_free(wget_ftp_url*url){
	free(url->host),free(url->user),free(url->password),free(url->path);
	memzero(url,sizeof(*url));
}

static int wget_hex_digit(unsigned char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static char*wget_percent_decode(const char*text,size_t length){
	char*decoded=malloc(length+1);
	size_t input=0,output=0;
	if(!decoded)return NULL;
	while(input<length){
		unsigned char value=(unsigned char)text[input++];
		if(value=='%'){
			int high,low;
			if(input+2>length||(high=wget_hex_digit((unsigned char)text[input]))<0||
			   (low=wget_hex_digit((unsigned char)text[input+1]))<0){
				free(decoded);errno=EINVAL;return NULL;
			}
			value=(unsigned char)((high<<4)|low),input+=2;
		}
		if(!value||value=='\r'||value=='\n'){
			free(decoded);errno=EINVAL;return NULL;
		}
		decoded[output++]=(char)value;
	}
	decoded[output]=0;
	return decoded;
}

static int wget_ftp_url_parse(const char*text,wget_ftp_url*url){
	const char*authority=text+6,*authority_end,*path_start,*fragment;
	const char*host_start,*host_end,*userinfo,*colon=NULL;
	size_t path_length;
	memzero(url,sizeof(*url));
	url->port=21;
	authority_end=authority+strcspn(authority,"/?#");
	if(authority_end==authority){errno=EINVAL;return -1;}
	userinfo=memchr(authority,'@',(size_t)(authority_end-authority));
	if(userinfo){
		const char*separator=memchr(authority,':',(size_t)(userinfo-authority));
		size_t user_length=separator?(size_t)(separator-authority):
			(size_t)(userinfo-authority);
		if(!user_length||!(url->user=wget_percent_decode(authority,user_length)))
			goto failed;
		if(separator&&!(url->password=wget_percent_decode(separator+1,
			(size_t)(userinfo-separator-1))))goto failed;
		host_start=userinfo+1;
	}else host_start=authority;
	if(host_start>=authority_end)goto invalid;
	if(*host_start=='['){
		host_start++;
		host_end=memchr(host_start,']',(size_t)(authority_end-host_start));
		if(!host_end||host_end==host_start)goto invalid;
		if(host_end+1<authority_end){
			if(host_end[1]!=':')goto invalid;
			colon=host_end+1;
		}
	}else{
		colon=memchr(host_start,':',(size_t)(authority_end-host_start));
		host_end=colon?colon:authority_end;
	}
	if(host_end==host_start||!(url->host=wget_percent_decode(
		host_start,(size_t)(host_end-host_start))))goto failed;
	if(colon&&wget_parse_port(colon+1,(size_t)(authority_end-colon-1),
		&url->port)<0)goto invalid;
	path_start=authority_end;
	fragment=strchr(path_start,'#');
	path_length=fragment?(size_t)(fragment-path_start):strlen(path_start);
	if(!path_length||!strcmp(path_start,"/"))goto invalid;
	if(!(url->path=wget_percent_decode(path_start,path_length)))goto failed;
	return 0;
invalid:
	errno=EINVAL;
failed:
	wget_ftp_url_free(url);
	return -1;
}

static int wget_fetch_ftp(const char*text,const wget_options*options){
	wget_ftp_url url;
	char port[8],*local=NULL,*name=NULL,*joined=NULL;
	char*arguments[18];
	int count=0,result;
	if(wget_ftp_url_parse(text,&url)<0){net_error("invalid FTP URL '%s'",text);return 1;}
	if(options->spider||options->post_body||options->header_count){
		net_error("HTTP request options cannot be used with an FTP URL");
		wget_ftp_url_free(&url);
		return 2;
	}
	if(options->output)local=strdup(options->output);
	else{
		const char*base=strrchr(url.path,'/');
		base=base?base+1:url.path;
		if(!*base)goto invalid;
		if(!(name=strdup(base)))goto failed;
		if(options->directory_prefix&&strcmp(options->directory_prefix,".")){
			if(asprintf(&joined,"%s%s%s",options->directory_prefix,
				options->directory_prefix[strlen(options->directory_prefix)-1]=='/'?"":"/",
				name)<0)goto failed;
			local=joined,joined=NULL;
		}else local=name,name=NULL;
	}
	if(!local)goto failed;
	snprintf(port,sizeof(port),"%u",(unsigned)url.port);
	arguments[count++]=(char*)"ftpget";
	if(options->continue_download)arguments[count++]=(char*)"-c";
	if(options->family==AF_INET)arguments[count++]=(char*)"-4";
	else if(options->family==AF_INET6)arguments[count++]=(char*)"-6";
	if(url.user){arguments[count++]=(char*)"-u";arguments[count++]=url.user;}
	if(url.password){arguments[count++]=(char*)"-p";arguments[count++]=url.password;}
	arguments[count++]=(char*)"-P";arguments[count++]=port;
	arguments[count++]=(char*)"--";
	arguments[count++]=url.host;
	arguments[count++]=local;
	arguments[count++]=url.path;
	arguments[count]=NULL;
	result=ftpget_main(count,arguments);
	free(local),free(name),free(joined),wget_ftp_url_free(&url);
	return result;
invalid:
	errno=EINVAL;
failed:
	net_perror("FTP URL");
	free(local),free(name),free(joined),wget_ftp_url_free(&url);
	return 1;
}

static int wget_url_key(const wget_url*url,char**key){
	char*origin=NULL;
	int result=http_url_origin(url,&origin);
	if(result<0)return -1;
	result=asprintf(key,"%s%s",origin,url->path);
	free(origin);
	return result<0?-1:0;
}

static int wget_parse_u64(const char*text,uint64_t*value){
	const char*at=text;
	uint64_t parsed=0;
	if(!text||!*text)return -1;
	for(;*at;at++){
		unsigned digit;
		if(*at<'0'||*at>'9')return -1;
		digit=(unsigned)(*at-'0');
		if(parsed>(UINT64_MAX-digit)/10U)return -1;
		parsed=parsed*10U+digit;
	}
	*value=parsed;
	return 0;
}

static int wget_hash_file(const wget_target*target,const char*name,
	uint64_t limit,char**hex){
	mbedtls_sha256_context*context=NULL;
	unsigned char*digest=NULL,*buffer=NULL;
	uint64_t left=limit;
	int fd=-1,result=-1;
	char*text=NULL;
	bool initialized=false;
	if(!(context=calloc(1,sizeof(*context)))||!(digest=malloc(32))||
		!(buffer=malloc(8192))||(fd=wget_open_regular(target,name,O_RDONLY,NULL))<0)
		goto done;
	mbedtls_sha256_init(context);
	initialized=true;
	if(mbedtls_sha256_starts(context,0)<0)goto done;
	for(;;){
		ssize_t got;
		size_t wanted=left>8192U?8192U:(size_t)left;
		if(!left)break;
		got=read(fd,buffer,wanted);
		if(got<0&&errno==EINTR)continue;
		if(got<=0||mbedtls_sha256_update(context,buffer,(size_t)got)<0)goto done;
		left-=(uint64_t)got;
	}
	if(mbedtls_sha256_finish(context,digest)<0||asprintf(&text,
		"%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x"
		"%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
		digest[0],digest[1],digest[2],digest[3],digest[4],digest[5],digest[6],digest[7],
		digest[8],digest[9],digest[10],digest[11],digest[12],digest[13],digest[14],digest[15],
		digest[16],digest[17],digest[18],digest[19],digest[20],digest[21],digest[22],digest[23],
		digest[24],digest[25],digest[26],digest[27],digest[28],digest[29],digest[30],digest[31])<0)
		goto done;
	*hex=text,text=NULL,result=0;
done:
	{int saved=errno;if(fd>=0)close(fd);if(initialized)mbedtls_sha256_free(context);
		free(context);free(digest);free(buffer);free(text);errno=saved;}
	return result;
}

static int wget_sync_directory(const wget_target*target){
	return fsync(target->dirfd);
}

static int wget_discard_resume(const wget_target*target,const char*part,
	const char*sidecar){
	int result=0;
	if(unlinkat(target->dirfd,part,0)<0&&errno!=ENOENT)result=-1;
	if(unlinkat(target->dirfd,sidecar,0)<0&&errno!=ENOENT)result=-1;
	if(!result&&wget_sync_directory(target)<0)result=-1;
	return result;
}

static int wget_read_resume(const wget_target*target,const wget_url*url,
	const wget_options*options,uint64_t*offset,uint64_t*total,char**etag,
	char**last_modified){
	char*sidecar=NULL,*part=NULL,*key=NULL,*content=NULL,*actual=NULL;
	char*line[6]={0};
	struct stat info,side_info;
	ssize_t got;
	int fd=-1,result=0;
	if(offset)*offset=0;
	if(total)*total=0;
	if(etag)*etag=NULL;
	if(last_modified)*last_modified=NULL;
	if(!options->continue_download||!target||target->dirfd<0||
		!offset||!total||!etag||!last_modified)return 0;
	if(wget_target_name(target,".part",&part)<0||
		wget_target_name(target,".etag",&sidecar)<0||wget_url_key(url,&key)<0)goto done;
	if(wget_stat_regular(target,part,&info)<0){
		if(errno==ENOENT){result=0;goto done;}
		goto done;
	}
	if(info.st_size<=0){
		if(wget_discard_resume(target,part,sidecar)<0)result=-1;
		else result=0;
		goto done;
	}
	if((fd=wget_open_regular(target,sidecar,O_RDONLY,&side_info))<0){
		if(errno==ENOENT){
			if(wget_discard_resume(target,part,sidecar)<0)result=-1;
			else result=0;
			goto done;
		}
		result=-1;goto done;
	}
	content=malloc(4096);
	if(!content){result=-1;goto done;}
	got=read(fd,content,4095);
	if(got<=0||got>=4095){errno=EPROTO;goto invalid_resume;}
	content[got]=0;
	for(size_t index=0;index<6;index++){
		line[index]=index?line[index-1]+strlen(line[index-1])+1:content;
			if(!line[index][0]){errno=EPROTO;goto invalid_resume;}
			if(index<5&&!(strchr(line[index],'\n'))){errno=EPROTO;goto invalid_resume;}
		if(index<5)*strchr(line[index],'\n')=0;
	}
	{
		char*end=strchr(line[5],'\n');
		if(end){
				if(end[1]){errno=EPROTO;goto invalid_resume;}
			*end=0;
		}
	}
	if(strcmp(line[0],key)||!http_etag_valid(line[1],true)||
		wget_parse_u64(line[2],total)<0||wget_parse_u64(line[3],offset)<0||
		!line[4][0]||!line[5][0]||*offset!=(uint64_t)info.st_size||!*total||
		*offset>=*total||strlen(line[5])!=64){errno=EPROTO;goto invalid_resume;}
	if(strcmp(line[4],"-")&&
		(strlen(line[4])>HTTP_ETAG_LIMIT||!wget_text_safe(line[4]))){
		errno=EPROTO;goto invalid_resume;
	}
	if(wget_hash_file(target,part,*offset,&actual)<0){result=-1;goto done;}
	if(strcmp(actual,line[5])){
		errno=EUCLEAN;goto invalid_resume;
	}
	*etag=strdup(line[1]);
	*last_modified=!strcmp(line[4],"-")?NULL:strdup(line[4]);
	if(!*etag||(!strcmp(line[4],"-")?false:!*last_modified)){result=-1;goto done;}
	result=0;
	goto done;
	invalid_resume:
	if(wget_discard_resume(target,part,sidecar)<0)result=-1;
	else{
		free(*etag);*etag=NULL;
		free(*last_modified);*last_modified=NULL;
		*offset=0;*total=0;
		result=0;
	}
	done:
	{int saved=errno;if(fd>=0)close(fd);free(sidecar);free(key);free(content);free(actual);
		if(result<0){free(*etag);*etag=NULL;free(*last_modified);*last_modified=NULL;
			*offset=0;*total=0;}errno=saved;}
	free(part);
	return result;
}

static int wget_store_resume(const wget_target*target,const wget_url*url,
	const http_response*response,uint64_t total,uint64_t offset,const char*digest){
	char*sidecar=NULL,*key=NULL,*temporary=NULL,*content=NULL;
	int fd=-1,result=-1;
	if(!target||target->dirfd<0||!response||!response->etag||
		response->etag_weak||!digest||wget_url_key(url,&key)<0){errno=EINVAL;goto done;}
	if(!http_etag_valid(response->etag,true)||
		(response->last_modified&&(!wget_text_safe(response->last_modified)||
		strlen(response->last_modified)>HTTP_ETAG_LIMIT))){errno=EPROTO;goto done;}
	if(wget_target_name(target,".etag",&sidecar)<0||
		asprintf(&temporary,"%s.tmp.%ld",sidecar,(long)getpid())<0)goto done;
	fd=openat(target->dirfd,temporary,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
	if(fd<0)goto done;
	if(asprintf(&content,"%s\n%s\n%llu\n%llu\n%s\n%s\n",key,response->etag,
		(unsigned long long)total,(unsigned long long)offset,
		response->last_modified?:"-",digest)<0||
		http_write_all(fd,content,strlen(content))<0||fchmod(fd,0600)<0||fsync(fd)<0||
		close(fd)<0)goto done;
	fd=-1;
	if(renameat(target->dirfd,temporary,target->dirfd,sidecar)<0||
		wget_sync_directory(target)<0)goto done;
	result=0;
done:
	{int saved=errno;
		if(fd>=0)close(fd);
		if(result<0&&temporary)unlinkat(target->dirfd,temporary,0);
		free(sidecar);free(key);free(temporary);free(content);errno=saved;}
	return result;
}

static int wget_remove_sidecar(const wget_target*target){
	char*sidecar=NULL;
	if(wget_target_name(target,".etag",&sidecar)<0)return -1;
	if(unlinkat(target->dirfd,sidecar,0)<0&&errno!=ENOENT){
		int saved=errno;free(sidecar);errno=saved;return -1;
	}
	free(sidecar);
	return 0;
}

static int wget_copy_file(int source,int destination,uint64_t length){
	unsigned char*buffer=malloc(8192);
	int result=0;
	if(!buffer)return -1;
	while(length){
		size_t wanted=length>8192U?8192U:(size_t)length;
		ssize_t got=read(source,buffer,wanted);
		if(got<0&&errno==EINTR)continue;
		if(got<=0||http_write_all(destination,buffer,(size_t)got)<0){result=-1;break;}
		length-=(uint64_t)got;
	}
	free(buffer);
	return result;
}

static int wget_open_output(const wget_target*target,uint64_t offset,bool append,
	int*output,char**temporary){
	char*path=NULL;
	int fd=-1,source=-1;
	struct stat existing;
	if(!target||!output||!temporary){errno=EINVAL;return -1;}
	*output=-1,*temporary=NULL;
	if(target->name&&!strcmp(target->name,"-")){
		*output=STDOUT_FILENO;
		return 0;
	}
	if(target->dirfd<0){errno=EINVAL;return -1;}
	if(fstatat(target->dirfd,target->name,&existing,AT_SYMLINK_NOFOLLOW)==0){
		if(!S_ISREG(existing.st_mode)||existing.st_nlink!=1||
			existing.st_uid!=geteuid()){errno=ELOOP;return -1;}
		errno=EEXIST;return -1;
	}else if(errno!=ENOENT)return -1;
	for(unsigned attempt=0;attempt<100;attempt++){
		free(path),path=NULL;
		if(asprintf(&path,"%s.part.%ld.%u",target->name,(long)getpid(),attempt)<0)
			return -1;
		fd=openat(target->dirfd,path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK,0600);
		if(fd>=0)break;
		if(errno!=EEXIST){free(path);return -1;}
	}
	if(fd<0){free(path);errno=EEXIST;return -1;}
	if(fchmod(fd,0600)<0)goto fail;
	if(append&&offset){
		char*part=NULL;
		struct stat info;
		if(wget_target_name(target,".part",&part)<0||
			(source=wget_open_regular(target,part,O_RDONLY,&info))<0||
			(uint64_t)info.st_size!=offset||wget_copy_file(source,fd,offset)<0){
			int saved=errno;free(part);if(source>=0)close(source);close(fd);
			unlinkat(target->dirfd,path,0);free(path);errno=saved;return -1;
		}
		free(part),close(source),source=-1;
	}
	*output=fd,*temporary=path;
	return 0;
fail:
	{int saved=errno;if(source>=0)close(source);if(fd>=0)close(fd);if(path)unlinkat(target->dirfd,path,0);
		free(path);errno=saved;}
	return -1;
}

static int wget_fetch(
	const char*text,const wget_options*options,wget_tls*tls
){
	wget_url url={0};
	unsigned followed=0;
	bool send_post=options->post_body!=NULL,retried_range=false,force_from_zero=false;
	uint64_t attempt_deadline=http_now_ms()+WGET_ATTEMPT_DEFAULT;
	if(!strncasecmp(text,"ftp://",6))return wget_fetch_ftp(text,options);
	if(wget_url_parse(text,&url)<0){net_error("invalid URL '%s'",text);return 1;}
	for(;;){
		wget_connection connection={0};
		wget_target target={.dirfd=-1};
		wget_reader*reader=NULL;
		wget_response response={0};
		char*filename=NULL,*etag=NULL,*last_modified=NULL,*temporary=NULL,*digest=NULL;
		uint64_t resume_offset=0,resume_total=0;
		int output=-1,result=1;
		bool close_output=false,keep_temporary=false;
		http_options transport={
			.ca_file=options->ca_file,.user_agent=options->user_agent,
			.headers=(const char*const*)options->headers,.header_count=options->header_count,
			.connect_timeout=options->connect_timeout,.read_timeout=options->read_timeout,
			.family=options->family,.no_check_certificate=options->no_check_certificate,
			.server_response=options->server_response,
			.deadline_ms=attempt_deadline,.body_limit=HTTP_BODY_LIMIT,
		};
		http_request request={
			.method=options->spider?"HEAD":send_post?"POST":"GET",
			.body=send_post?options->post_body:NULL,
			.body_length=send_post?options->post_length:0,
			.body_limit=HTTP_BODY_LIMIT,
		};
		if(http_now_ms()>=attempt_deadline){errno=ETIMEDOUT;goto iteration_done;}
		if(!options->spider){
			if(!(filename=wget_output_name(&url,options))){
				net_error("out of memory");goto iteration_done;
			}
			if(wget_target_open(filename,&target)<0){net_perror(filename);goto iteration_done;}
			if(!send_post&&wget_read_resume(&target,&url,options,&resume_offset,
				&resume_total,&etag,&last_modified)<0){
				net_perror("resume metadata");goto iteration_done;
			}
			if(force_from_zero){
				resume_offset=0,resume_total=0;free(etag),etag=NULL;
				free(last_modified),last_modified=NULL;
				if(wget_remove_sidecar(&target)<0&&errno!=ENOENT)
					goto iteration_done;
			}
		}
		request.has_range=resume_offset!=0,request.range_start=resume_offset;
		request.if_range=etag;
		if(!options->quiet)printf("Connecting to %s:%u\n",url.host,(unsigned)url.port);
		if(http_connection_open(&connection,&url,&transport,tls)<0)goto iteration_done;
		if(http_request_send(&connection,&url,&transport,&request)<0){
			net_perror("request");goto close;
		}
		if(!(reader=calloc(1,sizeof(*reader)))){net_error("out of memory");goto close;}
		reader->connection=&connection;
		if(http_response_read(reader,&response,&transport)<0){
			net_perror("HTTP response");goto close;
		}
		if(wget_is_redirect(response.status)){
			wget_url redirect;
			unsigned redirect_status=response.status;
			if(!response.location){net_error("HTTP %u without Location",response.status);goto close;}
			if(followed++>=options->redirects){net_error("too many redirects");goto close;}
			if(wget_redirect_url(&url,response.location,&redirect)<0){
				net_error("invalid redirect URL '%s'",response.location);goto close;
			}
			if(!http_url_same_origin(&url,&redirect)){
				errno=EACCES;net_perror("cross-origin redirect");
				http_url_free(&redirect);goto close;
			}
			if(send_post&&(redirect_status==307||redirect_status==308)){
				errno=EPROTO;net_perror("POST redirect");
				http_url_free(&redirect);goto close;
			}
			if(!options->quiet)printf("Redirecting to %s\n",response.location);
			http_connection_close(&connection);
				free(reader),http_response_free(&response),free(filename),free(etag),
					free(last_modified),wget_target_free(&target);
			wget_url_free(&url),url=redirect;
			if(redirect_status==301||redirect_status==302||redirect_status==303)send_post=false;
			retried_range=false;
			continue;
		}
		if((response.status==412||response.status==416)&&request.has_range&&!retried_range){
			retried_range=true;
			force_from_zero=true;
			goto retry_without_range;
		}
		if(response.status<200||response.status>=300){
			net_error("server returned HTTP status %u",response.status);goto close;
		}
		if(response.status==206){
			if(!request.has_range||http_response_validate(&response,&request,true)<0||
					!etag||!response.etag||response.etag_weak||strcmp(etag,response.etag)||
					resume_total!=response.content_range_total||
					((last_modified||response.last_modified)&&
						(!last_modified||!response.last_modified||
						strcmp(last_modified,response.last_modified)))){
				if(request.has_range&&!retried_range){
					retried_range=true;force_from_zero=true;goto retry_without_range;
				}
				errno=EPROTO;net_perror("HTTP Content-Range");goto close;
			}
		}else if(http_response_validate(&response,&request,true)<0){
			net_perror("HTTP response framing");goto close;
		}
		if(options->spider){
			if(!options->quiet)puts("Remote file exists.");
			result=0;goto close;
		}
		if(wget_open_output(&target,resume_offset,response.status==206,
			&output,&temporary)<0){net_perror(filename);goto close;}
		close_output=output!=STDOUT_FILENO;
		if(response.status==204)result=0;
		else if(response.chunked)result=http_copy_chunked(reader,output,&transport);
		else if(response.have_content_length)result=http_copy_exact(reader,output,response.content_length);
		else result=http_copy_to_eof(reader,output);
		if(result<0){
			int saved=errno;
			if(close_output&&fsync(output)==0&&close(output)==0){
				struct stat info;
				char*part=NULL;
				uint64_t expected=response.status==206?resume_offset+
					response.content_length:response.content_length;
				close_output=false;
				if(options->continue_download&&response.etag&&!response.etag_weak&&
					temporary&&wget_stat_regular(&target,temporary,&info)==0&&
					info.st_size>0&&(uint64_t)info.st_size<expected&&
					wget_hash_file(&target,temporary,(uint64_t)info.st_size,&digest)==0&&
					wget_target_name(&target,".part",&part)==0&&
						wget_remove_sidecar(&target)==0&&
						wget_sync_directory(&target)==0&&
					wget_store_resume(&target,&url,&response,expected,
							(uint64_t)info.st_size,digest)==0&&
						renameat(target.dirfd,temporary,target.dirfd,part)==0&&
						wget_sync_directory(&target)==0)keep_temporary=true;
				if(!keep_temporary&&part){
					unlinkat(target.dirfd,part,0);
					wget_remove_sidecar(&target);
				}
				free(part);
			}else if(close_output){close(output);close_output=false;}
			errno=saved;net_perror("download");result=1;
		}else if(close_output&&fsync(output)<0){net_perror("output sync");result=1;}
		if(close_output&&close(output)<0){net_perror("output");result=1;}
		close_output=false;
		if(!result&&temporary){
			char*part=NULL;
			if(wget_target_name(&target,".part",&part)<0){
				net_perror("resume metadata");result=1;
			}else if(options->continue_download&&wget_remove_sidecar(&target)<0&&errno!=ENOENT){
				net_perror("resume metadata");result=1;
			}else if(renameat2(target.dirfd,temporary,target.dirfd,target.name,
				RENAME_NOREPLACE)<0||wget_sync_directory(&target)<0){
				net_perror("publish");result=1;
			}else unlinkat(target.dirfd,part,0);
			free(part);
		}
close:
		if(close_output)close(output);
		if(temporary){if(result&&!keep_temporary)unlinkat(target.dirfd,temporary,0);free(temporary);}
		free(digest),free(last_modified);
		free(reader),http_response_free(&response),free(etag);
		http_connection_close(&connection);
iteration_done:
		free(filename),wget_target_free(&target);
		wget_url_free(&url);
		return result;
retry_without_range:
		if(close_output)close(output);
		free(reader),http_response_free(&response),free(etag),free(last_modified),
			free(filename),free(temporary),free(digest),wget_target_free(&target);
		http_connection_close(&connection);
		continue;
	}
}

int wget_main(int argc,char**argv){
	enum{
		OPT_CONNECT_TIMEOUT=0x100,OPT_READ_TIMEOUT,OPT_MAX_REDIRECT,
		OPT_HEADER,OPT_POST_DATA,OPT_POST_FILE,OPT_SPIDER,
		OPT_CA_CERTIFICATE,OPT_NO_CHECK_CERTIFICATE,
	};
	static const struct option long_options[]={
		{"inet4-only",no_argument,NULL,'4'},
		{"inet6-only",no_argument,NULL,'6'},
		{"continue",no_argument,NULL,'c'},
		{"output-document",required_argument,NULL,'O'},
		{"directory-prefix",required_argument,NULL,'P'},
		{"quiet",no_argument,NULL,'q'},
		{"server-response",no_argument,NULL,'S'},
		{"timeout",required_argument,NULL,'T'},
		{"connect-timeout",required_argument,NULL,OPT_CONNECT_TIMEOUT},
		{"read-timeout",required_argument,NULL,OPT_READ_TIMEOUT},
		{"max-redirect",required_argument,NULL,OPT_MAX_REDIRECT},
		{"header",required_argument,NULL,OPT_HEADER},
		{"post-data",required_argument,NULL,OPT_POST_DATA},
		{"post-file",required_argument,NULL,OPT_POST_FILE},
		{"user-agent",required_argument,NULL,'U'},
		{"spider",no_argument,NULL,OPT_SPIDER},
		{"ca-certificate",required_argument,NULL,OPT_CA_CERTIFICATE},
		{"no-check-certificate",no_argument,NULL,OPT_NO_CHECK_CERTIFICATE},
		{"version",no_argument,NULL,'V'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	wget_options options={
		.user_agent="Wget/1.25.0 (AuxiliaryOS)",
		.connect_timeout=WGET_TIMEOUT_DEFAULT,
		.read_timeout=WGET_TIMEOUT_DEFAULT,
		.redirects=WGET_REDIRECT_DEFAULT,
		.family=AF_UNSPEC,
	};
	wget_tls*tls=calloc(1,sizeof(*tls));
	void(*previous_int)(int)=SIG_DFL,*previous_term=SIG_DFL;
	bool signals_installed=false;
	int option,result=0;
	wget_cancelled=0;
	net_reset_getopt();
	while((option=getopt_long(argc,argv,"46cO:P:qST:U:Vh",long_options,NULL))!=-1){
		switch(option){
		case '4':
			if(options.family==AF_INET6){net_error("-4 and -6 are mutually exclusive");result=2;goto done;}
			options.family=AF_INET;break;
		case '6':
			if(options.family==AF_INET){net_error("-4 and -6 are mutually exclusive");result=2;goto done;}
			options.family=AF_INET6;break;
		case 'c':options.continue_download=true;break;
		case 'O':options.output=optarg;break;
		case 'P':
			if(!*optarg){errno=EINVAL;goto bad_value;}
			options.directory_prefix=optarg;break;
		case 'q':options.quiet=true;break;
		case 'S':options.server_response=true;break;
		case 'T':
			if(wget_parse_seconds(optarg,&options.connect_timeout)<0)goto bad_value;
			options.read_timeout=options.connect_timeout;
			break;
		case 'U':
			if(!wget_text_safe(optarg)){errno=EINVAL;goto bad_value;}
			options.user_agent=optarg;
			break;
		case OPT_CONNECT_TIMEOUT:
			if(wget_parse_seconds(optarg,&options.connect_timeout)<0)goto bad_value;
			break;
		case OPT_READ_TIMEOUT:
			if(wget_parse_seconds(optarg,&options.read_timeout)<0)goto bad_value;
			break;
		case OPT_MAX_REDIRECT:
			if(wget_parse_unsigned(optarg,&options.redirects)<0)goto bad_value;
			break;
		case OPT_HEADER:
			if(wget_add_header(&options,optarg)<0)goto bad_value;
			break;
		case OPT_POST_DATA:
			if(options.post_body){net_error("--post-data and --post-file are mutually exclusive");result=2;goto done;}
			if(!wget_text_safe(optarg)||!(options.post_body=(unsigned char*)strdup(optarg)))
				goto bad_value;
			options.post_length=strlen(optarg);
			break;
		case OPT_POST_FILE:
			if(options.post_body){net_error("--post-data and --post-file are mutually exclusive");result=2;goto done;}
			if(wget_read_file(optarg,&options.post_body,&options.post_length)<0){
				net_perror(optarg);result=2;goto done;
			}
			break;
		case OPT_SPIDER:options.spider=true;break;
		case OPT_CA_CERTIFICATE:options.ca_file=optarg;break;
		case OPT_NO_CHECK_CERTIFICATE:options.no_check_certificate=true;break;
		case 'V':puts("wget (AuxiliaryOS nettools) 1.0");wget_options_free(&options);
			wget_tls_free(tls);free(tls);return 0;
		case 'h':wget_help();wget_options_free(&options);
			wget_tls_free(tls);free(tls);return 0;
		default:
			net_error("try '%s --help' for more information",argv[0]);
		wget_options_free(&options);wget_tls_free(tls);free(tls);return 2;
		}
	}
	if(!tls){net_error("out of memory");return 1;}
	if(optind>=argc){net_error("missing URL");result=2;goto done;}
	if(options.output&&argc-optind>1){
		net_error("--output-document cannot be combined with multiple URLs");
		result=2;goto done;
	}
	if(options.spider&&options.post_body){
		net_error("--spider cannot be combined with POST data");result=2;goto done;
	}
	if(options.directory_prefix){
		int directory=wget_open_directory(options.directory_prefix,true);
		if(directory<0){net_perror(options.directory_prefix);result=1;goto done;}
		close(directory);
	}
	previous_int=signal(SIGINT,wget_cancel_signal);
	previous_term=signal(SIGTERM,wget_cancel_signal);
	if(previous_int==SIG_ERR||previous_term==SIG_ERR){
		if(previous_int!=SIG_ERR)signal(SIGINT,previous_int);
		if(previous_term!=SIG_ERR)signal(SIGTERM,previous_term);
		net_perror("signal");result=1;goto done;
	}
	signals_installed=true;
	for(int index=optind;index<argc;index++)
		if(wget_fetch(argv[index],&options,tls)!=0)result=1;
	goto done;
bad_value:
	net_error("invalid value for option near '%s'",optarg?:"");
	result=2;
done:
	if(signals_installed){
		signal(SIGINT,previous_int);
		signal(SIGTERM,previous_term);
	}
	wget_tls_free(tls);
	free(tls);
	wget_options_free(&options);
	return result;
}
