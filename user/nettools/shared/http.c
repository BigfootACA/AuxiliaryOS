/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"http.h"
#include"../nettools.h"
#include<ctype.h>
#include<limits.h>
#include<netdb.h>
#include<poll.h>
#include<signal.h>
#include<stdarg.h>
#include<time.h>
#include<sys/socket.h>
#include<sys/wait.h>
#include<psa/crypto.h>
#include<psa/crypto_extra.h>
#include<mbedtls/error.h>
#include<mbedtls/net_sockets.h>

static bool http_text_safe(const char*text){
	if(!text)return false;
	for(;*text;text++)if((unsigned char)*text<0x20||*text==0x7f)return false;
	return true;
}

static bool http_uri_safe(const char*text){
	if(!text)return false;
	for(;*text;text++)if((unsigned char)*text<=0x20||(unsigned char)*text>=0x7f)
		return false;
	return true;
}

uint64_t http_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000ULL+(uint64_t)now.tv_nsec/1000000ULL;
}

static int http_parse_port(const char*text,size_t length,uint16_t*port){
	uint32_t value=0;
	if(!length)return -1;
	for(size_t index=0;index<length;index++){
		if(text[index]<'0'||text[index]>'9')return -1;
		if(value>UINT16_MAX/10U){return -1;}
		value=value*10U+(uint32_t)(text[index]-'0');
		if(value>UINT16_MAX)return -1;
	}
	if(!value)return -1;
	*port=(uint16_t)value;
	return 0;
}

int http_url_parse(const char*text,http_url*url){
	const char*scheme_end,*authority,*authority_end,*host_start,*host_end;
	const char*port_start=NULL,*path_start,*fragment;
	size_t scheme_length,host_length,path_length;
	bool tls;
	uint16_t port;
	char*path=NULL;
	if(!text||!url||strlen(text)>HTTP_URL_LIMIT||!http_uri_safe(text)){
		errno=EINVAL;return -1;
	}
	memzero(url,sizeof(*url));
	scheme_end=strstr(text,"://");
	if(!scheme_end){
		tls=false;
		authority=text;
	}else{
		scheme_length=(size_t)(scheme_end-text);
		if(scheme_length==4&&!strncasecmp(text,"http",4))tls=false;
		else if(scheme_length==5&&!strncasecmp(text,"https",5))tls=true;
		else{errno=EPROTONOSUPPORT;return -1;}
		authority=scheme_end+3;
	}
	port=tls?443U:80U;
	authority_end=authority+strcspn(authority,"/?#");
	if(authority_end==authority||memchr(authority,'@',
		(size_t)(authority_end-authority))||memchr(authority,'#',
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
	if(port_start&&http_parse_port(port_start,
		(size_t)(authority_end-port_start),&port)<0){errno=EINVAL;return -1;}
	host_length=(size_t)(host_end-host_start);
	if(!host_length||host_length>NI_MAXHOST){errno=EINVAL;return -1;}
	if(!(url->host=strndup(host_start,host_length)))return -1;
	path_start=authority_end;
	fragment=strchr(path_start,'#');
	if(fragment){http_url_free(url);errno=EINVAL;return -1;}
	path_length=strlen(path_start);
	if(!path_length)path=strdup("/");
	else if(*path_start=='?'){
		path=malloc(path_length+2);
		if(path){path[0]='/';memcpy(path+1,path_start,path_length);path[path_length+1]=0;}
	}else path=strndup(path_start,path_length);
	if(!path){http_url_free(url);return -1;}
	url->path=path,url->port=port,url->tls=tls;
	return 0;
}

void http_url_free(http_url*url){
	if(!url)return;
	free(url->host),free(url->path);
	memzero(url,sizeof(*url));
}

int http_url_origin(const http_url*url,char**origin){
	bool default_port=url->port==(url->tls?443U:80U);
	if(!url||!origin||!url->host){errno=EINVAL;return -1;}
	if(url->ipv6_literal)return asprintf(origin,default_port?"%s://[%s]":
		"%s://[%s]:%u",url->tls?"https":"http",url->host,
		(unsigned)url->port)<0?-1:0;
	return asprintf(origin,default_port?"%s://%s":"%s://%s:%u",
		url->tls?"https":"http",url->host,(unsigned)url->port)<0?-1:0;
}

int http_redirect_url(const http_url*base,const char*location,http_url*redirect){
	char*absolute=NULL,*origin=NULL,*path=NULL;
	const char*query,*scheme,*delimiter;
	int result=-1;
	if(!base||!redirect||!location||strlen(location)>HTTP_URL_LIMIT||
		!http_text_safe(location)){errno=EPROTO;return -1;}
	while(*location==' '||*location=='\t')location++;
	if(http_url_origin(base,&origin)<0)return -1;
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
		return http_url_parse(location,redirect);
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
	result=http_url_parse(absolute,redirect);
done:
	free(path),free(origin),free(absolute);
	return result;
}

bool http_url_same_origin(const http_url*first,const http_url*second){
	return first&&second&&first->tls==second->tls&&first->port==second->port&&
		first->ipv6_literal==second->ipv6_literal&&first->host&&second->host&&
		!strcasecmp(first->host,second->host);
}

static int http_wait(int fd,short events,uint32_t timeout,uint64_t deadline){
	uint64_t end=http_now_ms()+(uint64_t)timeout;
	if(deadline&&end>deadline)end=deadline;
	for(;;){
		struct pollfd descriptor={.fd=fd,.events=events};
		uint64_t now=http_now_ms(),remaining;
		int result,wait;
		if(now>=end){errno=ETIMEDOUT;return -1;}
		remaining=end-now;
		wait=remaining>(uint64_t)INT_MAX?INT_MAX:(int)remaining;
		result=poll(&descriptor,1,wait);
		if(result<0)return -1;
		if(!result){errno=ETIMEDOUT;return -1;}
		if(descriptor.revents&POLLNVAL){errno=EBADF;return -1;}
		if(descriptor.revents&(events|POLLERR|POLLHUP))return 0;
	}
}

static int http_socket_error(int fd){
	int error=0;
	socklen_t length=sizeof(error);
	if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&length)<0)return errno;
	return error;
}

