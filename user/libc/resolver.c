/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Small, synchronous resolver.  It deliberately keeps policy in libc:
 * numeric addresses and /etc/hosts are handled before DNS, while raw DNS
 * queries remain available to diagnostic tools through <resolv.h>.
 */

#include<arpa/inet.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<netdb.h>
#include<net/if.h>
#include<poll.h>
#include<resolv.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include<sys/ioctl.h>
#include<time.h>
#include<unistd.h>

#define DNS_HEADER_SIZE 12
#define DNS_PORT 53
#define DNS_ATTEMPTS 2
#define DNS_TIMEOUT_MS 2000
#define DNS_RESPONSE_SIZE 2048
#define RESOLVER_FILE_LIMIT 65536

static uint32_t dns_sequence;

static uint16_t dns_u16(const unsigned char *data){
	return (uint16_t)(((uint16_t)data[0]<<8)|data[1]);
}

static uint32_t dns_u32(const unsigned char *data){
	return ((uint32_t)data[0]<<24)|((uint32_t)data[1]<<16)|
	       ((uint32_t)data[2]<<8)|data[3];
}

static void dns_put_u16(unsigned char *data,uint16_t value){
	data[0]=(unsigned char)(value>>8);
	data[1]=(unsigned char)value;
}

static uint64_t resolver_now_ms(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return 0;
	return (uint64_t)time.tv_sec*1000U+(uint64_t)time.tv_nsec/1000000U;
}

static char *resolver_read_file(const char *path){
	size_t capacity=1024,used=0;
	char *buffer;
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return NULL;
	buffer=malloc(capacity+1);
	if(!buffer){close(fd);errno=ENOMEM;return NULL;}
	for(;;){
		ssize_t length;
		if(used==capacity){
			char *resized;
			if(capacity>=RESOLVER_FILE_LIMIT){
				free(buffer);close(fd);errno=EFBIG;return NULL;
			}
			capacity*=2;
			if(capacity>RESOLVER_FILE_LIMIT)capacity=RESOLVER_FILE_LIMIT;
			resized=realloc(buffer,capacity+1);
			if(!resized){free(buffer);close(fd);errno=ENOMEM;return NULL;}
			buffer=resized;
		}
		length=read(fd,buffer+used,capacity-used);
		if(length<0&&errno==EINTR)continue;
		if(length<0){int saved=errno;free(buffer);close(fd);errno=saved;return NULL;}
		if(!length)break;
		used+=(size_t)length;
	}
	close(fd);
	buffer[used]=0;
	return buffer;
}

static char *resolver_token(char **cursor){
	char *start,*at=*cursor;
	while(*at&&isspace((unsigned char)*at))at++;
	if(!*at||*at=='#'||*at==';'){*cursor=at;return NULL;}
	start=at;
	while(*at&&!isspace((unsigned char)*at)&&*at!='#'&&*at!=';')at++;
	if(*at)*at++=0;
	*cursor=at;
	return start;
}

static char *resolver_line(char **cursor){
	char *line=*cursor,*end;
	if(!line||!*line)return NULL;
	end=strchr(line,'\n');
	if(end)*end++=0;
	else end=line+strlen(line);
	if(end>line&&end[-1]=='\r')end[-1]=0;
	*cursor=end;
	return line;
}

static size_t resolver_name_length(const char *name){
	size_t length=strlen(name);
	if(length&&name[length-1]=='.')length--;
	return length;
}

static int resolver_name_equal(const char *left,const char *right){
	size_t left_length=resolver_name_length(left);
	size_t right_length=resolver_name_length(right);
	return left_length==right_length&&!strncasecmp(left,right,left_length);
}

static socklen_t resolver_server_length(const struct sockaddr_storage *server){
	if(!server)return 0;
	if(server->ss_family==AF_INET)return sizeof(struct sockaddr_in);
	if(server->ss_family==AF_INET6)return sizeof(struct sockaddr_in6);
	return 0;
}

static void resolver_server_set_port(
	struct sockaddr_storage *server,in_port_t port
){
	if(server->ss_family==AF_INET)
		((struct sockaddr_in*)server)->sin_port=port;
	else if(server->ss_family==AF_INET6)
		((struct sockaddr_in6*)server)->sin6_port=port;
}

static in_port_t resolver_server_port(const struct sockaddr_storage *server){
	if(server->ss_family==AF_INET)
		return ((const struct sockaddr_in*)server)->sin_port;
	if(server->ss_family==AF_INET6)
		return ((const struct sockaddr_in6*)server)->sin6_port;
	return 0;
}

static int resolver_server_equal(
	const struct sockaddr_storage *left,const struct sockaddr_storage *right
){
	if(!left||!right||left->ss_family!=right->ss_family||
	   resolver_server_port(left)!=resolver_server_port(right))return 0;
	if(left->ss_family==AF_INET)
		return ((const struct sockaddr_in*)left)->sin_addr.s_addr==
			((const struct sockaddr_in*)right)->sin_addr.s_addr;
	if(left->ss_family==AF_INET6){
		const struct sockaddr_in6 *left6=(const struct sockaddr_in6*)left;
		const struct sockaddr_in6 *right6=(const struct sockaddr_in6*)right;
		if(memcmp(&left6->sin6_addr,&right6->sin6_addr,
			sizeof(left6->sin6_addr)))return 0;
		if(IN6_IS_ADDR_LINKLOCAL(&left6->sin6_addr)||
		   IN6_IS_ADDR_MULTICAST(&left6->sin6_addr))
			return left6->sin6_scope_id==right6->sin6_scope_id;
		return 1;
	}
	return 0;
}

static int resolver_parse_nameserver(
	const char *value,struct sockaddr_storage *server
){
	struct sockaddr_in *inet=(struct sockaddr_in*)server;
	struct sockaddr_in6 *inet6=(struct sockaddr_in6*)server;
	char address[INET6_ADDRSTRLEN+IFNAMSIZ+2],*scope,*end;
	unsigned long scope_id=0;
	int saved=errno;
	if(!value||!server)return 0;
	memzero(server,sizeof(*server));
	inet->sin_family=AF_INET,inet->sin_port=htons(DNS_PORT);
	if(inet_pton(AF_INET,value,&inet->sin_addr)==1){errno=saved;return 1;}
	if(strlen(value)>=sizeof(address)){errno=saved;return 0;}
	strcpy(address,value);
	scope=strrchr(address,'%');
	if(scope){
		*scope++=0;
		if(!*scope){errno=saved;return 0;}
		errno=0;
		scope_id=strtoul(scope,&end,10);
		if(errno||*end){
			errno=0;
			scope_id=if_nametoindex(scope);
			if(!scope_id){errno=saved;return 0;}
		}
		if(scope_id>UINT32_MAX){errno=saved;return 0;}
	}
	memzero(server,sizeof(*server));
	inet6->sin6_family=AF_INET6,inet6->sin6_port=htons(DNS_PORT);
	inet6->sin6_scope_id=(uint32_t)scope_id;
	if(inet_pton(AF_INET6,address,&inet6->sin6_addr)==1){errno=saved;return 1;}
	errno=saved;
	return 0;
}

static int resolv_read_nameservers(
	const char *path,struct sockaddr_storage found[RESOLV_MAX_NAMESERVERS],
	size_t *count
){
	char *buffer=resolver_read_file(path),*cursor,*line;
	if(!buffer)return errno==ENOMEM?-1:0;
	cursor=buffer;
	while(*count<RESOLV_MAX_NAMESERVERS&&(line=resolver_line(&cursor))){
		struct sockaddr_storage candidate;
		char *at=line,*keyword=resolver_token(&at),*value;
		int duplicate=0;
		if(!keyword||strcasecmp(keyword,"nameserver"))continue;
		value=resolver_token(&at);
		if(!resolver_parse_nameserver(value,&candidate))continue;
		for(size_t index=0;index<*count;index++)
			if(resolver_server_equal(&found[index],&candidate)){
				duplicate=1;break;
			}
		if(!duplicate)found[(*count)++]=candidate;
	}
	free(buffer);
	return 0;
}

int resolv_get_nameservers_ex(
	struct sockaddr_storage *servers,size_t capacity
){
	struct sockaddr_storage found[RESOLV_MAX_NAMESERVERS];
	size_t count=0;
	int saved=errno;
	if(resolv_read_nameservers("/etc/resolv.conf",found,&count)<0||
	   resolv_read_nameservers("/proc/net/dns",found,&count)<0){
		errno=ENOMEM;h_errno=NO_RECOVERY;return -1;
	}
	if(!count){
		struct sockaddr_in *fallback=(struct sockaddr_in*)&found[0];
		memzero(fallback,sizeof(*fallback));
		fallback->sin_family=AF_INET;
		fallback->sin_port=htons(DNS_PORT);
		fallback->sin_addr.s_addr=htonl(INADDR_LOOPBACK);
		count=1;
	}
	if(servers&&capacity){
		size_t copy=count<capacity?count:capacity;
		memcpy(servers,found,copy*sizeof(*servers));
	}
	errno=saved;
	return (int)count;
}

