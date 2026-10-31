/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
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
#define TCP_SOURCE_MAX 4U

typedef struct dnsd_udp_request{
	int fd;
	size_t maximum;
	struct sockaddr_storage from;
	socklen_t from_length;
}dnsd_udp_request;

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

static dnsd_listener*inherit_endpoint(dnsd*d,const struct sockaddr_storage*storage){
	dnsd_listener item;
	memset(&item,0,sizeof(item));
	if(storage->ss_family==AF_INET){
		const struct sockaddr_in*in=(const struct sockaddr_in*)storage;
		item.family=AF_INET;
		item.port=ntohs(in->sin_port);
		memcpy(item.address,&in->sin_addr,4);
	}else if(storage->ss_family==AF_INET6){
		const struct sockaddr_in6*in6=(const struct sockaddr_in6*)storage;
		item.family=AF_INET6;
		item.port=ntohs(in6->sin6_port);
		memcpy(item.address,&in6->sin6_addr,16);
	}else return NULL;
	if(!item.port)return NULL;
	item.loopback=address_loopback(item.address,item.family);
	address_text(item.address,item.family,item.text,sizeof(item.text));
	for(size_t i=0;i<d->nlisteners;i++)
		if(same_endpoint(&d->listeners[i],&item))return &d->listeners[i];
	if(d->nlisteners>=DNSD_MAX_LISTENERS)return NULL;
	item.udp=item.tcp=-1;
	d->listeners[d->nlisteners]=item;
	return &d->listeners[d->nlisteners++];
}

int dnsd_listener_inherit(dnsd*d){
	const char*count_text=getenv("ESYSMGR_LISTEN_FDS");
	const char*start_text=getenv("ESYSMGR_LISTEN_FD_START");
	char*end;
	long count,start=3;
	if(!count_text||!*count_text)return 0;
	count=strtol(count_text,&end,10);
	if(*end||count<0||count>DNSD_MAX_LISTENERS)return EINVAL;
	if(start_text&&*start_text){
		start=strtol(start_text,&end,10);
		if(*end||start<0||start>INT_MAX)return EINVAL;
	}
	for(long i=0;i<count;i++){
		struct sockaddr_storage storage;
		socklen_t length=sizeof(storage);
		dnsd_listener*listener;
		int type,fd=(int)(start+i);
		socklen_t type_length=sizeof(type);
		if(getsockopt(fd,SOL_SOCKET,SO_TYPE,&type,&type_length)<0)
			return errno;
		memset(&storage,0,sizeof(storage));
		if(getsockname(fd,(struct sockaddr*)&storage,&length)<0)
			return errno;
		if(!(listener=inherit_endpoint(d,&storage)))return ENOSPC;
		if(type==SOCK_DGRAM){
			if(listener->udp>=0)return EINVAL;
			listener->udp=fd;
		}else if(type==SOCK_STREAM){
			if(listener->tcp>=0)return EINVAL;
			listener->tcp=fd;
		}else return EINVAL;
	}
	return 0;
}

static int inherited_socket(int fd,int family,const uint8_t*address,
	uint16_t port,int type){
	struct sockaddr_storage storage;
	socklen_t length=sizeof(storage);
	int got=0;
	socklen_t got_length=sizeof(got);
	if(fd<0)return EINVAL;
	if(getsockopt(fd,SOL_SOCKET,SO_TYPE,&got,&got_length)<0||got!=type)
		return EINVAL;
	if(getsockname(fd,(struct sockaddr*)&storage,&length)<0)return errno;
	if(storage.ss_family!=family)return EINVAL;
	if(family==AF_INET){
		const struct sockaddr_in*in=(const struct sockaddr_in*)&storage;
		if(in->sin_port!=htons(port)||
		   memcmp(&in->sin_addr,address,4))return EINVAL;
	}else{
		const struct sockaddr_in6*in6=(const struct sockaddr_in6*)&storage;
		if(in6->sin6_port!=htons(port)||
		   memcmp(&in6->sin6_addr,address,16))return EINVAL;
	}
	return 0;
}