int http_resolve_default(const char*host,const char*service,int family,
	http_address*addresses,size_t*count,void*userdata){
	struct addrinfo hints={
		.ai_family=family,.ai_socktype=SOCK_STREAM,
		.ai_protocol=IPPROTO_TCP,.ai_flags=AI_NUMERICSERV,
	},*resolved=NULL;
	size_t used=0;
	(void)userdata;
	if(!host||!service||!addresses||!count){errno=EINVAL;return -1;}
	if(getaddrinfo(host,service,&hints,&resolved)){errno=EHOSTUNREACH;return -1;}
	for(struct addrinfo*at=resolved;at&&used<*count;at=at->ai_next){
		if((at->ai_family!=AF_INET&&at->ai_family!=AF_INET6)||
			at->ai_addrlen>sizeof(addresses[used].address))continue;
		memcpy(&addresses[used].address,at->ai_addr,at->ai_addrlen);
		addresses[used].length=at->ai_addrlen;
		used++;
	}
	freeaddrinfo(resolved);
	*count=used;
	return used?0:-1;
}

static int http_pipe_read(int fd,void*buffer,size_t length,uint64_t deadline){
	unsigned char*at=buffer;
	while(length){
		ssize_t got=read(fd,at,length);
		if(got>0){at+=(size_t)got;length-=(size_t)got;continue;}
		if(got==0){errno=ECONNRESET;return -1;}
		if(errno==EINTR)return -1;
		if(errno!=EAGAIN&&errno!=EWOULDBLOCK)return -1;
		if(http_wait(fd,POLLIN,UINT32_MAX,deadline)<0)return -1;
	}
	return 0;
}

static int http_resolve(const http_url*url,const http_options*options,
	http_address*addresses,size_t*count){
	int channel[2],status;
	pid_t child;
	uint32_t found=0;
	char service[8];
	if(!url||!options||!addresses||!count){errno=EINVAL;return -1;}
	if(pipe2(channel,O_CLOEXEC|O_NONBLOCK)<0)return -1;
	child=fork();
	if(child<0){int saved=errno;close(channel[0]);close(channel[1]);errno=saved;return -1;}
	if(!child){
		http_address result[HTTP_RESOLVE_MAX];
		size_t limit=HTTP_RESOLVE_MAX;
		int error;
		close(channel[0]);
		snprintf(service,sizeof(service),"%u",(unsigned)url->port);
		error=(options->resolver?:http_resolve_default)(url->host,service,
			options->family,result,&limit,options->resolver_userdata);
		found=error<0?0:(uint32_t)limit;
		(void)write(channel[1],&found,sizeof(found));
		if(found)(void)write(channel[1],result,found*sizeof(*result));
		close(channel[1]);
		_exit(0);
	}
	close(channel[1]);
	if(http_pipe_read(channel[0],&found,sizeof(found),options->deadline_ms)<0){
		int saved=errno;
		kill(child,SIGKILL);while(waitpid(child,NULL,0)<0&&errno==EINTR){}
		close(channel[0]);errno=saved;return -1;
	}
	if(found>HTTP_RESOLVE_MAX){
		kill(child,SIGKILL);while(waitpid(child,NULL,0)<0&&errno==EINTR){}
		close(channel[0]);errno=EPROTO;return -1;
	}
	if(found&&http_pipe_read(channel[0],addresses,found*sizeof(*addresses),
		options->deadline_ms)<0){
		int saved=errno;
		kill(child,SIGKILL);while(waitpid(child,NULL,0)<0&&errno==EINTR){}
		close(channel[0]);errno=saved;return -1;
	}
	close(channel[0]);
	while(waitpid(child,&status,0)<0&&errno==EINTR){}
	if(!found){errno=EHOSTUNREACH;return -1;}
	*count=found;
	return 0;
}