int resolv_get_nameservers(struct sockaddr_in *servers,size_t capacity){
	struct sockaddr_storage found[RESOLV_MAX_NAMESERVERS];
	size_t count=0,copied=0;
	int total=resolv_get_nameservers_ex(found,RESOLV_MAX_NAMESERVERS);
	if(total<0)return -1;
	for(int index=0;index<total;index++){
		if(found[index].ss_family!=AF_INET)continue;
		if(servers&&copied<capacity)
			servers[copied++]=*(struct sockaddr_in*)&found[index];
		count++;
	}
	if(!count){
		if(servers&&capacity){
			memzero(&servers[0],sizeof(servers[0]));
			servers[0].sin_family=AF_INET;
			servers[0].sin_port=htons(DNS_PORT);
			servers[0].sin_addr.s_addr=htonl(INADDR_LOOPBACK);
		}
		count=1;
	}
	return (int)count;
}

static int dns_encode_name(
	const char *name,unsigned char *output,size_t capacity,size_t *used
){
	const char *label=name,*at=name;
	size_t out=0,total=resolver_name_length(name);
	if(!name||!output||!used||!total||total>RESOLV_NAME_MAX)return -1;
	for(;;at++){
		if((size_t)(at-name)<total&&*at!='.'&&
		   ((unsigned char)*at<=0x20||(unsigned char)*at>=0x7f))return -1;
		if((size_t)(at-name)==total||*at=='.'){
			size_t length=(size_t)(at-label);
			if(!length||length>63||out+length+1>=capacity)return -1;
			output[out++]=(unsigned char)length;
			memcpy(output+out,label,length);
			out+=length;
			if((size_t)(at-name)==total)break;
			label=at+1;
		}
	}
	output[out++]=0;
	*used=out;
	return 0;
}

static uint16_t dns_next_id(void){
	struct timespec time={0};
	uint32_t value=0;
	int saved=errno;
	if(getrandom(&value,sizeof(value),GRND_NONBLOCK)==(ssize_t)sizeof(value)){
		errno=saved;
		return (uint16_t)(value^(value>>16));
	}
	errno=saved;
	(void)clock_gettime(CLOCK_MONOTONIC,&time);
	value=(uint32_t)time.tv_nsec^((uint32_t)getpid()<<7)^
		__atomic_add_fetch(&dns_sequence,1,__ATOMIC_RELAXED);
	value^=value>>16;
	return (uint16_t)value;
}

static int dns_response_matches_query(
	const unsigned char *response,size_t response_length,
	const unsigned char *query,size_t query_length,uint16_t query_id
){
	const unsigned char *response_end=response+response_length;
	const unsigned char *query_end=query+query_length;
	char response_name[RESOLV_NAME_MAX+1],query_name[RESOLV_NAME_MAX+1];
	int response_name_length,query_name_length;
	const unsigned char *response_tail,*query_tail;
	if(response_length<DNS_HEADER_SIZE||query_length<DNS_HEADER_SIZE||
	   dns_u16(response)!=query_id||dns_u16(query)!=query_id||
	   dns_u16(response+4)!=1||dns_u16(query+4)!=1)return 0;
	response_name_length=dn_expand(
		response,response_end,response+DNS_HEADER_SIZE,
		response_name,sizeof(response_name)
	);
	query_name_length=dn_expand(
		query,query_end,query+DNS_HEADER_SIZE,query_name,sizeof(query_name)
	);
	if(response_name_length<0||query_name_length<0)return 0;
	response_tail=response+DNS_HEADER_SIZE+(size_t)response_name_length;
	query_tail=query+DNS_HEADER_SIZE+(size_t)query_name_length;
	if((size_t)(response_end-response_tail)<4||
	   (size_t)(query_end-query_tail)<4)return 0;
	return resolver_name_equal(response_name,query_name)&&
		dns_u16(response_tail)==dns_u16(query_tail)&&
		dns_u16(response_tail+2)==dns_u16(query_tail+2);
}

static int dns_build_query(
	const char *name,int class_,int type,unsigned char *query,size_t capacity,
	size_t *query_length,uint16_t *query_id
){
	size_t name_length;
	if(!name||!query||!query_length||!query_id||class_<0||class_>UINT16_MAX||
	   type<0||type>UINT16_MAX||capacity<17){
		errno=EINVAL;h_errno=NO_RECOVERY;return -1;
	}
	memzero(query,capacity);
	*query_id=dns_next_id();
	dns_put_u16(query,*query_id);
	dns_put_u16(query+2,0x0100);
	dns_put_u16(query+4,1);
	if(dns_encode_name(name,query+DNS_HEADER_SIZE,
		capacity-DNS_HEADER_SIZE-4,&name_length)<0){
		errno=EINVAL;h_errno=NO_RECOVERY;return -1;
	}
	dns_put_u16(query+DNS_HEADER_SIZE+name_length,(uint16_t)type);
	dns_put_u16(query+DNS_HEADER_SIZE+name_length+2,(uint16_t)class_);
	*query_length=DNS_HEADER_SIZE+name_length+4;
	return 0;
}

static int dns_wait_writable(int fd,int timeout){
	struct pollfd descriptor={.fd=fd,.events=POLLOUT};
	int result;
	do result=poll(&descriptor,1,timeout);while(result<0&&errno==EINTR);
	return result;
}

static int dns_response_status(
	const unsigned char*answer,size_t length,uint16_t query_id
){
	unsigned flags,rcode;
	if(length<DNS_HEADER_SIZE||dns_u16(answer)!=query_id){
		errno=EPROTO;h_errno=NO_RECOVERY;return -1;
	}
	flags=dns_u16(answer+2);
	if(!(flags&0x8000U)||(flags&0x7800U)){
		errno=EPROTO;h_errno=NO_RECOVERY;return -1;
	}
	if(flags&0x0200U){errno=EMSGSIZE;h_errno=NO_RECOVERY;return -1;}
	rcode=flags&0x000fU;
	switch(rcode){
	case 0:return (int)length;
	case 2:errno=EAGAIN;h_errno=TRY_AGAIN;return -1;
	case 3:errno=ENOENT;h_errno=HOST_NOT_FOUND;return -1;
	default:errno=EPROTO;h_errno=NO_RECOVERY;return -1;
	}
}

static int dns_wait_event(int fd,short events,uint64_t deadline){
	for(;;){
		struct pollfd descriptor={.fd=fd,.events=events};
		uint64_t now=resolver_now_ms();
		int timeout,result;
		if(now>=deadline){errno=ETIMEDOUT;return -1;}
		timeout=(int)MIN(deadline-now,(uint64_t)INT_MAX);
		do result=poll(&descriptor,1,timeout);while(result<0&&errno==EINTR);
		if(result<=0){if(!result)errno=ETIMEDOUT;return -1;}
		if(descriptor.revents&POLLNVAL){errno=EBADF;return -1;}
		if(descriptor.revents&(events|POLLERR|POLLHUP))return 0;
	}
}

static int dns_stream_send(
	int fd,const void*data,size_t length,uint64_t deadline
){
	const unsigned char*at=data;
	while(length){
		ssize_t sent=send(fd,at,length,MSG_DONTWAIT|MSG_NOSIGNAL);
		if(sent>0){at+=sent,length-=(size_t)sent;continue;}
		if(sent<0&&errno==EINTR)continue;
		if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			if(dns_wait_event(fd,POLLOUT,deadline)==0)continue;
		}
		if(!sent)errno=EPIPE;
		return -1;
	}
	return 0;
}

static int dns_stream_receive(
	int fd,void*data,size_t length,uint64_t deadline
){
	unsigned char*at=data;
	while(length){
		ssize_t received=recv(fd,at,length,MSG_DONTWAIT);
		if(received>0){at+=received,length-=(size_t)received;continue;}
		if(received<0&&errno==EINTR)continue;
		if(received<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			if(dns_wait_event(fd,POLLIN,deadline)==0)continue;
		}
		if(!received)errno=ECONNRESET;
		return -1;
	}
	return 0;
}

static int dns_exchange_tcp(
	const unsigned char*query,size_t query_length,uint16_t query_id,
	unsigned char*answer,size_t answer_length,
	const struct sockaddr_storage*server
){
	unsigned char framed[2+DNS_HEADER_SIZE+RESOLV_NAME_MAX+6],size_prefix[2];
	socklen_t server_length=resolver_server_length(server),error_length;
	uint64_t deadline=resolver_now_ms()+DNS_TIMEOUT_MS;
	uint16_t response_length;
	int fd,error=0,result;
	if(!server_length||query_length>UINT16_MAX||query_length+2>sizeof(framed)){
		errno=EINVAL;h_errno=NO_RECOVERY;return -1;
	}
	dns_put_u16(framed,(uint16_t)query_length);
	memcpy(framed+2,query,query_length);
	fd=socket(server->ss_family,
		SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,IPPROTO_TCP);
	if(fd<0){h_errno=TRY_AGAIN;return -1;}
	if(connect(fd,(const struct sockaddr*)server,server_length)<0&&
	   errno!=EINPROGRESS&&errno!=EALREADY){
		close(fd);h_errno=TRY_AGAIN;return -1;
	}
	if(dns_wait_event(fd,POLLOUT,deadline)<0)goto failed;
	error_length=sizeof(error);
	if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&error_length)<0)goto failed;
	if(error){errno=error;goto failed;}
	if(dns_stream_send(fd,framed,query_length+2,deadline)<0||
	   dns_stream_receive(fd,size_prefix,sizeof(size_prefix),deadline)<0)
		goto failed;
	response_length=dns_u16(size_prefix);
	if(response_length>answer_length){
		close(fd);errno=EMSGSIZE;h_errno=NO_RECOVERY;return -1;
	}
	if(dns_stream_receive(fd,answer,response_length,deadline)<0)goto failed;
	close(fd);
	if(!dns_response_matches_query(
		answer,response_length,query,query_length,query_id
	)){
		errno=EPROTO;h_errno=NO_RECOVERY;return -1;
	}
	return dns_response_status(answer,response_length,query_id);
	failed:
	result=errno?:EIO;
	close(fd);
	errno=result;
	h_errno=TRY_AGAIN;
	return -1;
}