/*
 * A port a service account cannot bind arrives as a socket from the
 * manager that owns the policy; each one names the endpoint it serves.
 */
static int inherited_sockets(const dnsd_listener*fresh,size_t count,
	ipcbus_view sockets,int*udp,int*tcp,char*error,size_t size){
	for(size_t i=0;i<count;i++)udp[i]=tcp[i]=-1;
	for(size_t i=0;i<ipcbus_view_count(sockets);i++){
		ipcbus_view entry=ipcbus_view_at(sockets,i);
		const char*text=ipcbus_view_string(ipcbus_view_get(entry,"address"),
			NULL);
		uint8_t address[16];
		size_t match=SIZE_MAX;
		int64_t port;
		int family,u=-1,t=-1;
		if(!text||inet_pton(AF_INET,text,address)!=1){
			if(!text||inet_pton(AF_INET6,text,address)!=1)
				goto invalid;
			family=AF_INET6;
		}else family=AF_INET;
		if(!ipcbus_view_int(ipcbus_view_get(entry,"port"),&port)||
		   port<=0||port>65535)goto invalid;
		for(size_t j=0;j<count;j++)
			if(fresh[j].family==family&&fresh[j].port==(uint16_t)port&&
			   !memcmp(fresh[j].address,address,
			    family==AF_INET?4:16)){
				match=j;
				break;
			}
		if(match==SIZE_MAX||udp[match]>=0||tcp[match]>=0)goto invalid;
		if((u=ipcbus_view_take_fd(ipcbus_view_get(entry,"udp")))<0)
			goto invalid;
		if((t=ipcbus_view_take_fd(ipcbus_view_get(entry,"tcp")))<0){
			close(u);
			goto invalid;
		}
		if(inherited_socket(u,family,address,(uint16_t)port,SOCK_DGRAM)||
		   inherited_socket(t,family,address,(uint16_t)port,SOCK_STREAM)){
			close(u);close(t);
			goto invalid;
		}
		udp[match]=u;tcp[match]=t;
	}
	return 0;
invalid:
	snprintf(error,size,"invalid inherited DNS listener");
	for(size_t i=0;i<count;i++){
		if(udp[i]>=0)close(udp[i]);
		if(tcp[i]>=0)close(tcp[i]);
		udp[i]=tcp[i]=-1;
	}
	return EINVAL;
}