static int __attribute__((noinline)) http_connect_socket(
	const http_url*url, const http_options*options
){
	http_address addresses[HTTP_RESOLVE_MAX];
	size_t address_count=HTTP_RESOLVE_MAX;
	int last_error=EHOSTUNREACH;
	if(http_resolve(url,options,addresses,&address_count)<0)return -1;
	for(size_t index=0;index<address_count;index++){
		int fd,result,error;
		struct sockaddr*address=(struct sockaddr*)&addresses[index].address;
		if(address->sa_family!=AF_INET&&address->sa_family!=AF_INET6)continue;
		if(options->address_allowed&&
			!options->address_allowed(address,addresses[index].length,
				options->address_userdata)){
			last_error=EACCES;continue;
		}
		fd=socket(address->sa_family,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,
			IPPROTO_TCP);
		if(fd<0){last_error=errno;continue;}
		result=connect(fd,address,addresses[index].length);
		if(result<0&&errno!=EINPROGRESS&&errno!=EALREADY&&errno!=EAGAIN){
			last_error=errno;close(fd);continue;
		}
		if(result<0&&http_wait(fd,POLLOUT,options->connect_timeout,
			options->deadline_ms)<0){last_error=errno;close(fd);continue;}
		error=http_socket_error(fd);
		if(error){last_error=error;close(fd);continue;}
		return fd;
	}
	errno=last_error;
	return -1;
}