static int dns_exchange_one(
	const unsigned char *query,size_t query_length,uint16_t query_id,
	unsigned char *answer,size_t answer_length,
	const struct sockaddr_storage *server
){
	socklen_t server_length=resolver_server_length(server);
	int fd;
	if(!server_length){errno=EAFNOSUPPORT;h_errno=NO_RECOVERY;return -1;}
	fd=socket(server->ss_family,
		SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,IPPROTO_UDP);
	if(fd<0){h_errno=TRY_AGAIN;return -1;}
	for(unsigned attempt=0;attempt<DNS_ATTEMPTS;attempt++){
		ssize_t sent;
		for(;;){
			sent=sendto(fd,query,query_length,MSG_DONTWAIT,
				(const struct sockaddr*)server,server_length);
			if(sent<0&&errno==EINTR)continue;
			if(sent<0&&(errno==EAGAIN||errno==EWOULDBLOCK)&&
			   dns_wait_writable(fd,100)>0)continue;
			break;
		}
		if(sent!=(ssize_t)query_length)continue;
		uint64_t deadline=resolver_now_ms()+DNS_TIMEOUT_MS;
		for(;;){
			struct pollfd descriptor={.fd=fd,.events=POLLIN};
			struct sockaddr_storage source;
			socklen_t source_length=sizeof(source);
			uint64_t now=resolver_now_ms();
			int remaining,result;
			ssize_t length;
			if(now>=deadline)break;
			remaining=(int)(deadline-now);
			do result=poll(&descriptor,1,remaining);
			while(result<0&&errno==EINTR);
			if(result<=0)break;
			if(!(descriptor.revents&(POLLIN|POLLERR|POLLHUP)))continue;
			memzero(&source,sizeof(source));
			length=recvfrom(fd,answer,answer_length,MSG_DONTWAIT,
				(struct sockaddr*)&source,&source_length);
			if(length<0&&(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK))continue;
			if(length<0)break;
			if(length<(ssize_t)DNS_HEADER_SIZE)continue;
			if(source_length<resolver_server_length(&source)||
			   !resolver_server_equal(&source,server))continue;
			if(!(dns_u16(answer+2)&0x8000)||!dns_response_matches_query(
				answer,(size_t)length,query,query_length,query_id
			))continue;
			close(fd);
			if(dns_u16(answer+2)&0x0200)
				return dns_exchange_tcp(
					query,query_length,query_id,answer,answer_length,server
				);
			return dns_response_status(answer,(size_t)length,query_id);
		}
	}
	close(fd);
	errno=ETIMEDOUT;h_errno=TRY_AGAIN;
	return -1;
}

static int dns_query_internal(
	const char *name,int class_,int type,unsigned char *answer,int answer_length,
	const struct sockaddr_storage *server,struct sockaddr_storage *used_server
){
	unsigned char query[DNS_HEADER_SIZE+RESOLV_NAME_MAX+6];
	struct sockaddr_storage servers[RESOLV_MAX_NAMESERVERS];
	size_t query_length;
	uint16_t query_id;
	int count;
	if(!answer||answer_length<DNS_HEADER_SIZE){
		errno=EINVAL;h_errno=NO_RECOVERY;return -1;
	}
	if(dns_build_query(name,class_,type,query,sizeof(query),&query_length,&query_id)<0)
		return -1;
	if(server){
		servers[0]=*server;
		if(!resolver_server_length(&servers[0])){
			errno=EAFNOSUPPORT;h_errno=NO_RECOVERY;return -1;
		}
		if(!resolver_server_port(&servers[0]))
			resolver_server_set_port(&servers[0],htons(DNS_PORT));
		count=1;
	}else count=resolv_get_nameservers_ex(servers,RESOLV_MAX_NAMESERVERS);
	for(int index=0;index<count&&index<RESOLV_MAX_NAMESERVERS;index++){
		int length=dns_exchange_one(query,query_length,query_id,answer,
			(size_t)answer_length,&servers[index]);
		if(length>=0){if(used_server)*used_server=servers[index];return length;}
		if(h_errno==HOST_NOT_FOUND||h_errno==NO_RECOVERY)return -1;
	}
	return -1;
}

int res_query_server(
	const char *name,int class_,int type,unsigned char *answer,int answer_length,
	const struct sockaddr_in *server
){
	struct sockaddr_storage storage;
	if(!server)return dns_query_internal(
		name,class_,type,answer,answer_length,NULL,NULL
	);
	memzero(&storage,sizeof(storage));
	memcpy(&storage,server,sizeof(*server));
	return dns_query_internal(
		name,class_,type,answer,answer_length,&storage,NULL
	);
}

int res_query_server_ex(
	const char *name,int class_,int type,unsigned char *answer,int answer_length,
	const struct sockaddr_storage *server
){
	return dns_query_internal(
		name,class_,type,answer,answer_length,server,NULL
	);
}

int res_query(
	const char *name,int class_,int type,unsigned char *answer,int answer_length
){
	return dns_query_internal(name,class_,type,answer,answer_length,NULL,NULL);
}

int dn_expand(
	const unsigned char *message,const unsigned char *end,
	const unsigned char *compressed,char *expanded,int length
){
	const unsigned char *at=compressed;
	size_t consumed=0,output=0,steps=0,total;
	int jumped=0;
	if(!message||!end||!compressed||!expanded||length<=0||
	   end<message||compressed<message||compressed>=end)return -1;
	total=(size_t)(end-message);
	for(;;){
		unsigned value;
		if(at>=end||++steps>total)return -1;
		value=*at++;
		if(!jumped)consumed++;
		if(!value)break;
		if((value&0xc0)==0xc0){
			size_t offset;
			if(at>=end)return -1;
			offset=((size_t)(value&0x3f)<<8)|*at++;
			if(!jumped)consumed++;
			if(offset>=total)return -1;
			at=message+offset;
			jumped=1;
			continue;
		}
		if(value&0xc0||value>63||(size_t)(end-at)<value)return -1;
		if(output){if(output+1>=(size_t)length)return -1;expanded[output++]='.';}
		if(output+value>=(size_t)length)return -1;
		for(unsigned index=0;index<value;index++){
			unsigned character=at[index];
			if(character<=0x20||character>=0x7f||character=='.'||character=='\\')
				return -1;
			expanded[output++]=(char)character;
		}
		at+=value;
		if(!jumped)consumed+=value;
	}
	expanded[output]=0;
	if(consumed>INT_MAX)return -1;
	return (int)consumed;
}

static const unsigned char *dns_skip_name(
	const unsigned char *at,const unsigned char *end
){
	while(at<end){
		unsigned value=*at++;
		if(!value)return at;
		if((value&0xc0)==0xc0)return at<end?at+1:NULL;
		if(value&0xc0||value>63||(size_t)(end-at)<value)return NULL;
		at+=value;
	}
	return NULL;
}

static const unsigned char *dns_answers_start(
	const unsigned char *packet,const unsigned char *end
){
	const unsigned char *at=packet+DNS_HEADER_SIZE;
	unsigned questions=dns_u16(packet+4);
	for(unsigned index=0;index<questions;index++){
		at=dns_skip_name(at,end);
		if(!at||(size_t)(end-at)<4)return NULL;
		at+=4;
	}
	return at;
}

static void resolv_add_address(
	struct resolv_answer *answer,const unsigned char *address,uint32_t ttl
){
	for(size_t index=0;index<answer->address_count;index++)
		if(!memcmp(&answer->addresses[index],address,4))return;
	if(answer->address_count<RESOLV_MAX_ADDRESSES){
		memcpy(&answer->addresses[answer->address_count++],address,4);
		if(!answer->ttl||ttl<answer->ttl)answer->ttl=ttl;
	}
}

static void resolv_add_address6(
	struct resolv_answer *answer,const unsigned char *address,uint32_t ttl
){
	for(size_t index=0;index<answer->address6_count;index++)
		if(!memcmp(&answer->addresses6[index],address,16))return;
	if(answer->address6_count<RESOLV_MAX_ADDRESSES){
		memcpy(&answer->addresses6[answer->address6_count++],address,16);
		if(!answer->ttl||ttl<answer->ttl)answer->ttl=ttl;
	}
}

struct dns_resource_record{
	char owner[RESOLV_NAME_MAX+1];
	uint16_t type,class_,data_length;
	uint32_t ttl;
	const unsigned char *data,*next;
};

static int dns_resource_record_read(
	const unsigned char *packet,const unsigned char *end,
	const unsigned char *at,struct dns_resource_record *record
){
	int name_length;
	if(!packet||!end||!at||!record||at<packet||at>=end)return -1;
	name_length=dn_expand(
		packet,end,at,record->owner,sizeof(record->owner)
	);
	if(name_length<0||(size_t)(end-at)<(size_t)name_length+10)return -1;
	at+=(size_t)name_length;
	record->type=dns_u16(at);
	record->class_=dns_u16(at+2);
	record->ttl=dns_u32(at+4);
	record->data_length=dns_u16(at+8);
	record->data=at+10;
	if((size_t)(end-record->data)<record->data_length)return -1;
	record->next=record->data+record->data_length;
	return 0;
}

