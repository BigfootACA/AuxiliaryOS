/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<net/if.h>
#include<netinet/in.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<unistd.h>
#include"dnsd.h"

#define TCP_IDLE_MS 10000U

static void address_text(const uint8_t*address,int family,char*text,size_t size){
	(void)inet_ntop(family,address,text,size);
}

static bool address_loopback(const uint8_t*address,int family){
	if(family==AF_INET)return address[0]==127;
	return IN6_IS_ADDR_LOOPBACK((const struct in6_addr*)address);
}

static bool parse_listener(ipcbus_view value,dnsd_listener*out,char*error,
	size_t size){
	const char*address=ipcbus_view_string(ipcbus_view_get(value,"address"),
		NULL);
	const char*link=ipcbus_view_string(ipcbus_view_get(value,"link"),NULL);
	int64_t port;
	if(!address||inet_pton(AF_INET,address,out->address)!=1){
		if(!address||inet_pton(AF_INET6,address,out->address)!=1){
			snprintf(error,size,"invalid DNS listener address");
			return false;
		}
		out->family=AF_INET6;
	}else out->family=AF_INET;
	if(strchr(address,':'))out->family=AF_INET6;
	if(!ipcbus_view_int(ipcbus_view_get(value,"port"),&port))port=53;
	if(port<=0||port>65535||
	   (out->family==AF_INET&&address[0]=='0')||
	   (out->family==AF_INET6&&IN6_IS_ADDR_UNSPECIFIED(
	    (const struct in6_addr*)out->address))){
		snprintf(error,size,"invalid DNS listener endpoint");
		return false;
	}
	out->port=(uint16_t)port;
	out->loopback=address_loopback(out->address,out->family);
	if(link){
		if(strlen(link)>=sizeof(out->link)){
			snprintf(error,size,"DNS listener link is too long");
			return false;
		}
		strlcpy(out->link,link,sizeof(out->link));
	}
	if(!out->loopback&&!out->link[0]){
		snprintf(error,size,"downstream DNS listener needs a link");
		return false;
	}
	address_text(out->address,out->family,out->text,sizeof(out->text));
	out->udp=out->tcp=-1;
	return true;
}

static int bind_one(int family,const uint8_t*address,uint16_t port,
	int type,const char*interface){
	struct sockaddr_storage storage;
	socklen_t length;
	int fd,one=1;
	memset(&storage,0,sizeof(storage));
	if(family==AF_INET){
		struct sockaddr_in*in=(struct sockaddr_in*)&storage;
		in->sin_family=AF_INET;
		in->sin_port=htons(port);
		memcpy(&in->sin_addr,address,4);
		length=sizeof(*in);
	}else{
		struct sockaddr_in6*in6=(struct sockaddr_in6*)&storage;
		in6->sin6_family=AF_INET6;
		in6->sin6_port=htons(port);
		memcpy(&in6->sin6_addr,address,16);
		if(interface&&*interface&&IN6_IS_ADDR_LINKLOCAL(&in6->sin6_addr))
			in6->sin6_scope_id=if_nametoindex(interface);
		length=sizeof(*in6);
	}
	if((fd=socket(family,type|SOCK_CLOEXEC|SOCK_NONBLOCK,0))<0)return -1;
	if(family==AF_INET6&&setsockopt(fd,IPPROTO_IPV6,IPV6_V6ONLY,&one,
	   sizeof(one))<0)goto fail;
	if(bind(fd,(struct sockaddr*)&storage,length)<0)goto fail;
	if(type==SOCK_STREAM&&listen(fd,16)<0)goto fail;
	return fd;
fail:
	close(fd);
	return -1;
}

static void close_one(dnsd_listener*listener){
	if(listener->udp>=0)close(listener->udp);
	if(listener->tcp>=0)close(listener->tcp);
	listener->udp=listener->tcp=-1;
}

static bool same_endpoint(const dnsd_listener*a,const dnsd_listener*b){
	return a->family==b->family&&a->port==b->port&&
		!memcmp(a->address,b->address,a->family==AF_INET?4:16);
}