int dnsd_listener_update(dnsd*d,ipcbus_view listeners,ipcbus_view sockets,
	char*error,size_t size){
	dnsd_listener*fresh,*old;
	int inherit_udp[DNSD_MAX_LISTENERS],inherit_tcp[DNSD_MAX_LISTENERS];
	bool reused[DNSD_MAX_LISTENERS]={false};
	bool borrowed[DNSD_MAX_LISTENERS]={false};
	size_t count=ipcbus_view_count(listeners),nold=d->nlisteners;
	int r;
	if(!d||!error||!size)return EINVAL;
	if(count>DNSD_MAX_LISTENERS){
		snprintf(error,size,"too many DNS listeners");
		return ENOSPC;
	}
	/* Two tables of listeners do not fit the small kernel stack. */
	if(!(fresh=calloc(DNSD_MAX_LISTENERS,sizeof(*fresh)))||
	   !(old=malloc(DNSD_MAX_LISTENERS*sizeof(*old)))){
		free(fresh);
		return ENOMEM;
	}
	for(size_t i=0;i<count;i++){
		fresh[i].udp=fresh[i].tcp=-1;
		if(!parse_listener(ipcbus_view_at(listeners,i),&fresh[i],error,size)){
			r=EINVAL;
			goto out;
		}
		for(size_t j=0;j<i;j++)if(same_endpoint(&fresh[i],&fresh[j])){
			snprintf(error,size,"duplicate DNS listener");
			r=EINVAL;
			goto out;
		}
	}
	if((r=inherited_sockets(fresh,count,sockets,inherit_udp,inherit_tcp,
	   error,size)))goto out;
	memcpy(old,d->listeners,nold*sizeof(*old));
	for(size_t i=0;i<count;i++){
		size_t match=SIZE_MAX;
		bool inherited=inherit_udp[i]>=0||inherit_tcp[i]>=0;
		for(size_t j=0;j<nold;j++)if(same_endpoint(&fresh[i],&old[j])){
			match=j;
			break;
		}
		if(!inherited&&match!=SIZE_MAX){
			fresh[i].udp=old[match].udp;
			fresh[i].tcp=old[match].tcp;
			reused[match]=true;
			borrowed[i]=true;
			continue;
		}
		if(inherit_udp[i]>=0)fresh[i].udp=inherit_udp[i];
		if(inherit_tcp[i]>=0)fresh[i].tcp=inherit_tcp[i];
		if((fresh[i].udp<0&&(fresh[i].udp=bind_one(fresh[i].family,
		   fresh[i].address,fresh[i].port,SOCK_DGRAM,fresh[i].link))<0)||
		   (fresh[i].tcp<0&&(fresh[i].tcp=bind_one(fresh[i].family,
		    fresh[i].address,fresh[i].port,SOCK_STREAM,fresh[i].link))<0)){
			int saved=errno;
			snprintf(error,size,"bind %s:%u failed: %s",fresh[i].text,
				fresh[i].port,strerror(saved));
			for(size_t j=0;j<=i;j++)if(!borrowed[j])close_one(&fresh[j]);
			for(size_t j=i+1;j<count;j++){
				if(inherit_udp[j]>=0)close(inherit_udp[j]);
				if(inherit_tcp[j]>=0)close(inherit_tcp[j]);
			}
			r=saved;
			goto out;
		}
	}
	for(size_t j=0;j<nold;j++)if(!reused[j]){
		for(size_t i=0;i<d->nudp_jobs;){
			dnsd_job*job=d->udp_jobs[i];
			dnsd_udp_request*request=job->user;
			if(request&&request->fd==old[j].udp)
				dnsd_job_fail(d,job,ESHUTDOWN);
			else i++;
		}
		close_one(&old[j]);
	}
	memcpy(d->listeners,fresh,count*sizeof(*fresh));
	d->nlisteners=count;
	r=0;
out:
	free(old);
	free(fresh);
	return r;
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

static void udp_job_untrack(dnsd*d,dnsd_job*job){
	for(size_t i=0;i<d->nudp_jobs;i++)
		if(d->udp_jobs[i]==job){
			d->udp_jobs[i]=d->udp_jobs[--d->nudp_jobs];
			return;
		}
}

static void udp_job_done(dnsd*d,dnsd_job*job,int result,void*data){
	dnsd_udp_request*request=data;
	size_t length=result?0:job->out_length,truncated;
	if(!length&&dnsd_job_error_answer(job,2,job->out,sizeof(job->out),
	   &length))length=0;
	if(length>request->maximum){
		if(!dns_wire_truncate(job->out,length,request->maximum,&truncated))
			length=truncated;
		else if(dnsd_job_error_answer(job,2,job->out,request->maximum,&length))
			length=0;
	}
	if(length)(void)sendto(request->fd,job->out,length,0,
		(struct sockaddr*)&request->from,request->from_length);
	udp_job_untrack(d,job);
	free(request);
}

static void udp_reply(dnsd_listener*listener,const struct sockaddr_storage*from,
	socklen_t from_length,const uint8_t*query,size_t query_length,uint8_t rcode,
	uint8_t*answer){
	size_t length=error_answer(query,query_length,rcode,answer,
		DNSD_PACKET_MAX);
	if(length)(void)sendto(listener->udp,answer,length,0,
		(struct sockaddr*)from,from_length);
}

static void udp_data(dnsd*d,dnsd_listener*listener){
	uint8_t*query=malloc(DNSD_PACKET_MAX),*answer=malloc(DNSD_PACKET_MAX);
	if(!query||!answer){free(query);free(answer);return;}
	for(;;){
		struct sockaddr_storage from;
		socklen_t from_length=sizeof(from);
		dnsd_udp_request*request=NULL;
		dnsd_job*job=NULL;
		dns_question question;
		const uint8_t*source=NULL;
		ssize_t got;
		size_t maximum;
		int r;
		got=recvfrom(listener->udp,query,DNSD_PACKET_MAX,0,
			(struct sockaddr*)&from,&from_length);
		if(got<0){
			if(errno==EINTR)continue;
			break;
		}
		if(!got)continue;
		if(!source_allowed(d,listener,&from))continue;
		if((r=dns_wire_question(query,(size_t)got,&question))){
			udp_reply(listener,&from,from_length,query,(size_t)got,
				(uint8_t)(r==ENOTSUP?4:1),answer);
			continue;
		}
		if((r=dns_wire_udp_size(query,(size_t)got,&maximum))){
			udp_reply(listener,&from,from_length,query,(size_t)got,1,answer);
			continue;
		}
		if(from.ss_family==AF_INET)
			source=(const uint8_t*)&((struct sockaddr_in*)&from)->sin_addr;
		else if(from.ss_family==AF_INET6)
			source=(const uint8_t*)&((struct sockaddr_in6*)&from)->sin6_addr;
		if(!(request=calloc(1,sizeof(*request))))continue;
		request->fd=listener->udp;
		request->maximum=maximum;
		request->from=from;
		request->from_length=from_length;
		{
			dnsd_request value={
				.name=question.name,.type=question.type,
				.class_=question.class_,.search=false,
				.uid=NETD_DNS_UID,.client_id=question.id,
				.client_flags=(uint16_t)(question.flags&1U),
				.source_family=from.ss_family,.source=source,
			};
			r=dnsd_query_start(d,&value,udp_job_done,request,&job);
		}
		if(r){
			udp_reply(listener,&from,from_length,query,(size_t)got,2,
				answer);
			free(request);
			continue;
		}
		if(job)d->udp_jobs[d->nudp_jobs++]=job;
	}
	free(query);free(answer);
}

static void tcp_close(dnsd*d,dnsd_tcp_client*client){
	if(!client->used)return;
	if(client->job){
		dnsd_job_cancel(d,client->job);
		client->job=NULL;
	}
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
		{
			unsigned same=0;
			for(size_t i=0;i<ARRAY_SIZE(d->tcp);i++){
				if(!d->tcp[i].used||d->tcp[i].family!=from.ss_family)
					continue;
				if(from.ss_family==AF_INET&&!memcmp(d->tcp[i].address,
				   &((struct sockaddr_in*)&from)->sin_addr,4))same++;
				else if(from.ss_family==AF_INET6&&!memcmp(d->tcp[i].address,
				   &((struct sockaddr_in6*)&from)->sin6_addr,16))same++;
			}
			if(same>=TCP_SOURCE_MAX){close(fd);continue;}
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

static bool tcp_source_allowed(dnsd*d,dnsd_tcp_client*client){
	dnsd_listener listener;
	struct sockaddr_storage from;
	memset(&listener,0,sizeof(listener));
	memset(&from,0,sizeof(from));
	from.ss_family=client->family;
	listener.loopback=client->family==AF_INET?client->address[0]==127:
		IN6_IS_ADDR_LOOPBACK((const struct in6_addr*)client->address);
	strlcpy(listener.link,client->link,sizeof(listener.link));
	if(client->family==AF_INET)
		memcpy(&((struct sockaddr_in*)&from)->sin_addr,client->address,4);
	else memcpy(&((struct sockaddr_in6*)&from)->sin6_addr,client->address,16);
	return source_allowed(d,&listener,&from);
}

static void tcp_reply_error(dnsd_tcp_client*client,const uint8_t*query,
	size_t query_length,uint8_t rcode){
	size_t length=error_answer(query,query_length,rcode,client->output+2,
		sizeof(client->output)-2);
	if(!length){
		client->closing=true;
		return;
	}
	client->output[0]=(uint8_t)(length>>8);
	client->output[1]=(uint8_t)length;
	client->output_offset=0;
	client->output_length=length+2;
}

static void tcp_job_done(dnsd*d,dnsd_job*job,int result,void*data){
	dnsd_tcp_client*client=data;
	size_t length=0;
	(void)d;
	if(client->job==job)client->job=NULL;
	if(!result)length=job->out_length;
	if(!length&&dnsd_job_error_answer(job,2,job->out,sizeof(job->out),
	   &length))length=0;
	if(!length){
		client->closing=true;
		return;
	}
	client->output[0]=(uint8_t)(length>>8);
	client->output[1]=(uint8_t)length;
	memcpy(client->output+2,job->out,length);
	client->output_offset=0;
	client->output_length=length+2;
}

static int tcp_query(dnsd*d,dnsd_tcp_client*client,const uint8_t*query,
	size_t query_length,uint64_t now){
	const uint8_t*source=client->address;
	dnsd_request request;
	dns_question question;
	dnsd_job*job=NULL;
	int r;
	if(!tcp_source_allowed(d,client)){
		client->closing=true;
		return 0;
	}
	if((r=dns_wire_question(query,query_length,&question))){
		tcp_reply_error(client,query,query_length,
			(uint8_t)(r==ENOTSUP?4:1));
		return 0;
	}
	if(question.class_!=DNS_CLASS_IN||!question.type){
		tcp_reply_error(client,query,query_length,2);
		return 0;
	}
	request=(dnsd_request){.name=question.name,.type=question.type,
		.class_=question.class_,.link=client->link[0]?client->link:NULL,
		.search=false,.uid=NETD_DNS_UID,.client_id=question.id,
		.client_flags=(uint16_t)(question.flags&1U),
		.source_family=client->family,.source=source};
	client->last_ms=now;
	r=dnsd_query_start(d,&request,tcp_job_done,client,&job);
	if(r){
		tcp_reply_error(client,query,query_length,2);
		return 0;
	}
	if(job)client->job=job;
	return 0;
}

static int tcp_process(dnsd*d,dnsd_tcp_client*client){
	for(;;){
		size_t frame=0;
		int f,r;
		if(client->closing)return EPIPE;
		if(client->output_length){
			r=tcp_flush(client);
			if(r)return r;
		}
		if(client->job||client->input_length<2)return 0;
		f=dns_wire_tcp_frame(client->input,client->input_length,
			DNSD_PACKET_MAX,&frame);
		if(f==EAGAIN)return 0;
		if(f)return EPROTO;
		if(tcp_query(d,client,client->input+2,frame-2,net_now_ms()))
			return EIO;
		client->input_length-=frame;
		memmove(client->input,client->input+frame,client->input_length);
		if(client->closing)return EPIPE;
		if(client->job)return 0;
	}
}

static void tcp_data(dnsd*d,dnsd_tcp_client*client){
	for(;;){
		size_t available=sizeof(client->input)-client->input_length;
		ssize_t got;
		if(client->job)return;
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
			if(client->job)return;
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
		if((revents&(POLLHUP|POLLERR))||client->closing){
			tcp_close(d,client);
			return 0;
		}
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
		int r;
		if(!client->used)continue;
		if(now-client->last_ms>TCP_IDLE_MS){
			tcp_close(d,client);
			continue;
		}
		if(client->job)continue;
		if(!(r=tcp_process(d,client)))continue;
		if(r!=EAGAIN)tcp_close(d,client);
	}
	return 0;
}

void dnsd_listener_close(dnsd*d){
	if(!d)return;
	for(size_t i=0;i<d->ntcp;i++)if(d->tcp[i].used)tcp_close(d,&d->tcp[i]);
	for(size_t i=0;i<d->nlisteners;i++)close_one(&d->listeners[i]);
	d->nlisteners=0;
}