static int resolv_find_cname(
	const unsigned char *packet,const unsigned char *end,
	const unsigned char *records_start,unsigned records,const char *owner,
	char target[RESOLV_NAME_MAX+1],uint32_t *ttl
){
	const unsigned char *at=records_start;
	int found=0;
	for(unsigned index=0;index<records;index++){
		struct dns_resource_record record;
		char candidate[RESOLV_NAME_MAX+1];
		int consumed;
		if(dns_resource_record_read(packet,end,at,&record)<0)return -1;
		at=record.next;
		if(record.class_!=C_IN||record.type!=T_CNAME||
		   !resolver_name_equal(record.owner,owner))continue;
		consumed=dn_expand(
			packet,end,record.data,candidate,sizeof(candidate)
		);
		if(consumed<0||(uint16_t)consumed!=record.data_length)return -1;
		if(found&&!resolver_name_equal(target,candidate))return -1;
		if(!found){
			strlcpy(target,candidate,RESOLV_NAME_MAX+1);
			*ttl=record.ttl;
			found=1;
		}else if(record.ttl<*ttl)*ttl=record.ttl;
	}
	return found;
}

static int resolv_follow_cnames(
	const unsigned char *packet,const unsigned char *end,
	const unsigned char *records_start,unsigned records,const char *name,
	char canonical[RESOLV_NAME_MAX+1],
	struct resolv_cname cnames[RESOLV_MAX_CNAMES],size_t *cname_count,
	uint32_t *chain_ttl
){
	strlcpy(canonical,name,RESOLV_NAME_MAX+1);
	*cname_count=0,*chain_ttl=0;
	for(;;){
		char target[RESOLV_NAME_MAX+1];
		uint32_t ttl=0;
		int found=resolv_find_cname(
			packet,end,records_start,records,canonical,target,&ttl
		);
		if(found<0)return -1;
		if(!found)return 0;
		if(*cname_count>=RESOLV_MAX_CNAMES)return -1;
		if(resolver_name_equal(name,target))return -1;
		for(size_t index=0;index<*cname_count;index++)
			if(resolver_name_equal(cnames[index].owner,target))return -1;
		strlcpy(cnames[*cname_count].owner,canonical,
			sizeof(cnames[*cname_count].owner));
		strlcpy(cnames[*cname_count].target,target,
			sizeof(cnames[*cname_count].target));
		(*cname_count)++;
		strlcpy(canonical,target,RESOLV_NAME_MAX+1);
		if(!*chain_ttl||ttl<*chain_ttl)*chain_ttl=ttl;
	}
}

static int resolv_parse_address(
	const unsigned char *packet,size_t packet_length,const char *name,
	int query_type,struct resolv_answer *answer
){
	const unsigned char *end=packet+packet_length,*at=dns_answers_start(packet,end);
	unsigned records=dns_u16(packet+6);
	uint32_t chain_ttl;
	if(!at)return -1;
	if(resolv_follow_cnames(
		packet,end,at,records,name,answer->canonical_name,
		answer->cnames,&answer->cname_count,&chain_ttl
	)<0)return -1;
	for(unsigned index=0;index<records;index++){
		struct dns_resource_record record;
		if(dns_resource_record_read(packet,end,at,&record)<0)return -1;
		at=record.next;
		if(record.class_!=C_IN||
		   !resolver_name_equal(record.owner,answer->canonical_name))continue;
		if(record.type==T_A&&query_type==T_A){
			if(record.data_length!=sizeof(struct in_addr))return -1;
			resolv_add_address(answer,record.data,record.ttl);
		}else if(record.type==T_AAAA&&query_type==T_AAAA){
			if(record.data_length!=sizeof(struct in6_addr))return -1;
			resolv_add_address6(answer,record.data,record.ttl);
		}
	}
	if(chain_ttl&&(!answer->ttl||chain_ttl<answer->ttl))answer->ttl=chain_ttl;
	return 0;
}

static void resolv_answer_set_server(
	struct resolv_answer *answer,const struct sockaddr_storage *server
){
	answer->server_address=*server;
	if(server->ss_family==AF_INET)
		answer->server=*(const struct sockaddr_in*)server;
}

static int resolv_lookup_address_ex(
	const char *name,const struct sockaddr_storage *server,
	struct resolv_answer *answer,int query_type
){
	unsigned char *packet=NULL;
	struct resolv_answer *parsed=NULL;
	char current[RESOLV_NAME_MAX+1];
	int result=-1;
	if(!name||!answer||!resolver_name_length(name)||
	   resolver_name_length(name)>RESOLV_NAME_MAX||
	   (query_type!=T_A&&query_type!=T_AAAA)){
		errno=EINVAL;h_errno=NO_RECOVERY;return -1;
	}
	memzero(answer,sizeof(*answer));
	if(!(packet=malloc(DNS_RESPONSE_SIZE))||
	   !(parsed=malloc(sizeof(*parsed)))){
		free(packet),free(parsed);errno=ENOMEM;h_errno=NO_RECOVERY;return -1;
	}
	strlcpy(current,name,sizeof(current));
	strlcpy(answer->canonical_name,name,sizeof(answer->canonical_name));
	for(;;){
		struct sockaddr_storage selected;
		int length=dns_query_internal(
			current,C_IN,query_type,packet,DNS_RESPONSE_SIZE,server,&selected
		);
		if(length<0)goto out;
		memzero(parsed,sizeof(*parsed));
		parsed->authoritative=!!(dns_u16(packet+2)&0x0400);
		if(resolv_parse_address(
			packet,(size_t)length,current,query_type,parsed
		)<0){errno=EPROTO;h_errno=NO_RECOVERY;goto out;}
		if(answer->cname_count+parsed->cname_count>RESOLV_MAX_CNAMES){
			errno=ELOOP;h_errno=NO_RECOVERY;goto out;
		}
		for(size_t index=0;index<parsed->cname_count;index++){
			const struct resolv_cname *cname=&parsed->cnames[index];
			if(resolver_name_equal(name,cname->target)){
				errno=ELOOP;h_errno=NO_RECOVERY;goto out;
			}
			for(size_t prior=0;prior<answer->cname_count;prior++)
				if(resolver_name_equal(
					answer->cnames[prior].owner,cname->target
				)){errno=ELOOP;h_errno=NO_RECOVERY;goto out;}
			answer->cnames[answer->cname_count++]=*cname;
		}
		strlcpy(answer->canonical_name,parsed->canonical_name,
			sizeof(answer->canonical_name));
		if(parsed->ttl&&(!answer->ttl||parsed->ttl<answer->ttl))
			answer->ttl=parsed->ttl;
		if((query_type==T_A&&parsed->address_count)||
		   (query_type==T_AAAA&&parsed->address6_count)){
			answer->address_count=parsed->address_count;
			memcpy(answer->addresses,parsed->addresses,
				parsed->address_count*sizeof(answer->addresses[0]));
			answer->address6_count=parsed->address6_count;
			memcpy(answer->addresses6,parsed->addresses6,
				parsed->address6_count*sizeof(answer->addresses6[0]));
			answer->authoritative=parsed->authoritative;
			resolv_answer_set_server(answer,&selected);
			result=0;
			goto out;
		}
		if(!parsed->cname_count){errno=ENOENT;h_errno=NO_DATA;goto out;}
		if(answer->cname_count>=RESOLV_MAX_CNAMES){
			errno=ELOOP;h_errno=NO_RECOVERY;goto out;
		}
		strlcpy(current,parsed->canonical_name,sizeof(current));
	}
	out:
	free(parsed),free(packet);
	return result;
}

int resolv_lookup_a_ex(
	const char *name,const struct sockaddr_storage *server,
	struct resolv_answer *answer
){
	return resolv_lookup_address_ex(name,server,answer,T_A);
}

int resolv_lookup_a(
	const char *name,const struct sockaddr_in *server,struct resolv_answer *answer
){
	struct sockaddr_storage storage;
	if(!server)return resolv_lookup_a_ex(name,NULL,answer);
	memzero(&storage,sizeof(storage));
	memcpy(&storage,server,sizeof(*server));
	return resolv_lookup_a_ex(name,&storage,answer);
}

int resolv_lookup_aaaa_ex(
	const char *name,const struct sockaddr_storage *server,
	struct resolv_answer *answer
){
	return resolv_lookup_address_ex(name,server,answer,T_AAAA);
}

int resolv_lookup_aaaa(
	const char *name,const struct sockaddr_in *server,struct resolv_answer *answer
){
	struct sockaddr_storage storage;
	if(!server)return resolv_lookup_aaaa_ex(name,NULL,answer);
	memzero(&storage,sizeof(storage));
	memcpy(&storage,server,sizeof(*server));
	return resolv_lookup_aaaa_ex(name,&storage,answer);
}

static int resolv_parse_ptr(
	const unsigned char *packet,size_t packet_length,const char *query,
	char *host,size_t host_length
){
	const unsigned char *end=packet+packet_length,*at=dns_answers_start(packet,end);
	unsigned records=dns_u16(packet+6);
	struct resolv_cname cnames[RESOLV_MAX_CNAMES];
	char canonical[RESOLV_NAME_MAX+1];
	size_t cname_count;
	uint32_t chain_ttl;
	if(!at)return -1;
	if(resolv_follow_cnames(
		packet,end,at,records,query,canonical,cnames,&cname_count,&chain_ttl
	)<0)return -1;
	for(unsigned index=0;index<records;index++){
		struct dns_resource_record record;
		if(dns_resource_record_read(packet,end,at,&record)<0)return -1;
		at=record.next;
		if(record.class_==C_IN&&record.type==T_PTR&&
		   resolver_name_equal(record.owner,canonical)){
			int consumed;
			if(host_length>INT_MAX)return -1;
			consumed=dn_expand(packet,end,record.data,host,(int)host_length);
			if(consumed<0||(uint16_t)consumed!=record.data_length)return -1;
			return 0;
		}
	}
	return 1;
}