int dnsd_listener_update(dnsd*d,ipcbus_view listeners,char*error,size_t size){
	dnsd_listener fresh[DNSD_MAX_LISTENERS];
	size_t reuse[DNSD_MAX_LISTENERS],count=ipcbus_view_count(listeners);
	if(!d||!error||!size)return EINVAL;
	if(count>ARRAY_SIZE(fresh)){
		snprintf(error,size,"too many DNS listeners");
		return ENOSPC;
	}
	memset(fresh,0,sizeof(fresh));
	for(size_t i=0;i<count;i++){
		fresh[i].udp=fresh[i].tcp=-1;
		if(!parse_listener(ipcbus_view_at(listeners,i),&fresh[i],error,size))
			return EINVAL;
		for(size_t j=0;j<i;j++)if(same_endpoint(&fresh[i],&fresh[j])){
			snprintf(error,size,"duplicate DNS listener");
			return EINVAL;
		}
		reuse[i]=SIZE_MAX;
		for(size_t j=0;j<d->nlisteners;j++)
			if(same_endpoint(&fresh[i],&d->listeners[j])){
				reuse[i]=j;
				break;
			}
		if(reuse[i]!=SIZE_MAX){
			fresh[i].udp=d->listeners[reuse[i]].udp;
			fresh[i].tcp=d->listeners[reuse[i]].tcp;
			continue;
		}
		if((fresh[i].udp=bind_one(fresh[i].family,fresh[i].address,
		   fresh[i].port,SOCK_DGRAM,fresh[i].link))<0||
		   (fresh[i].tcp=bind_one(fresh[i].family,fresh[i].address,
		    fresh[i].port,SOCK_STREAM,fresh[i].link))<0){
			int saved=errno;
			snprintf(error,size,"bind %s:%u failed: %s",fresh[i].text,
				fresh[i].port,strerror(saved));
			for(size_t j=0;j<i;j++)if(reuse[j]==SIZE_MAX)
				close_one(&fresh[j]);
			return saved;
		}
	}
	for(size_t i=0;i<d->nlisteners;i++){
		bool kept=false;
		for(size_t j=0;j<count;j++)if(reuse[j]==i)kept=true;
		if(!kept)close_one(&d->listeners[i]);
	}
	memcpy(d->listeners,fresh,sizeof(fresh));
	d->nlisteners=count;
	return 0;
}

static dnsd_link*listener_link(dnsd*d,const dnsd_listener*listener){
	if(!listener->link[0])return NULL;
	for(size_t i=0;i<d->nlinks;i++)
		if(!strcmp(d->links[i].id,listener->link))return &d->links[i];
	return NULL;
}

static bool source_allowed(dnsd*d,const dnsd_listener*listener,
	const struct sockaddr_storage*source){
	dnsd_link*link;
	if(listener->loopback){
		if(source->ss_family==AF_INET)
			return ((const struct sockaddr_in*)source)->sin_addr.s_addr==
				htonl(INADDR_LOOPBACK);
		if(source->ss_family==AF_INET6)
			return IN6_IS_ADDR_LOOPBACK(&((const struct sockaddr_in6*)source)->
				sin6_addr);
		return false;
	}
	if(source->ss_family!=AF_INET)return false;
	link=listener_link(d,listener);
	if(!link)return false;
	{
		struct in_addr address=((const struct sockaddr_in*)source)->sin_addr;
		uint32_t host=ntohl(address.s_addr);
		for(size_t i=0;i<link->nsubnets;i++)
			if(host>=link->subnets[i].network&&
			   host<=link->subnets[i].broadcast)return true;
	}
	return false;
}

static size_t error_answer(const uint8_t*query,size_t query_length,uint8_t rcode,
	uint8_t*out,size_t capacity){
	dns_question question;
	size_t length=0;
	if(!dns_wire_question(query,query_length,&question))
		return dns_wire_answer(query,query_length,NULL,0,rcode,out,capacity,
			&length)?0:length;
	if(query_length<12||capacity<12)return 0;
	memset(out,0,12);
	out[0]=query[0];out[1]=query[1];
	out[2]=(uint8_t)(0x80|(query[2]&0x79));
	out[3]=(uint8_t)rcode;
	return 12;
}

static int answer_query(dnsd*d,const dnsd_listener*listener,
	const struct sockaddr_storage*from,const uint8_t*query,size_t query_length,
	uint8_t*out,size_t capacity,size_t*length){
	dns_question question;
	uint32_t ttl;
	char source[24];
	int r;
	if(!source_allowed(d,listener,from)){
		*length=error_answer(query,query_length,5,out,capacity);
		return 0;
	}
	r=dns_wire_question(query,query_length,&question);
	if(r){
		*length=error_answer(query,query_length,r==ENOTSUP?4:1,out,capacity);
		return 0;
	}
	r=dnsd_query_packet(d,&question,listener->link[0]?listener->link:NULL,
		NETD_DNS_UID,out,capacity,length,&ttl,source,sizeof(source));
	if(r){
		*length=error_answer(query,query_length,2,out,capacity);
		return 0;
	}
	return 0;
}