static int http_tls_send(void*private,const unsigned char*buffer,size_t length){
	http_connection*connection=private;
	ssize_t sent=send(connection->fd,buffer,length,MSG_DONTWAIT|MSG_NOSIGNAL);
	if(sent>=0)return (int)sent;
	if(errno==EINTR)return MBEDTLS_ERR_NET_SEND_FAILED;
	if(errno==EAGAIN||errno==EWOULDBLOCK)return MBEDTLS_ERR_SSL_WANT_WRITE;
	if(errno==ECONNRESET||errno==EPIPE)return MBEDTLS_ERR_NET_CONN_RESET;
	return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int http_tls_receive(void*private,unsigned char*buffer,size_t length){
	http_connection*connection=private;
	ssize_t received=recv(connection->fd,buffer,length,MSG_DONTWAIT);
	if(received>=0)return (int)received;
	if(errno==EINTR)return MBEDTLS_ERR_NET_RECV_FAILED;
	if(errno==EAGAIN||errno==EWOULDBLOCK)return MBEDTLS_ERR_SSL_WANT_READ;
	if(errno==ECONNRESET)return MBEDTLS_ERR_NET_CONN_RESET;
	return MBEDTLS_ERR_NET_RECV_FAILED;
}

static void http_tls_error(const char*operation,int error){
	char message[192];
	mbedtls_strerror(error,message,sizeof(message));
	net_error("TLS %s failed: -0x%04x: %s",operation,
		(unsigned)(-error),message);
}

static int http_read_file(const char*path,unsigned char**content,size_t*content_length){
	unsigned char*buffer=NULL;
	size_t capacity=16384,used=0;
	int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return -1;
	if(!(buffer=malloc(capacity+1))){close(fd);return -1;}
	for(;;){
		ssize_t length;
		if(used==capacity){
			unsigned char*resized;
			if(capacity>=16U*1024U*1024U){errno=EFBIG;goto fail;}
			capacity*=2;
			if(capacity>16U*1024U*1024U)capacity=16U*1024U*1024U;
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

static int http_tls_load_ca(http_tls*tls,const char*path){
	unsigned char*content;
	size_t length;
	int result;
	if(http_read_file(path,&content,&length)<0)return -1;
	result=mbedtls_x509_crt_parse(&tls->ca,content,
		memmem(content,length,"-----BEGIN CERTIFICATE-----",27)?length+1:length);
	free(content);
	if(result<0){http_tls_error("CA parse",result);errno=EINVAL;return -1;}
	return 0;
}

static int __attribute__((noinline)) http_tls_init(
	http_tls*tls, const http_options*options
){
	static const unsigned char personalization[]="AuxiliaryOS HTTP";
	int result;
	if(tls->ready)return 0;
	if(!tls->initialized){
		mbedtls_entropy_init(&tls->entropy);
		mbedtls_ctr_drbg_init(&tls->drbg);
		mbedtls_x509_crt_init(&tls->ca);
		mbedtls_ssl_config_init(&tls->config);
		tls->initialized=true;
	}
	if(psa_crypto_init()!=PSA_SUCCESS){errno=EIO;return -1;}
	tls->psa_ready=true;
	result=mbedtls_ctr_drbg_seed(&tls->drbg,mbedtls_entropy_func,&tls->entropy,
		personalization,sizeof(personalization)-1);
	if(result){http_tls_error("random initialization",result);return -1;}
	if(!options->no_check_certificate){
		if(options->ca_file){
			if(http_tls_load_ca(tls,options->ca_file)<0)return -1;
		}else if(http_tls_load_ca(tls,"/etc/ssl/certs/ca-certificates.crt")<0&&
			http_tls_load_ca(tls,"/etc/ssl/cert.pem")<0&&
			http_tls_load_ca(tls,"/etc/pki/tls/certs/ca-bundle.crt")<0){
			errno=ENOENT;return -1;
		}
	}
	result=mbedtls_ssl_config_defaults(&tls->config,MBEDTLS_SSL_IS_CLIENT,
		MBEDTLS_SSL_TRANSPORT_STREAM,MBEDTLS_SSL_PRESET_DEFAULT);
	if(result){http_tls_error("configuration",result);return -1;}
	mbedtls_ssl_conf_rng(&tls->config,mbedtls_ctr_drbg_random,&tls->drbg);
	mbedtls_ssl_conf_authmode(&tls->config,options->no_check_certificate?
		MBEDTLS_SSL_VERIFY_NONE:MBEDTLS_SSL_VERIFY_REQUIRED);
	if(!options->no_check_certificate)
		mbedtls_ssl_conf_ca_chain(&tls->config,&tls->ca,NULL);
	tls->ready=true;
	return 0;
}

void http_tls_free(http_tls*tls){
	if(!tls||!tls->initialized)return;
	mbedtls_ssl_config_free(&tls->config);
	mbedtls_x509_crt_free(&tls->ca);
	mbedtls_ctr_drbg_free(&tls->drbg);
	mbedtls_entropy_free(&tls->entropy);
	if(tls->psa_ready)mbedtls_psa_crypto_free();
	memzero(tls,sizeof(*tls));
}

int http_connection_open(http_connection*connection,const http_url*url,
	const http_options*options,http_tls*tls){
	int result;
	if(!connection||!url||!options||!tls){errno=EINVAL;return -1;}
	memzero(connection,sizeof(*connection));
	connection->fd=-1;
	connection->timeout=options->read_timeout;
	connection->deadline_ms=options->deadline_ms;
	if((connection->fd=http_connect_socket(url,options))<0)return -1;
	if(!url->tls)return 0;
	if(http_tls_init(tls,options)<0)goto fail;
	mbedtls_ssl_init(&connection->ssl);
	connection->tls=true;
	if((result=mbedtls_ssl_setup(&connection->ssl,&tls->config))!=0||
		(result=mbedtls_ssl_set_hostname(&connection->ssl,url->host))!=0){
		http_tls_error("setup",result);goto fail;
	}
	mbedtls_ssl_set_bio(&connection->ssl,connection,
		http_tls_send,http_tls_receive,NULL);
	for(;;){
		result=mbedtls_ssl_handshake(&connection->ssl);
		if(!result)break;
		if(result==MBEDTLS_ERR_SSL_WANT_READ){
			if(http_wait(connection->fd,POLLIN,options->connect_timeout,
				connection->deadline_ms)<0)goto fail_io;
			continue;
		}
		if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
			if(http_wait(connection->fd,POLLOUT,options->connect_timeout,
				connection->deadline_ms)<0)goto fail_io;
			continue;
		}
		http_tls_error("handshake",result);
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

void http_connection_close(http_connection*connection){
	if(!connection||connection->fd<0)return;
	if(connection->tls){
		(void)mbedtls_ssl_close_notify(&connection->ssl);
		mbedtls_ssl_free(&connection->ssl);
	}
	close(connection->fd);
	connection->fd=-1,connection->tls=false;
}

ssize_t http_connection_read(http_connection*connection,void*buffer,size_t length){
	for(;;){
		int result;
		ssize_t received;
		if(connection->tls){
			result=mbedtls_ssl_read(&connection->ssl,buffer,length);
			if(result>=0)return result;
			if(result==MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)return 0;
			if(result==MBEDTLS_ERR_SSL_WANT_READ){
				if(http_wait(connection->fd,POLLIN,connection->timeout,
					connection->deadline_ms)<0)return -1;
				continue;
			}
			if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
				if(http_wait(connection->fd,POLLOUT,connection->timeout,
					connection->deadline_ms)<0)return -1;
				continue;
			}
			http_tls_error("read",result);errno=EIO;return -1;
		}
		received=recv(connection->fd,buffer,length,MSG_DONTWAIT);
		if(received>=0)return received;
		if(errno==EINTR)return -1;
		if(errno==EAGAIN||errno==EWOULDBLOCK){
			if(http_wait(connection->fd,POLLIN,connection->timeout,
				connection->deadline_ms)<0)return -1;
			continue;
		}
		return -1;
	}
}

int http_connection_write(http_connection*connection,const void*buffer,size_t length){
	const unsigned char*at=buffer;
	while(length){
		int result;
		ssize_t sent;
		if(connection->tls){
			result=mbedtls_ssl_write(&connection->ssl,at,length);
			if(result>0)sent=result;
			else if(result==MBEDTLS_ERR_SSL_WANT_READ){
				if(http_wait(connection->fd,POLLIN,connection->timeout,
					connection->deadline_ms)<0)return -1;
				continue;
			}else if(result==MBEDTLS_ERR_SSL_WANT_WRITE){
				if(http_wait(connection->fd,POLLOUT,connection->timeout,
					connection->deadline_ms)<0)return -1;
				continue;
			}else{http_tls_error("write",result);errno=EIO;return -1;}
		}else{
			sent=send(connection->fd,at,length,MSG_DONTWAIT|MSG_NOSIGNAL);
			if(sent<0&&errno==EINTR)return -1;
			if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
				if(http_wait(connection->fd,POLLOUT,connection->timeout,
					connection->deadline_ms)<0)return -1;
				continue;
			}
			if(sent<0)return -1;
		}
		if(!sent){errno=EPIPE;return -1;}
		at+=(size_t)sent,length-=(size_t)sent;
	}
	return 0;
}

static ssize_t http_reader_read(http_reader*reader,void*buffer,size_t length){
	unsigned char*out=buffer;
	size_t copied=0;
	while(length){
		if(reader->cancelled&&reader->cancelled(reader->cancel_userdata)){
			errno=ECANCELED;return -1;
		}
		if(reader->offset<reader->length){
			size_t chunk=length<reader->length-reader->offset?length:
				reader->length-reader->offset;
			memcpy(out+copied,reader->data+reader->offset,chunk);
			reader->offset+=chunk,copied+=chunk,length-=chunk;
			continue;
		}
		if(copied)break;
		return http_connection_read(reader->connection,buffer,length);
	}
	return (ssize_t)copied;
}

static int http_reader_exact(http_reader*reader,void*buffer,size_t length){
	unsigned char*out=buffer;
	size_t done=0;
	while(done<length){
		if(reader->cancelled&&reader->cancelled(reader->cancel_userdata)){
			errno=ECANCELED;return -1;
		}
		ssize_t received=http_reader_read(reader,out+done,length-done);
		if(received<0)return -1;
		if(!received){errno=ECONNRESET;return -1;}
		done+=(size_t)received;
	}
	return 0;
}

static int http_reader_line(http_reader*reader,char*line,size_t capacity){
	size_t used=0;
	if(!capacity){errno=EINVAL;return -1;}
	for(;;){
		unsigned char*newline;
		size_t available,chunk;
		if(reader->offset==reader->length){
			if(reader->cancelled&&reader->cancelled(reader->cancel_userdata)){
				errno=ECANCELED;return -1;
			}
			ssize_t received=http_connection_read(reader->connection,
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
				errno=EPROTO;return -1;
			}
		line[used]=0;
		return (int)used;
	}
}

static char*http_trim(char*text){
	char*end;
	while(*text==' '||*text=='\t')text++;
	end=text+strlen(text);
	while(end>text&&(end[-1]==' '||end[-1]=='\t'))*--end=0;
	return text;
}

static int http_parse_decimal(const char**cursor,uint64_t*value){
	const char*at=*cursor;
	uint64_t parsed=0;
	if(!isdigit((unsigned char)*at))return -1;
	do{
		unsigned digit=(unsigned)(*at-'0');
		if(parsed>(UINT64_MAX-digit)/10U)return -1;
		parsed=parsed*10U+digit;
		at++;
	}while(isdigit((unsigned char)*at));
	*cursor=at,*value=parsed;
	return 0;
}

static int http_parse_content_length(const char*text,uint64_t*value){
	const char*at=text;
	if(http_parse_decimal(&at,value)<0)return -1;
	while(*at==' '||*at=='\t')at++;
	return *at?-1:0;
}

static int http_parse_content_range(const char*text,bool*satisfied,
	uint64_t*start,uint64_t*end,uint64_t*total,bool*total_known){
	const char*at=text;
	uint64_t first,last,complete;
	if(strncasecmp(at,"bytes",5)||!isspace((unsigned char)at[5]))return -1;
	at+=5;
	while(*at==' '||*at=='\t')at++;
	if(*at=='*'){
		at++;
		if(*at++!='/')return -1;
		if(http_parse_decimal(&at,&complete)<0)return -1;
		while(*at==' '||*at=='\t')at++;
		if(*at)return -1;
		*satisfied=false,*start=*end=*total=0,*total_known=false;
		return 0;
	}
	if(http_parse_decimal(&at,&first)<0||*at++!='-'||
		http_parse_decimal(&at,&last)<0||last<first||*at++!='/')return -1;
	if(*at!='*'){
		if(http_parse_decimal(&at,&complete)<0||last>=complete)return -1;
		*total=complete,*total_known=true;
	}else *total=0,*total_known=false,at++;
	while(*at==' '||*at=='\t')at++;
	if(*at)return -1;
	*satisfied=true,*start=first,*end=last;
	return 0;
}

static bool http_header_name(const char*name){
	if(!*name)return false;
	for(;*name;name++){
		unsigned char value=(unsigned char)*name;
		if(isalnum(value)||strchr("!#$%&'*+-.^_`|~",value))continue;
		return false;
	}
	return true;
}

static int http_transfer_encoding(const char*text,bool*chunked){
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

bool http_etag_valid(const char*text,bool strong){
	size_t length;
	if(!text)return false;
	if(!strncasecmp(text,"W/",2)){
		if(strong)return false;
		text+=2;
	}
	if(text[0]!='"')return false;
	length=strlen(text);
	if(length<2||length>HTTP_ETAG_LIMIT||text[length-1]!='"')return false;
	for(size_t index=1;index+1<length;index++)
		if((unsigned char)text[index]<0x21||text[index]==0x7f||
			text[index]=='"')return false;
	return true;
}

static int http_parse_etag(const char*text,char**etag,bool*weak){
	bool is_weak=false;
	if(!text)return -1;
	if(!strncasecmp(text,"W/",2)){is_weak=true;text+=2;}
	if(!http_etag_valid(text,false))return -1;
	if(!(*etag=strdup(text)))return -1;
	if(weak)*weak=is_weak;
	return 0;
}

void http_response_free(http_response*response){
	if(!response)return;
	free(response->location),free(response->etag),free(response->last_modified),
		free(response->content_encoding);
	memzero(response,sizeof(*response));
}

int http_response_read(http_reader*reader,http_response*response,
	const http_options*options){
	char*line=reader->line;
	unsigned informational=0;
	if(!reader||!response||!options){errno=EINVAL;return -1;}
	memzero(response,sizeof(*response));
	for(;;){
		size_t total;
		int length=http_reader_line(reader,line,sizeof(reader->line));
		if(length<0)return -1;
		total=(size_t)length+2;
		if(options->server_response)fprintf(stderr,"  %s\n",line);
		if(length<12||strncmp(line,"HTTP/1.",7)||
			(line[7]!='0'&&line[7]!='1')||line[8]!=' '||
			!isdigit((unsigned char)line[9])||!isdigit((unsigned char)line[10])||
			!isdigit((unsigned char)line[11])||(length>12&&line[12]!=' ')){
			errno=EPROTO;return -1;
		}
		response->status=(unsigned)(line[9]-'0')*100U+
			(unsigned)(line[10]-'0')*10U+(unsigned)(line[11]-'0');
		for(;;){
			char*colon,*name,*value;
			length=http_reader_line(reader,line,sizeof(reader->line));
			if(length<0)return -1;
			total+=(size_t)length+2;
			if(total>HTTP_HEADER_LIMIT){errno=EMSGSIZE;return -1;}
			if(options->server_response)fprintf(stderr,"  %s\n",line);
			if(!length)break;
			if(line[0]==' '||line[0]=='\t'||!(colon=strchr(line,':'))){
				errno=EPROTO;return -1;
			}
			*colon=0,name=line,value=http_trim(colon+1);
			if(!http_header_name(name)){errno=EPROTO;return -1;}
			if(!strcasecmp(name,"Location")){
				char*copy;
				if(response->location||(copy=strdup(value))==NULL){errno=response->location?EPROTO:errno;return -1;}
				response->location=copy;
			}else if(!strcasecmp(name,"Content-Length")){
				uint64_t parsed;
				if(response->have_content_length||http_parse_content_length(value,&parsed)<0){
					errno=EPROTO;return -1;
				}
				response->content_length=parsed,response->have_content_length=true;
			}else if(!strcasecmp(name,"Content-Range")){
				uint64_t start,end,total;
				bool total_known;
				bool satisfied;
				if(response->have_content_range||http_parse_content_range(value,
					&satisfied,&start,&end,&total,&total_known)<0){errno=EPROTO;return -1;}
				response->content_range_start=start,response->content_range_end=end;
				response->content_range_total=total,response->content_range_total_known=total_known;
				response->content_range_satisfied=satisfied,response->have_content_range=true;
			}else if(!strcasecmp(name,"Transfer-Encoding")){
				if(response->have_transfer_encoding||http_transfer_encoding(value,
					&response->chunked)<0){errno=EPROTO;return -1;}
				response->have_transfer_encoding=true;
			}else if(!strcasecmp(name,"Content-Encoding")){
				if(response->have_content_encoding||!http_text_safe(value)||
					!(response->content_encoding=strdup(value))){
					errno=response->have_content_encoding?EPROTO:errno;return -1;
				}
				response->have_content_encoding=true;
				}else if(!strcasecmp(name,"ETag")){
					if(response->etag||http_parse_etag(value,&response->etag,
						&response->etag_weak)<0){
					errno=EPROTO;return -1;
				}
				}else if(!strcasecmp(name,"Last-Modified")){
					char*copy;
				if(response->last_modified||strlen(value)>HTTP_ETAG_LIMIT||
					!http_text_safe(value)||
						!(copy=strdup(value))){errno=EPROTO;return -1;}
					response->last_modified=copy;
			}
		}
		if(response->status<100||response->status>=200||response->status==101)return 0;
		if(++informational>8){errno=EPROTO;return -1;}
		http_response_free(response);
	}
}

int http_response_validate(const http_response*response,const http_request*request,
	bool strict){
	bool ranged=request&&request->has_range;
	if(!response){errno=EINVAL;return -1;}
	if(response->status<200||response->status>=300){errno=EIO;return -1;}
	if(!strict){
		if(response->status==206&&response->have_content_range&&
			response->content_range_satisfied&&ranged&&
			response->content_range_start!=request->range_start){errno=EPROTO;return -1;}
		return 0;
	}
	if(response->status!=200&&response->status!=206){errno=EPROTO;return -1;}
		/* A length or chunked framing detects truncation; exactly one of them. */
		if(response->have_content_length==response->chunked||
		(response->have_transfer_encoding&&!response->chunked)||
		(response->have_content_encoding&&
		strcasecmp(response->content_encoding,"identity"))){errno=EPROTO;return -1;}
		if(request&&request->body_limit&&response->have_content_length&&
			response->content_length>request->body_limit){errno=EFBIG;return -1;}
	if(response->status==200){
		if(response->have_content_range){errno=EPROTO;return -1;}
		return 0;
	}
	if(!ranged||!request->if_range||!http_etag_valid(request->if_range,true)||
		!response->etag||response->etag_weak||
		strcmp(request->if_range,response->etag)||!response->have_content_range||
		!response->content_range_satisfied||response->content_range_start!=request->range_start||
		!response->content_range_total_known||
		response->content_range_end<response->content_range_start||
		response->content_range_end==UINT64_MAX||
		response->content_range_end-response->content_range_start==UINT64_MAX||
		response->content_range_total!=response->content_range_end+1||
		response->content_length!=response->content_range_end-
			response->content_range_start+1){errno=EPROTO;return -1;}
	return 0;
}

static int http_request_append(char**request,size_t*length,size_t*capacity,
	const char*format,...){
	va_list ap,copy;
	int part_length;
	char*resized;
	va_start(ap,format);
	va_copy(copy,ap);
	part_length=vsnprintf(NULL,0,format,copy);
	va_end(copy);
	if(part_length<0){va_end(ap);return -1;}
	if(*length+(size_t)part_length+1>*capacity){
		size_t next=*capacity?:512U;
		while(next<*length+(size_t)part_length+1){
			if(next>SIZE_MAX/2U){next=*length+(size_t)part_length+1;break;}
			next*=2U;
		}
		if(!(resized=realloc(*request,next))){va_end(ap);return -1;}
		*request=resized,*capacity=next;
	}
	vsnprintf(*request+*length,(size_t)part_length+1,format,ap);
	va_end(ap);
	*length+=(size_t)part_length;
	return 0;
}

int http_request_send(http_connection*connection,const http_url*url,
	const http_options*options,const http_request*request){
	char*message=NULL;
	size_t length=0,capacity=0;
	const char*method=request&&request->method?request->method:"GET";
	bool default_port=url->port==(url->tls?443U:80U);
	int result=-1;
	if(!connection||!url||!options||!http_text_safe(method)||!method[0]){errno=EINVAL;return -1;}
#define APPEND(...) do{if(http_request_append(&message,&length,&capacity,__VA_ARGS__)<0)goto done;}while(0)
	APPEND("%s %s HTTP/1.1\r\n",method,url->path);
	if(url->ipv6_literal)APPEND(default_port?"Host: [%s]\r\n":"Host: [%s]:%u\r\n",
		url->host,(unsigned)url->port);
	else APPEND(default_port?"Host: %s\r\n":"Host: %s:%u\r\n",
		url->host,(unsigned)url->port);
	APPEND("User-Agent: %s\r\n",options->user_agent?:"AuxiliaryOS HTTP");
	APPEND("Accept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n");
	if(request&&request->has_range){
		APPEND("Range: bytes=%llu-\r\n",(unsigned long long)request->range_start);
		if(request->if_range){
			if(!http_etag_valid(request->if_range,true)){errno=EPROTO;goto done;}
			APPEND("If-Range: %s\r\n",request->if_range);
		}
	}
	for(size_t index=0;index<options->header_count;index++){
		if(!http_text_safe(options->headers[index])){errno=EINVAL;goto done;}
		APPEND("%s\r\n",options->headers[index]);
	}
	if(request&&request->body_length)APPEND("Content-Length: %zu\r\n",request->body_length);
	if(request&&request->body_length)
		APPEND("Content-Type: application/x-www-form-urlencoded\r\n");
	APPEND("\r\n");
	if(request&&request->body_length){
		if(!request->body||request->body_length>SIZE_MAX-length-1)goto done;
		if(length+request->body_length+1>capacity){
			if(!(message=realloc(message,length+request->body_length+1)))goto done;
			capacity=length+request->body_length+1;
		}
		memcpy(message+length,request->body,request->body_length);
		length+=request->body_length;
	}
	result=http_connection_write(connection,message,length);
done:
	free(message);
	return result;
#undef APPEND
}

int http_write_all_cancel(int fd,const void*buffer,size_t length,
	http_cancel_fn cancelled,void*userdata){
	const unsigned char*at=buffer;
	while(length){
		if(cancelled&&cancelled(userdata)){errno=ECANCELED;return -1;}
		ssize_t written=write(fd,at,length);
		if(written<0&&errno==EINTR){
			if(cancelled&&cancelled(userdata)){errno=ECANCELED;return -1;}
			continue;
		}
		if(written<0)return -1;
		if(!written){errno=EIO;return -1;}
		at+=(size_t)written,length-=(size_t)written;
	}
	return 0;
}

int http_write_all(int fd,const void*buffer,size_t length){
	return http_write_all_cancel(fd,buffer,length,NULL,NULL);
}

int http_copy_exact(http_reader*reader,int output,uint64_t length){
	unsigned char*buffer=(unsigned char*)reader->line;
	while(length){
		size_t wanted=length>HTTP_BUFFER_SIZE?HTTP_BUFFER_SIZE:(size_t)length;
		ssize_t received=http_reader_read(reader,buffer,wanted);
		if(received<0)return -1;
		if(!received){errno=ECONNRESET;return -1;}
		if(output>=0&&http_write_all_cancel(output,buffer,(size_t)received,
			reader->cancelled,reader->cancel_userdata)<0)return -1;
		length-=(uint64_t)received;
	}
	return 0;
}

static int http_chunk_size(const char*line,uint64_t*size){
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

int http_copy_chunked(http_reader*reader,int output,const http_options*options){
	char*line=reader->line;
	unsigned char ending[2];
	uint64_t copied=0;
	for(;;){
		uint64_t size;
		if(reader->cancelled&&reader->cancelled(reader->cancel_userdata)){
			errno=ECANCELED;return -1;
		}
		if(http_reader_line(reader,line,sizeof(reader->line))<0||
			http_chunk_size(line,&size)<0){errno=EPROTO;return -1;}
		if(options&&options->body_limit&&
			(size>options->body_limit||copied>options->body_limit-size)){
			errno=EFBIG;return -1;
		}
		if(!size){
			size_t total=0;
			for(;;){
				int length=http_reader_line(reader,line,sizeof(reader->line));
				char*colon;
				if(length<0)return -1;
				total+=(size_t)length+2;
				if(total>HTTP_HEADER_LIMIT){errno=EMSGSIZE;return -1;}
				if(options&&options->server_response&&length)fprintf(stderr,"  %s\n",line);
				if(!length)return 0;
				if(line[0]==' '||line[0]=='\t'||!(colon=strchr(line,':'))){
					errno=EPROTO;return -1;
				}
				*colon=0;
				if(!http_header_name(line)){errno=EPROTO;return -1;}
			}
		}
		if(http_copy_exact(reader,output,size)<0)return -1;
		copied+=size;
		if(http_reader_exact(reader,ending,sizeof(ending))<0||
			ending[0]!='\r'||ending[1]!='\n'){errno=EPROTO;return -1;}
	}
}

int http_copy_to_eof(http_reader*reader,int output){
	unsigned char*buffer=(unsigned char*)reader->line;
	for(;;){
		if(reader->cancelled&&reader->cancelled(reader->cancel_userdata)){
			errno=ECANCELED;return -1;
		}
		ssize_t received=http_reader_read(reader,buffer,sizeof(reader->line));
		if(received<0)return -1;
		if(!received)return 0;
		if(output>=0&&http_write_all_cancel(output,buffer,(size_t)received,
			reader->cancelled,reader->cancel_userdata)<0)return -1;
	}
}