static int resolv_ptr_name(
	int family,const void *address,char *query,size_t query_length
){
	static const char hex[]="0123456789abcdef";
	const unsigned char *bytes=address;
	char *at=query;
	if(family==AF_INET){
		if(query_length<32)return -1;
		snprintf(query,query_length,"%u.%u.%u.%u.in-addr.arpa",
			bytes[3],bytes[2],bytes[1],bytes[0]);
		return 0;
	}
	if(family!=AF_INET6||query_length<sizeof("ip6.arpa")+64)return -1;
	for(int index=15;index>=0;index--){
		*at++=hex[bytes[index]&0x0f],*at++='.';
		*at++=hex[bytes[index]>>4],*at++='.';
	}
	strcpy(at,"ip6.arpa");
	return 0;
}

int resolv_lookup_ptr_ex(
	int family,const void *address,const struct sockaddr_storage *server,
	char *host,size_t host_length,struct sockaddr_storage *used_server
){
	unsigned char *packet;
	char query[96];
	struct sockaddr_storage selected;
	int length,result;
	if(!address||!host||!host_length||
	   resolv_ptr_name(family,address,query,sizeof(query))<0){
		errno=EINVAL;h_errno=NO_RECOVERY;return -1;
	}
	packet=malloc(DNS_RESPONSE_SIZE);
	if(!packet){errno=ENOMEM;h_errno=NO_RECOVERY;return -1;}
	length=dns_query_internal(query,C_IN,T_PTR,packet,DNS_RESPONSE_SIZE,server,&selected);
	if(length<0){free(packet);return -1;}
	result=resolv_parse_ptr(packet,(size_t)length,query,host,host_length);
	free(packet);
	if(result<0){errno=EPROTO;h_errno=NO_RECOVERY;return -1;}
	if(result>0){errno=ENOENT;h_errno=NO_DATA;return -1;}
	if(used_server)*used_server=selected;
	return 0;
}

int resolv_lookup_ptr(
	struct in_addr address,const struct sockaddr_in *server,
	char *host,size_t host_length,struct sockaddr_in *used_server
){
	struct sockaddr_storage storage,selected;
	const struct sockaddr_storage *selected_server=NULL;
	if(server){
		memzero(&storage,sizeof(storage));
		memcpy(&storage,server,sizeof(*server));
		selected_server=&storage;
	}
	int result=resolv_lookup_ptr_ex(
		AF_INET,&address,selected_server,host,host_length,
		used_server?&selected:NULL
	);
	if(!result&&used_server){
		memzero(used_server,sizeof(*used_server));
		if(selected.ss_family==AF_INET)
			*used_server=*(const struct sockaddr_in*)&selected;
	}
	return result;
}

struct resolver_address{
	int family;
	uint32_t scope_id;
	union{
		struct in_addr v4;
		struct in6_addr v6;
	}address;
};

#define RESOLVER_MAX_RESULTS (RESOLV_MAX_ADDRESSES*2)
#define RESOLVER_CONFIG_IPV4 0x01U
#define RESOLVER_CONFIG_IPV6 0x02U

static size_t resolver_address_size(int family){
	return family==AF_INET?sizeof(struct in_addr):sizeof(struct in6_addr);
}

static int resolver_parse_ipv6_address(
	const char *text,struct resolver_address *address
){
	char buffer[INET6_ADDRSTRLEN+IFNAMSIZ+1],*scope,*end;
	unsigned long scope_id=0;
	int saved=errno;
	if(!text||!address||strlen(text)>=sizeof(buffer))return 0;
	strcpy(buffer,text);
	scope=strrchr(buffer,'%');
	if(scope){
		*scope++=0;
		if(!*scope)return 0;
		errno=0;
		scope_id=strtoul(scope,&end,10);
		if(errno||*end){
			errno=0;
			scope_id=if_nametoindex(scope);
			if(!scope_id){errno=saved;return 0;}
		}
		if(scope_id>UINT32_MAX){errno=saved;return 0;}
	}
	if(inet_pton(AF_INET6,buffer,&address->address.v6)!=1){
		errno=saved;
		return 0;
	}
	address->family=AF_INET6;
	address->scope_id=(uint32_t)scope_id;
	errno=saved;
	return 1;
}

static int resolver_hex_value(char value){
	if(value>='0'&&value<='9')return value-'0';
	if(value>='a'&&value<='f')return value-'a'+10;
	if(value>='A'&&value<='F')return value-'A'+10;
	return -1;
}

static int resolver_ipv4_configured(void){
	struct if_nameindex *names=if_nameindex();
	int fd,saved=errno,found=0;
	if(!names)return 0;
	fd=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0);
	if(fd<0){
		if_freenameindex(names);
		errno=saved;
		return 0;
	}
	for(struct if_nameindex *entry=names;entry->if_index;entry++){
		struct ifreq request={0};
		struct sockaddr_in *address;
		strlcpy(request.ifr_name,entry->if_name,sizeof(request.ifr_name));
		if(ioctl(fd,SIOCGIFADDR,&request)<0)continue;
		address=(struct sockaddr_in*)&request.ifr_addr;
		if(address->sin_family!=AF_INET||!address->sin_addr.s_addr)continue;
		if((ntohl(address->sin_addr.s_addr)&0xff000000U)==0x7f000000U)continue;
		found=1;
		break;
	}
	close(fd);
	if_freenameindex(names);
	errno=saved;
	return found;
}

static int resolver_ipv6_configured(void){
	char *buffer=resolver_read_file("/proc/net/if_inet6"),*cursor,*line;
	int saved=errno,found=0;
	if(!buffer)return 0;
	cursor=buffer;
	while((line=resolver_line(&cursor))){
		char *at=line,*text=resolver_token(&at);
		unsigned char address[sizeof(struct in6_addr)];
		int valid=1,nonzero=0,loopback=1;
		if(!text||strlen(text)!=sizeof(address)*2)continue;
		for(unsigned index=0;index<sizeof(address);index++){
			int high=resolver_hex_value(text[index*2]);
			int low=resolver_hex_value(text[index*2+1]);
			if(high<0||low<0){valid=0;break;}
			address[index]=(unsigned char)((high<<4)|low);
		}
		if(!valid)continue;
		for(unsigned index=0;index<sizeof(address);index++)
			if(address[index]){nonzero=1;break;}
		if(!nonzero)continue;
		for(unsigned index=0;index<sizeof(address)-1;index++)
			if(address[index]){loopback=0;break;}
		if(loopback&&address[sizeof(address)-1]==1)continue;
		found=1;
		break;
	}
	free(buffer);
	errno=saved;
	return found;
}

static unsigned resolver_configured_families(void){
	unsigned configured=0;
	if(resolver_ipv4_configured())configured|=RESOLVER_CONFIG_IPV4;
	if(resolver_ipv6_configured())configured|=RESOLVER_CONFIG_IPV6;
	return configured;
}

static int resolver_family_allowed(
	int family,unsigned configured,int flags
){
	if(!(flags&AI_ADDRCONFIG)||!configured)return 1;
	return family==AF_INET?
		!!(configured&RESOLVER_CONFIG_IPV4):
		!!(configured&RESOLVER_CONFIG_IPV6);
}

static int resolver_address_allowed(
	const struct resolver_address *address,unsigned configured,int flags
){
	if(!(flags&AI_ADDRCONFIG)||!configured)return 1;
	if(address->family==AF_INET)return !!(configured&RESOLVER_CONFIG_IPV4);
	if(IN6_IS_ADDR_V4MAPPED(&address->address.v6))
		return !!(configured&RESOLVER_CONFIG_IPV4);
	return !!(configured&RESOLVER_CONFIG_IPV6);
}

static size_t resolver_filter_addresses(
	struct resolver_address addresses[RESOLVER_MAX_RESULTS],size_t count,
	unsigned configured,int flags
){
	size_t kept=0;
	for(size_t index=0;index<count;index++)
		if(resolver_address_allowed(&addresses[index],configured,flags))
			addresses[kept++]=addresses[index];
	return kept;
}

static size_t hosts_lookup(
	const char *name,int family,
	struct resolver_address addresses[RESOLVER_MAX_RESULTS],char *canonical,
	size_t canonical_length
){
	char *buffer=resolver_read_file("/etc/hosts"),*cursor,*line;
	size_t count=0;
	if(!buffer)return 0;
	cursor=buffer;
	while((line=resolver_line(&cursor))){
		char *at=line,*address_text=resolver_token(&at),*primary;
		struct resolver_address address;
		int matched=0;
		memzero(&address,sizeof(address));
		if(!address_text)continue;
		if((family==AF_UNSPEC||family==AF_INET)&&
		   inet_pton(AF_INET,address_text,&address.address.v4)==1)
			address.family=AF_INET;
		else if((family==AF_UNSPEC||family==AF_INET6)&&
		        inet_pton(AF_INET6,address_text,&address.address.v6)==1)
			address.family=AF_INET6;
		else continue;
		primary=resolver_token(&at);
		if(!primary)continue;
		if(resolver_name_equal(name,primary))matched=1;
		for(char *alias;!matched&&(alias=resolver_token(&at));)
			if(resolver_name_equal(name,alias))matched=1;
		if(!matched)continue;
		if(!count&&canonical&&canonical_length)
			strlcpy(canonical,primary,canonical_length);
		for(size_t index=0;index<count;index++)
			if(addresses[index].family==address.family&&
			   !memcmp(&addresses[index].address,&address.address,
				resolver_address_size(address.family))){matched=0;break;}
		if(matched&&count<RESOLVER_MAX_RESULTS)addresses[count++]=address;
	}
	free(buffer);
	return count;
}