static void udp_data(dnsd*d,dnsd_listener*listener){
	uint8_t*query=malloc(DNSD_PACKET_MAX),*answer=malloc(DNSD_PACKET_MAX);
	if(!query||!answer){free(query);free(answer);return;}
	for(;;){
		struct sockaddr_storage from;
		socklen_t from_length=sizeof(from);
		size_t length=0;
		ssize_t got=recvfrom(listener->udp,query,DNSD_PACKET_MAX,0,
			(struct sockaddr*)&from,&from_length);
		if(got<0){
			if(errno==EINTR)continue;
			break;
		}
		if(!got)continue;
		if(answer_query(d,listener,&from,query,(size_t)got,answer,
		   DNSD_PACKET_MAX,&length)||!length)continue;
		(void)sendto(listener->udp,answer,length,0,(struct sockaddr*)&from,
			from_length);
	}
	free(query);free(answer);
}

static void tcp_close(dnsd*d,dnsd_tcp_client*client){
	if(!client->used)return;
	close(client->fd);
	memset(client,0,sizeof(*client));
	client->fd=-1;
	while(d->ntcp&&!d->tcp[d->ntcp-1].used)d->ntcp--;
}

static void tcp_accept(dnsd*d,dnsd_listener*listener){
	for(;;){
		struct sockaddr_storage from;
		socklen_t from_length=sizeof(from);
		int fd=accept4(listener->tcp,(struct sockaddr*)&from,&from_length,
			SOCK_CLOEXEC|SOCK_NONBLOCK);
		dnsd_tcp_client*client=NULL;
		if(fd<0){
			if(errno==EINTR)continue;
			break;
		}
		if(!source_allowed(d,listener,&from)){
			close(fd);
			continue;
		}
		for(size_t i=0;i<ARRAY_SIZE(d->tcp);i++)if(!d->tcp[i].used){
			client=&d->tcp[i];
			if(i>=d->ntcp)d->ntcp=i+1;
			break;
		}
		if(!client){
			close(fd);
			continue;
		}
		memset(client,0,sizeof(*client));
		client->used=true;
		client->fd=fd;
		client->family=from.ss_family;
		client->last_ms=net_now_ms();
		strlcpy(client->link,listener->link,sizeof(client->link));
		if(from.ss_family==AF_INET)memcpy(client->address,
			&((struct sockaddr_in*)&from)->sin_addr,4);
		else memcpy(client->address,&((struct sockaddr_in6*)&from)->sin6_addr,
			16);
	}
}