static int hosts_reverse(
	int family,const void *address,char *name,size_t name_length
){
	char *buffer=resolver_read_file("/etc/hosts"),*cursor,*line;
	if(!buffer)return -1;
	cursor=buffer;
	while((line=resolver_line(&cursor))){
		char *at=line,*address_text=resolver_token(&at),*primary;
		unsigned char candidate[sizeof(struct in6_addr)];
		if(!address_text||inet_pton(family,address_text,candidate)!=1||
		   memcmp(candidate,address,resolver_address_size(family)))continue;
		primary=resolver_token(&at);
		if(!primary)continue;
		if(strlcpy(name,primary,name_length)>=name_length){free(buffer);return -2;}
		free(buffer);
		return 0;
	}
	free(buffer);
	return -1;
}

struct resolver_service{
	const char *name;
	uint16_t port;
	uint8_t protocol;
};

static const struct resolver_service resolver_services[]={
	{"echo",7,IPPROTO_TCP},{"echo",7,IPPROTO_UDP},
	{"ftp",21,IPPROTO_TCP},{"ssh",22,IPPROTO_TCP},
	{"telnet",23,IPPROTO_TCP},{"smtp",25,IPPROTO_TCP},
	{"domain",53,IPPROTO_TCP},{"domain",53,IPPROTO_UDP},
	{"http",80,IPPROTO_TCP},{"ntp",123,IPPROTO_UDP},
	{"https",443,IPPROTO_TCP},{NULL,0,0},
};

static int service_protocol(const char *text){
	if(!strcasecmp(text,"tcp"))return IPPROTO_TCP;
	if(!strcasecmp(text,"udp"))return IPPROTO_UDP;
	return 0;
}

static int service_file_lookup(
	const char *name,int requested_protocol,uint16_t *port,int *protocol
){
	char *buffer=resolver_read_file("/etc/services"),*cursor,*line;
	if(!buffer)return 0;
	cursor=buffer;
	while((line=resolver_line(&cursor))){
		char *at=line,*primary=resolver_token(&at),*port_protocol,*slash;
		unsigned long parsed;
		int entry_protocol,matched;
		char *end;
		if(!primary||(port_protocol=resolver_token(&at))==NULL)continue;
		slash=strchr(port_protocol,'/');
		if(!slash)continue;
		*slash++=0;
		entry_protocol=service_protocol(slash);
		if(!entry_protocol||(requested_protocol&&entry_protocol!=requested_protocol))continue;
		matched=!strcasecmp(name,primary);
		for(char *alias;!matched&&(alias=resolver_token(&at));)
			matched=!strcasecmp(name,alias);
		if(!matched)continue;
		errno=0;parsed=strtoul(port_protocol,&end,10);
		if(errno||*end||parsed>UINT16_MAX)continue;
		*port=(uint16_t)parsed,*protocol=entry_protocol;
		free(buffer);
		return 1;
	}
	free(buffer);
	return 0;
}

static int service_lookup(
	const char *name,int requested_protocol,uint16_t *port,int *protocol
){
	if(service_file_lookup(name,requested_protocol,port,protocol))return 1;
	for(size_t index=0;resolver_services[index].name;index++){
		const struct resolver_service *entry=&resolver_services[index];
		if(strcasecmp(name,entry->name)||
		   (requested_protocol&&requested_protocol!=entry->protocol))continue;
		*port=entry->port,*protocol=entry->protocol;
		return 1;
	}
	return 0;
}

static int service_reverse(
	uint16_t port,int protocol,char *name,size_t name_length
){
	char *buffer=resolver_read_file("/etc/services"),*cursor,*line;
	if(buffer){
		cursor=buffer;
		while((line=resolver_line(&cursor))){
			char *at=line,*primary=resolver_token(&at),*port_protocol,*slash,*end;
			unsigned long parsed;
			if(!primary||(port_protocol=resolver_token(&at))==NULL)continue;
			slash=strchr(port_protocol,'/');
			if(!slash)continue;
			*slash++=0;
			errno=0;parsed=strtoul(port_protocol,&end,10);
			if(errno||*end||parsed!=port||service_protocol(slash)!=protocol)continue;
			if(strlcpy(name,primary,name_length)>=name_length){
				free(buffer);return -1;
			}
			free(buffer);
			return 1;
		}
		free(buffer);
	}
	for(size_t index=0;resolver_services[index].name;index++)
		if(resolver_services[index].port==port&&
		   resolver_services[index].protocol==protocol){
			if(strlcpy(name,resolver_services[index].name,name_length)>=name_length)
				return -1;
			return 1;
		}
	return 0;
}

static int addrinfo_service(
	const char *service,int flags,int *socktype,int *protocol,in_port_t *port
){
	unsigned long value;
	char *end;
	int requested_protocol=*protocol;
	uint16_t host_port;
	if(*socktype&&*socktype!=SOCK_STREAM&&*socktype!=SOCK_DGRAM&&
	   *socktype!=SOCK_RAW)return EAI_SOCKTYPE;
	if(*socktype==SOCK_STREAM){
		if(requested_protocol&&requested_protocol!=IPPROTO_TCP)return EAI_SOCKTYPE;
		requested_protocol=IPPROTO_TCP;
	}else if(*socktype==SOCK_DGRAM){
		if(requested_protocol&&requested_protocol!=IPPROTO_UDP)return EAI_SOCKTYPE;
		requested_protocol=IPPROTO_UDP;
	}else if(requested_protocol==IPPROTO_TCP)*socktype=SOCK_STREAM;
	else if(requested_protocol==IPPROTO_UDP)*socktype=SOCK_DGRAM;
	else if(requested_protocol)*socktype=SOCK_RAW;
	if(!service||!*service){*protocol=requested_protocol;*port=0;return 0;}
	errno=0;value=strtoul(service,&end,10);
	if(!errno&&*end==0){
		if(value>UINT16_MAX)return EAI_SERVICE;
		*protocol=requested_protocol,*port=htons((uint16_t)value);
		return 0;
	}
	if(flags&AI_NUMERICSERV)return EAI_NONAME;
	if(*socktype==SOCK_RAW)return EAI_SERVICE;
	if(!service_lookup(service,requested_protocol,&host_port,protocol))return EAI_SERVICE;
	if(!*socktype)*socktype=*protocol==IPPROTO_TCP?SOCK_STREAM:SOCK_DGRAM;
	*port=htons(host_port);
	return 0;
}

struct addrinfo_service_result{
	int socktype,protocol;
	in_port_t port;
};

static int addrinfo_services(
	const char *service,int flags,int socktype,int protocol,
	struct addrinfo_service_result results[3],size_t *count
){
	static const int socket_types[]={SOCK_STREAM,SOCK_DGRAM,SOCK_RAW};
	static const int protocols[]={IPPROTO_TCP,IPPROTO_UDP,0};
	char *end=NULL;
	unsigned long value=0;
	int numeric=!service||!*service;
	int first_error=EAI_SERVICE;
	*count=0;
	if(service&&*service){
		int saved=errno;
		errno=0;
		value=strtoul(service,&end,10);
		numeric=!errno&&end!=service&&*end==0&&value<=UINT16_MAX;
		errno=saved;
	}
	if(socktype||protocol){
		int result=addrinfo_service(
			service,flags,&socktype,&protocol,&results[0].port
		);
		if(result)return result;
		results[0].socktype=socktype,results[0].protocol=protocol;
		*count=1;
		return 0;
	}
	for(size_t index=0;index<ARRAY_SIZE(socket_types);index++){
		int candidate_type=socket_types[index];
		int candidate_protocol=protocols[index];
		int result;
		if(index==2&&!numeric)continue;
		result=addrinfo_service(
			service,flags,&candidate_type,&candidate_protocol,
			&results[*count].port
		);
		if(result){
			if(!*count)first_error=result;
			continue;
		}
		results[*count].socktype=candidate_type;
		results[*count].protocol=candidate_protocol;
		(*count)++;
	}
	return *count?0:first_error;
}

void freeaddrinfo(struct addrinfo *result){
	while(result){
		struct addrinfo *next=result->ai_next;
		free(result->ai_addr);
		free(result->ai_canonname);
		free(result);
		result=next;
	}
}

static int addrinfo_append(
	struct addrinfo **head,struct addrinfo **tail,
	const struct resolver_address *address,
	in_port_t port,int flags,int socktype,int protocol,const char *canonical
){
	struct addrinfo *entry=calloc(1,sizeof(*entry));
	if(!entry){errno=ENOMEM;return EAI_MEMORY;}
	if(address->family==AF_INET){
		struct sockaddr_in *socket_address=calloc(1,sizeof(*socket_address));
		if(!socket_address){free(entry);errno=ENOMEM;return EAI_MEMORY;}
		socket_address->sin_family=AF_INET;
		socket_address->sin_port=port;
		socket_address->sin_addr=address->address.v4;
		entry->ai_addrlen=sizeof(*socket_address);
		entry->ai_addr=(struct sockaddr*)socket_address;
	}else{
		struct sockaddr_in6 *socket_address=calloc(1,sizeof(*socket_address));
		if(!socket_address){free(entry);errno=ENOMEM;return EAI_MEMORY;}
		socket_address->sin6_family=AF_INET6;
		socket_address->sin6_port=port;
		socket_address->sin6_addr=address->address.v6;
		socket_address->sin6_scope_id=address->scope_id;
		entry->ai_addrlen=sizeof(*socket_address);
		entry->ai_addr=(struct sockaddr*)socket_address;
	}
	entry->ai_flags=flags;
	entry->ai_family=address->family;
	entry->ai_socktype=socktype;
	entry->ai_protocol=protocol;
	if(canonical){
		entry->ai_canonname=strdup(canonical);
		if(!entry->ai_canonname){freeaddrinfo(entry);errno=ENOMEM;return EAI_MEMORY;}
	}
	if(*tail)(*tail)->ai_next=entry;
	else *head=entry;
	*tail=entry;
	return 0;
}

static int herror_to_eai(void){
	switch(h_errno){
	case HOST_NOT_FOUND:case NO_DATA:return EAI_NONAME;
	case TRY_AGAIN:return EAI_AGAIN;
	default:return errno==ENOMEM?EAI_MEMORY:EAI_FAIL;
	}
}

static void resolver_map_v4(
	struct resolver_address *output,const struct in_addr *address
){
	memzero(output,sizeof(*output));
	output->family=AF_INET6;
	output->address.v6.s6_addr[10]=0xff;
	output->address.v6.s6_addr[11]=0xff;
	memcpy(output->address.v6.s6_addr+12,address,sizeof(*address));
}

static size_t resolver_dns_results(
	const char *node,int family,int flags,
	struct resolver_address addresses[RESOLVER_MAX_RESULTS],char *canonical,
	int *last_error,unsigned configured
){
	struct resolv_answer *answer=malloc(sizeof(*answer));
	size_t count=0;
	int ipv6_error=EAI_NONAME;
	if(!answer){errno=ENOMEM;*last_error=EAI_MEMORY;return 0;}
	if((family==AF_UNSPEC||family==AF_INET)&&
	   resolver_family_allowed(AF_INET,configured,flags)){
		if(resolv_lookup_a(node,NULL,answer)==0){
			for(size_t index=0;index<answer->address_count&&count<RESOLVER_MAX_RESULTS;
			    index++){
				addresses[count].family=AF_INET;
				addresses[count].scope_id=0;
				addresses[count++].address.v4=answer->addresses[index];
			}
			strlcpy(canonical,answer->canonical_name,RESOLV_NAME_MAX+1);
		}else *last_error=herror_to_eai();
	}
	if((family==AF_UNSPEC||family==AF_INET6)&&
	   resolver_family_allowed(AF_INET6,configured,flags)){
		if(resolv_lookup_aaaa(node,NULL,answer)==0){
			for(size_t index=0;index<answer->address6_count&&count<RESOLVER_MAX_RESULTS;
			    index++){
				addresses[count].family=AF_INET6;
				addresses[count].scope_id=0;
				addresses[count++].address.v6=answer->addresses6[index];
			}
			if(!canonical[0])strlcpy(canonical,answer->canonical_name,
				RESOLV_NAME_MAX+1);
		}else ipv6_error=herror_to_eai();
	}
	if(family==AF_INET6&&(flags&AI_V4MAPPED)&&
	   resolver_family_allowed(AF_INET,configured,flags)&&
	   ((flags&AI_ALL)||!count)){
		if(resolv_lookup_a(node,NULL,answer)==0){
			for(size_t index=0;index<answer->address_count&&count<RESOLVER_MAX_RESULTS;
			    index++)resolver_map_v4(&addresses[count++],&answer->addresses[index]);
			if(!canonical[0])strlcpy(canonical,answer->canonical_name,
				RESOLV_NAME_MAX+1);
		}else if(!count)*last_error=herror_to_eai();
	}
	if(!count&&family!=AF_INET)*last_error=ipv6_error;
	free(answer);
	return count;
}

int getaddrinfo(
	const char *node,const char *service,const struct addrinfo *hints,
	struct addrinfo **result
){
	struct resolver_address addresses[RESOLVER_MAX_RESULTS];
	struct addrinfo_service_result services[3];
	struct addrinfo *head=NULL,*tail=NULL;
	struct in_addr mapped_address;
	char canonical[RESOLV_NAME_MAX+1]={0};
	int flags=0,family=AF_UNSPEC,socktype=0,protocol=0,error;
	unsigned configured=0;
	size_t count=0,service_count=0;
	if(!result)return EAI_FAIL;
	*result=NULL;
	if(hints){
		flags=hints->ai_flags,family=hints->ai_family;
		socktype=hints->ai_socktype,protocol=hints->ai_protocol;
	}
	if(flags&~(AI_PASSIVE|AI_CANONNAME|AI_NUMERICHOST|AI_V4MAPPED|AI_ALL|
	   AI_ADDRCONFIG|AI_NUMERICSERV))return EAI_BADFLAGS;
	if((flags&AI_ALL)&&!(flags&AI_V4MAPPED))return EAI_BADFLAGS;
	if(family!=AF_UNSPEC&&family!=AF_INET&&family!=AF_INET6)return EAI_FAMILY;
	if(!node&&!service)return EAI_NONAME;
	if(!node&&(flags&AI_CANONNAME))return EAI_BADFLAGS;
	error=addrinfo_services(
		service,flags,socktype,protocol,services,&service_count
	);
	if(error)return error;
	if(!node){
		if(family==AF_UNSPEC||family==AF_INET){
			addresses[count].family=AF_INET;
			addresses[count].scope_id=0;
			addresses[count++].address.v4.s_addr=
				htonl(flags&AI_PASSIVE?INADDR_ANY:INADDR_LOOPBACK);
		}
		if(family==AF_INET6||family==AF_UNSPEC){
			addresses[count].family=AF_INET6;
			addresses[count].scope_id=0;
			addresses[count++].address.v6=flags&AI_PASSIVE?
				in6addr_any:in6addr_loopback;
		}
	}else if((family==AF_UNSPEC||family==AF_INET)&&
	         inet_pton(AF_INET,node,&addresses[0].address.v4)==1){
		addresses[0].family=AF_INET,addresses[0].scope_id=0,count=1;
		strlcpy(canonical,node,sizeof(canonical));
	}else if((family==AF_UNSPEC||family==AF_INET6)&&
	         resolver_parse_ipv6_address(node,&addresses[0])){
		count=1;
		strlcpy(canonical,node,sizeof(canonical));
	}else if(family==AF_INET6&&(flags&AI_V4MAPPED)&&
	         inet_pton(AF_INET,node,&mapped_address)==1){
		resolver_map_v4(&addresses[0],&mapped_address);
		count=1;
		strlcpy(canonical,node,sizeof(canonical));
	}else{
		struct resolver_address other_family;
		struct in_addr other_v4;
		if(!*node)return EAI_NONAME;
		if((family==AF_INET&&resolver_parse_ipv6_address(node,&other_family))||
		   (family==AF_INET6&&inet_pton(AF_INET,node,&other_v4)==1))
			return EAI_ADDRFAMILY;
		if(flags&AI_NUMERICHOST)return EAI_NONAME;
		if(flags&AI_ADDRCONFIG)configured=resolver_configured_families();
		count=hosts_lookup(node,family,addresses,canonical,sizeof(canonical));
		count=resolver_filter_addresses(addresses,count,configured,flags);
		if(family==AF_INET6&&(flags&AI_V4MAPPED)&&
		   ((flags&AI_ALL)||!count)){
			struct resolver_address ipv4[RESOLVER_MAX_RESULTS];
			char mapped_canonical[RESOLV_NAME_MAX+1]={0};
			size_t ipv4_count=hosts_lookup(node,AF_INET,ipv4,mapped_canonical,
				sizeof(mapped_canonical));
			ipv4_count=resolver_filter_addresses(
				ipv4,ipv4_count,configured,flags
			);
			for(size_t index=0;index<ipv4_count&&count<RESOLVER_MAX_RESULTS;index++)
				resolver_map_v4(&addresses[count++],&ipv4[index].address.v4);
			if(!canonical[0]&&mapped_canonical[0])
				strlcpy(canonical,mapped_canonical,sizeof(canonical));
		}
		if(!count){
			error=EAI_NONAME;
			count=resolver_dns_results(
				node,family,flags,addresses,canonical,&error,configured
			);
			if(!count)return error;
		}
	}
	if(!count){
		if(flags&AI_NUMERICHOST)return EAI_NONAME;
		error=EAI_NONAME;
		count=resolver_dns_results(
			node,family,flags,addresses,canonical,&error,configured
		);
		if(!count)return error;
	}
	for(size_t index=0;index<count;index++)
		for(size_t service_index=0;service_index<service_count;service_index++){
			const struct addrinfo_service_result *entry=&services[service_index];
			error=addrinfo_append(
				&head,&tail,&addresses[index],entry->port,flags,
				entry->socktype,entry->protocol,
				(flags&AI_CANONNAME)&&!index&&!service_index?canonical:NULL
			);
			if(error){freeaddrinfo(head);return error;}
		}
	*result=head;
	return 0;
}