static int tcp_flush(dnsd_tcp_client*client){
	while(client->output_offset<client->output_length){
		ssize_t put=write(client->fd,client->output+client->output_offset,
			client->output_length-client->output_offset);
		if(put>0){client->output_offset+=(size_t)put;continue;}
		if(put<0&&errno==EINTR)continue;
		if(put<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return EAGAIN;
		return put?errno:EPIPE;
	}
	client->output_offset=client->output_length=0;
	return 0;
}

static int tcp_process(dnsd*d,dnsd_tcp_client*client){
	for(;;){
		if(!client->output_length&&client->input_length>=2){
		size_t length=((size_t)client->input[0]<<8)|client->input[1];
		uint8_t*answer;
		struct sockaddr_storage from;
		size_t answer_length=0;
		if(!length||length>DNSD_PACKET_MAX){
			tcp_close(d,client);
			return EPROTO;
		}
		if(client->input_length<length+2)return 0;
		if(!(answer=malloc(DNSD_PACKET_MAX)))return ENOMEM;
		memset(&from,0,sizeof(from));
		from.ss_family=client->family;
		if(client->family==AF_INET){
			struct sockaddr_in*in=(struct sockaddr_in*)&from;
			memcpy(&in->sin_addr,client->address,4);
		}else{
			struct sockaddr_in6*in6=(struct sockaddr_in6*)&from;
			memcpy(&in6->sin6_addr,client->address,16);
		}
		{
			dnsd_listener listener;
			memset(&listener,0,sizeof(listener));
			listener.loopback=client->family==AF_INET?
				client->address[0]==127:
				IN6_IS_ADDR_LOOPBACK((const struct in6_addr*)client->address);
			strlcpy(listener.link,client->link,sizeof(listener.link));
			if(answer_query(d,&listener,&from,client->input+2,length,
			   answer,DNSD_PACKET_MAX,&answer_length)){free(answer);return EIO;}
		}
		if(answer_length+2>sizeof(client->output)){
			free(answer);
			tcp_close(d,client);
			return ENOSPC;
		}
		client->output[0]=(uint8_t)(answer_length>>8);
		client->output[1]=(uint8_t)answer_length;
		memcpy(client->output+2,answer,answer_length);
		free(answer);
		client->output_length=answer_length+2;
			client->input_length-=length+2;
			memmove(client->input,client->input+length+2,client->input_length);
		}
		{
			int r=tcp_flush(client);
			if(r)return r;
		}
		if(client->input_length<2)return 0;
	}
}

static void tcp_data(dnsd*d,dnsd_tcp_client*client){
	for(;;){
		size_t available=sizeof(client->input)-client->input_length;
		ssize_t got;
		if(!available){
			tcp_close(d,client);
			return;
		}
		got=read(client->fd,client->input+client->input_length,available);
		if(got>0){
			client->input_length+=(size_t)got;
			client->last_ms=net_now_ms();
			{
				int r=tcp_process(d,client);
				if(r){if(r==EAGAIN)return;tcp_close(d,client);return;}
			}
			continue;
		}
		if(!got){tcp_close(d,client);return;}
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK)return;
		tcp_close(d,client);
		return;
	}
}

int dnsd_listener_data(dnsd*d,int fd,short revents,uint64_t now){
	if(!d)return EINVAL;
	for(size_t i=0;i<d->nlisteners;i++){
		dnsd_listener*listener=&d->listeners[i];
		if(fd==listener->udp&&(revents&POLLIN))udp_data(d,listener);
		if(fd==listener->tcp&&(revents&POLLIN))tcp_accept(d,listener);
	}
	for(size_t i=0;i<d->ntcp;i++){
		dnsd_tcp_client*client=&d->tcp[i];
		if(!client->used||client->fd!=fd)continue;
		if(revents&(POLLHUP|POLLERR)){tcp_close(d,client);return 0;}
		if(revents&POLLIN)tcp_data(d,client);
		if(client->used&&(revents&POLLOUT)&&client->output_length){
			int r=tcp_process(d,client);
			if(r&&r!=EAGAIN)tcp_close(d,client);
		}
		return 0;
	}
	(void)now;
	return 0;
}

int dnsd_listener_fds(dnsd*d,struct pollfd*fds,size_t capacity,size_t*count){
	size_t used=0;
	if(!d||!fds||!count)return EINVAL;
	for(size_t i=0;i<d->nlisteners;i++){
		dnsd_listener*listener=&d->listeners[i];
		if(listener->udp>=0){
			if(used>=capacity)return ENOSPC;
			fds[used++]=(struct pollfd){.fd=listener->udp,.events=POLLIN};
		}
		if(listener->tcp>=0){
			if(used>=capacity)return ENOSPC;
			fds[used++]=(struct pollfd){.fd=listener->tcp,.events=POLLIN};
		}
	}
	for(size_t i=0;i<d->ntcp;i++)if(d->tcp[i].used){
		if(used>=capacity)return ENOSPC;
		fds[used++]=(struct pollfd){.fd=d->tcp[i].fd,
			.events=(short)(POLLIN|(d->tcp[i].output_length?POLLOUT:0))};
	}
	*count=used;
	return 0;
}

int dnsd_listener_poll(dnsd*d,uint64_t now){
	if(!d)return EINVAL;
	for(size_t i=0;i<d->ntcp;i++){
		dnsd_tcp_client*client=&d->tcp[i];
		if(client->used&&now-client->last_ms>TCP_IDLE_MS)
			tcp_close(d,client);
	}
	return 0;
}

void dnsd_listener_close(dnsd*d){
	if(!d)return;
	for(size_t i=0;i<d->ntcp;i++)if(d->tcp[i].used)tcp_close(d,&d->tcp[i]);
	for(size_t i=0;i<d->nlisteners;i++)close_one(&d->listeners[i]);
	d->nlisteners=0;
}