const char *gai_strerror(int error){
	switch(error){
	case 0:return "Success";
	case EAI_BADFLAGS:return "Invalid value for ai_flags";
	case EAI_NONAME:return "Name or service not known";
	case EAI_AGAIN:return "Temporary failure in name resolution";
	case EAI_FAIL:return "Non-recoverable failure in name resolution";
	case EAI_NODATA:return "No address associated with name";
	case EAI_FAMILY:return "Address family not supported";
	case EAI_ADDRFAMILY:return "Address family for hostname not supported";
	case EAI_SOCKTYPE:return "Socket type not supported";
	case EAI_SERVICE:return "Servname not supported for ai_socktype";
	case EAI_MEMORY:return "Memory allocation failure";
	case EAI_SYSTEM:return "System error";
	case EAI_OVERFLOW:return "Argument buffer overflow";
	default:return "Unknown error";
	}
}

static int nameinfo_copy(char *output,socklen_t length,const char *value){
	if(!output)return 0;
	if(!length||strlcpy(output,value,length)>=length)return EAI_OVERFLOW;
	return 0;
}

static int nameinfo_numeric_host(
	int family,const void *address,uint32_t scope_id,
	char output[NI_MAXHOST]
){
	char address_text[INET6_ADDRSTRLEN];
	if(!inet_ntop(family,address,address_text,sizeof(address_text)))return EAI_SYSTEM;
	if(family!=AF_INET6||!scope_id){
		strlcpy(output,address_text,NI_MAXHOST);
		return 0;
	}
	char scope[IFNAMSIZ+16];
	const struct in6_addr *address6=address;
	if((IN6_IS_ADDR_LINKLOCAL(address6)||IN6_IS_ADDR_MULTICAST(address6))&&
	   if_indextoname(scope_id,scope)==NULL)
		snprintf(scope,sizeof(scope),"%u",scope_id);
	else if(!IN6_IS_ADDR_LINKLOCAL(address6)&&!IN6_IS_ADDR_MULTICAST(address6))
		snprintf(scope,sizeof(scope),"%u",scope_id);
	if(snprintf(output,NI_MAXHOST,"%s%%%s",address_text,scope)>=NI_MAXHOST)
		return EAI_OVERFLOW;
	return 0;
}

int getnameinfo(
	const struct sockaddr *address,socklen_t address_length,
	char *host,socklen_t host_length,char *service,socklen_t service_length,
	int flags
){
	const void *host_address;
	in_port_t network_port;
	uint32_t scope_id=0;
	int family,lookup_family;
	char host_buffer[NI_MAXHOST],service_buffer[NI_MAXSERV];
	int error,named=0;
	if(flags&~(NI_NUMERICHOST|NI_NUMERICSERV|NI_NOFQDN|NI_NAMEREQD|NI_DGRAM))
		return EAI_BADFLAGS;
	if(!address)return EAI_FAMILY;
	family=address->sa_family;
	if(family==AF_INET){
		const struct sockaddr_in *inet=(const struct sockaddr_in*)address;
		if(address_length<sizeof(*inet))return EAI_FAMILY;
		host_address=&inet->sin_addr,network_port=inet->sin_port;
	}else if(family==AF_INET6){
		const struct sockaddr_in6 *inet6=(const struct sockaddr_in6*)address;
		if(address_length<sizeof(*inet6))return EAI_FAMILY;
		host_address=&inet6->sin6_addr,network_port=inet6->sin6_port;
		scope_id=inet6->sin6_scope_id;
	}else return EAI_FAMILY;
	lookup_family=family;
	if(!host&&!service)return EAI_NONAME;
	if(host){
		if(!(flags&NI_NUMERICHOST)){
			const void *lookup_address=host_address;
			if(family==AF_INET6&&
			   IN6_IS_ADDR_V4MAPPED((const struct in6_addr*)host_address)){
				lookup_family=AF_INET;
				lookup_address=(const unsigned char*)host_address+12;
			}
			error=hosts_reverse(
				lookup_family,lookup_address,host_buffer,sizeof(host_buffer)
			);
			if(!error)named=1;
			else if(error==-2)return EAI_OVERFLOW;
			else if(resolv_lookup_ptr_ex(
				lookup_family,lookup_address,NULL,host_buffer,sizeof(host_buffer),NULL
			)==0)named=1;
		}
		if(!named){
			if(flags&NI_NAMEREQD)
				return flags&NI_NUMERICHOST?EAI_NONAME:herror_to_eai();
			if((error=nameinfo_numeric_host(
				family,host_address,scope_id,host_buffer
			)))return error;
		}else if(flags&NI_NOFQDN){
			char *dot=strchr(host_buffer,'.');
			if(dot)*dot=0;
		}
		if((error=nameinfo_copy(host,host_length,host_buffer)))return error;
	}
	if(service){
		const char *service_name=NULL;
		uint16_t port=ntohs(network_port);
		if(!(flags&NI_NUMERICSERV)){
			int found=service_reverse(port,
				flags&NI_DGRAM?IPPROTO_UDP:IPPROTO_TCP,
				service_buffer,sizeof(service_buffer));
			if(found<0)return EAI_OVERFLOW;
			if(found)service_name=service_buffer;
		}
		if(!service_name){
			snprintf(service_buffer,sizeof(service_buffer),"%u",port);
			service_name=service_buffer;
		}
		if((error=nameinfo_copy(service,service_length,service_name)))return error;
	}
	return 0;
}

static struct hostent legacy_host;
static char legacy_name[RESOLV_NAME_MAX+1];
static char *legacy_aliases[1];
static unsigned char legacy_addresses[RESOLV_MAX_ADDRESSES][sizeof(struct in6_addr)];
static char *legacy_address_list[RESOLV_MAX_ADDRESSES+1];

static struct hostent *legacy_prepare(
	const char *name,int family,const void *addresses,size_t count,size_t stride
){
	size_t address_size=resolver_address_size(family);
	if(!count){h_errno=NO_DATA;return NULL;}
	strlcpy(legacy_name,name,sizeof(legacy_name));
	for(size_t index=0;index<count;index++){
		memcpy(legacy_addresses[index],(const unsigned char*)addresses+index*stride,
			address_size);
		legacy_address_list[index]=(char*)&legacy_addresses[index];
	}
	legacy_address_list[count]=NULL;
	legacy_aliases[0]=NULL;
	legacy_host.h_name=legacy_name;
	legacy_host.h_aliases=legacy_aliases;
	legacy_host.h_addrtype=family;
	legacy_host.h_length=(int)address_size;
	legacy_host.h_addr_list=legacy_address_list;
	return &legacy_host;
}

struct hostent *gethostbyname2(const char *name,int family){
	struct addrinfo hints={.ai_family=family,.ai_socktype=SOCK_STREAM,
		.ai_flags=AI_CANONNAME},*list=NULL,*at;
	unsigned char addresses[RESOLV_MAX_ADDRESSES][sizeof(struct in6_addr)];
	const char *canonical=name;
	size_t count=0;
	int result;
	if(family!=AF_INET&&family!=AF_INET6){
		h_errno=NO_RECOVERY;errno=EAFNOSUPPORT;return NULL;
	}
	result=getaddrinfo(name,NULL,&hints,&list);
	if(result){
		if(result==EAI_AGAIN)h_errno=TRY_AGAIN;
		else if(result==EAI_NONAME)h_errno=HOST_NOT_FOUND;
		else h_errno=NO_RECOVERY;
		return NULL;
	}
	for(at=list;at&&count<RESOLV_MAX_ADDRESSES;at=at->ai_next){
		if(at->ai_canonname)canonical=at->ai_canonname;
		if(family==AF_INET)
			memcpy(addresses[count++],
				&((struct sockaddr_in*)at->ai_addr)->sin_addr,sizeof(struct in_addr));
		else memcpy(addresses[count++],
			&((struct sockaddr_in6*)at->ai_addr)->sin6_addr,sizeof(struct in6_addr));
	}
	struct hostent *host=legacy_prepare(canonical,family,addresses,count,
		sizeof(addresses[0]));
	freeaddrinfo(list);
	return host;
}

struct hostent *gethostbyname(const char *name){return gethostbyname2(name,AF_INET);}

struct hostent *gethostbyaddr(const void *address,socklen_t length,int family){
	struct sockaddr_storage storage={0};
	struct sockaddr *socket_address=(struct sockaddr*)&storage;
	socklen_t socket_length;
	char name[RESOLV_NAME_MAX+1];
	if(!address||(family!=AF_INET&&family!=AF_INET6)||
	   length!=resolver_address_size(family)){
		h_errno=NO_RECOVERY;errno=EINVAL;return NULL;
	}
	if(family==AF_INET){
		struct sockaddr_in *inet=(struct sockaddr_in*)&storage;
		inet->sin_family=AF_INET;
		memcpy(&inet->sin_addr,address,sizeof(inet->sin_addr));
		socket_length=sizeof(*inet);
	}else{
		struct sockaddr_in6 *inet6=(struct sockaddr_in6*)&storage;
		inet6->sin6_family=AF_INET6;
		memcpy(&inet6->sin6_addr,address,sizeof(inet6->sin6_addr));
		socket_length=sizeof(*inet6);
	}
	if(getnameinfo(socket_address,socket_length,name,sizeof(name),
		NULL,0,NI_NAMEREQD)){h_errno=HOST_NOT_FOUND;return NULL;}
	return legacy_prepare(name,family,address,1,length);
}
