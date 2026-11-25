/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<net/if.h>
#include<netdb.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<stdbool.h>
#include<string.h>
#include<sys/random.h>
#include<sys/socket.h>
#include<unistd.h>
#include"dnsd.h"

static uint16_t query_id(void){
	uint16_t id;
	if(getrandom(&id,sizeof(id),GRND_NONBLOCK)!=(ssize_t)sizeof(id))
		id=(uint16_t)net_now_ms();
	return id;
}

#ifdef DNSD_TEST
static int test_socket_error;
static size_t test_socket_allocations;
static size_t test_wait_calls;
#endif

#ifdef DNSD_TEST
void dnsd_test_set_socket_error(int error){
	test_socket_error=error;
}

size_t dnsd_test_socket_allocations(void){
	return test_socket_allocations;
}

void dnsd_test_reset_wait_calls(void){
	test_wait_calls=0;
}

size_t dnsd_test_wait_calls(void){
	return test_wait_calls;
}

static int test_wait(int fd,short events,int timeout_ms){
	test_wait_calls++;
	return net_wait_fd(fd,events,timeout_ms);
}
#else
#define test_wait net_wait_fd
#endif

static int test_socket(int family,int type,int protocol){
#ifdef DNSD_TEST
	int error=test_socket_error;

	if(error){
		test_socket_error=0;
		errno=error;
		return -1;
	}
#endif
	return socket(family,type,protocol);
}

static int bind_device(int fd,const dnsd_link*link){
	if(!link->interface[0])return 0;
	if(setsockopt(fd,SOL_SOCKET,SO_BINDTODEVICE,link->interface,
	   strlen(link->interface)+1)<0)return errno;
	return 0;
}

static int endpoint(const dnsd_server*server,const dnsd_link*link,
	struct sockaddr_storage*out,socklen_t*length){
	memset(out,0,sizeof(*out));
	if(server->family==AF_INET){
		struct sockaddr_in*address=(struct sockaddr_in*)out;
		address->sin_family=AF_INET;
		address->sin_port=htons(server->port?:53);
		memcpy(&address->sin_addr,server->address,4);
		*length=sizeof(*address);
		return 0;
	}
	if(server->family==AF_INET6){
		struct sockaddr_in6*address=(struct sockaddr_in6*)out;
		address->sin6_family=AF_INET6;
		address->sin6_port=htons(server->port?:53);
		memcpy(&address->sin6_addr,server->address,16);
		if(IN6_IS_ADDR_LINKLOCAL(&address->sin6_addr)&&link->interface[0])
			address->sin6_scope_id=if_nametoindex(link->interface);
		*length=sizeof(*address);
		return 0;
	}
	return EAFNOSUPPORT;
}

int dnsd_forward_validate(const dnsd_server*server,char*error,size_t size){
	if(!server||(server->family!=AF_INET&&server->family!=AF_INET6)||
	   !server->port){
		snprintf(error,size,"invalid DNS upstream");
		return EINVAL;
	}
	if(server->family==AF_INET){
		const uint8_t*address=server->address;
		if(!address[0]||address[0]==127||address[0]>=224||
		   (address[0]==255&&address[1]==255&&address[2]==255&&
		    address[3]==255)){
			snprintf(error,size,"invalid IPv4 DNS upstream");
			return EINVAL;
		}
	}else if(IN6_IS_ADDR_UNSPECIFIED((const struct in6_addr*)server->address)||
		IN6_IS_ADDR_LOOPBACK((const struct in6_addr*)server->address)||
		IN6_IS_ADDR_MULTICAST((const struct in6_addr*)server->address)){
		snprintf(error,size,"invalid IPv6 DNS upstream");
		return EINVAL;
	}
	return 0;
}

static bool same_source(const struct sockaddr_storage*from,
	const struct sockaddr_storage*to){
	if(from->ss_family!=to->ss_family)return false;
	if(from->ss_family==AF_INET){
		const struct sockaddr_in*a=(const struct sockaddr_in*)from;
		const struct sockaddr_in*b=(const struct sockaddr_in*)to;
		return a->sin_port==b->sin_port&&
			!memcmp(&a->sin_addr,&b->sin_addr,4);
	}
	if(from->ss_family==AF_INET6){
		const struct sockaddr_in6*a=(const struct sockaddr_in6*)from;
		const struct sockaddr_in6*b=(const struct sockaddr_in6*)to;
		return a->sin6_port==b->sin6_port&&
			!memcmp(&a->sin6_addr,&b->sin6_addr,16)&&
			a->sin6_scope_id==b->sin6_scope_id;
	}
	return false;
}

static int read_full(int fd,uint8_t*buffer,size_t length,uint64_t deadline){
	size_t used=0;
	while(used<length){
		ssize_t got=read(fd,buffer+used,length-used);
		if(got>0){used+=(size_t)got;continue;}
		if(got<0&&errno==EINTR)continue;
		if(got<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			uint64_t now=net_now_ms();
			int waited;
			if(now>=deadline)return ETIMEDOUT;
			waited=test_wait(fd,POLLIN,(int)(deadline-now));
			if(waited<0)return errno;
			if(!waited)return ETIMEDOUT;
			continue;
		}
		return got?errno:EPROTO;
	}
	return 0;
}

static int write_full(int fd,const uint8_t*buffer,size_t length,
	uint64_t deadline){
	size_t used=0;
	while(used<length){
		ssize_t put=write(fd,buffer+used,length-used);
		if(put>0){used+=(size_t)put;continue;}
		if(put<0&&errno==EINTR)continue;
		if(put<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){
			uint64_t now=net_now_ms();
			int waited;
			if(now>=deadline)return ETIMEDOUT;
			waited=test_wait(fd,POLLOUT,(int)(deadline-now));
			if(waited<0)return errno;
			if(!waited)return ETIMEDOUT;
			continue;
		}
		return put?errno:EPIPE;
	}
	return 0;
}

static int exchange_tcp(const uint8_t*query,size_t query_length,
	const dnsd_server*server,const dnsd_link*link,unsigned timeout,
	uint8_t*out,size_t capacity,size_t*length){
	struct sockaddr_storage target;
	socklen_t target_length;
	uint64_t deadline=net_now_ms()+timeout;
	uint8_t prefix[2],*packet=NULL;
	size_t packet_length;
	int fd=-1,error;
	if((error=endpoint(server,link,&target,&target_length)))return error;
	if((fd=test_socket(target.ss_family,SOCK_STREAM|SOCK_CLOEXEC|
	   SOCK_NONBLOCK,0))<0)return errno;
	if((error=bind_device(fd,link)))goto done;
	if(connect(fd,(struct sockaddr*)&target,target_length)<0){
		int waited;
		if(errno!=EINPROGRESS){error=errno;goto done;}
		waited=test_wait(fd,POLLOUT,(int)timeout);
		if(waited<0){error=errno;goto done;}
		if(!waited){error=ETIMEDOUT;goto done;}
		{
			socklen_t size=sizeof(error);
			if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&size)<0)
				error=errno;
			if(error)goto done;
		}
	}
	prefix[0]=(uint8_t)(query_length>>8);
	prefix[1]=(uint8_t)query_length;
	if((error=write_full(fd,prefix,2,deadline))||
	   (error=write_full(fd,query,query_length,deadline))||
	   (error=read_full(fd,prefix,2,deadline)))goto done;
	packet_length=((size_t)prefix[0]<<8)|prefix[1];
	if(packet_length<12||packet_length>65535){
		error=EPROTO;
		goto done;
	}
	if(!(packet=malloc(packet_length))){
		error=ENOMEM;
		goto done;
	}
	if((error=read_full(fd,packet,packet_length,deadline)))goto done;
	if(packet_length>capacity){
		error=ENOSPC;
		goto done;
	}
	memcpy(out,packet,packet_length);
	*length=packet_length;
done:
	free(packet);
	if(fd>=0)close(fd);
	return error;
}

static int exchange_udp(const uint8_t*query,size_t query_length,
	const dnsd_server*server,const dnsd_link*link,unsigned timeout,bool edns,
	uint8_t*out,size_t capacity,size_t*length){
	struct sockaddr_storage target,from;
	socklen_t target_length,from_length=sizeof(from);
	uint8_t*buffer=NULL;
	dns_question question;
	ssize_t got;
	int fd=-1,error,waited;
	if((error=endpoint(server,link,&target,&target_length)))return error;
	if(!(buffer=malloc(DNSD_PACKET_MAX)))return ENOMEM;
#ifdef DNSD_TEST
	test_socket_allocations++;
#endif
	if((fd=test_socket(target.ss_family,SOCK_DGRAM|SOCK_CLOEXEC|
	   SOCK_NONBLOCK,0))<0){error=errno;goto done;}
	if((error=bind_device(fd,link)))goto done;
	if(sendto(fd,query,query_length,0,(struct sockaddr*)&target,
	   target_length)<0){error=errno;goto done;}
	waited=test_wait(fd,POLLIN,(int)timeout);
	if(waited<0){error=errno;goto done;}
	if(!waited){error=ETIMEDOUT;goto done;}
	got=recvfrom(fd,buffer,DNSD_PACKET_MAX,0,(struct sockaddr*)&from,
		&from_length);
	if(got<0){error=errno;goto done;}
	if(!same_source(&from,&target)){
		error=EPROTO;
		goto done;
	}
	if((error=dns_wire_response(query,query_length,buffer,(size_t)got,
	   &question)))goto done;
	if(edns&&((buffer[3]&15U)==1)){
		error=EOPNOTSUPP;
		goto done;
	}
	if(buffer[2]&0x02){
		error=exchange_tcp(query,query_length,server,link,timeout,out,
			capacity,length);
		goto done;
	}
	if((size_t)got>capacity){
		error=ENOSPC;
		goto done;
	}
	memcpy(out,buffer,(size_t)got);
	out[3]&=~(uint8_t)0x20;
	*length=(size_t)got;
done:
#ifdef DNSD_TEST
	test_socket_allocations--;
#endif
	if(fd>=0)close(fd);
	free(buffer);
	return error;
}

int dnsd_forward(dnsd*d,const dnsd_link*link,const char*name,uint16_t type,
	uint16_t class_,uint8_t*out,size_t capacity,size_t*length,uint32_t*ttl,
	uint64_t now){
	uint8_t*query=NULL,*answer=NULL;
	size_t query_length,answer_length=0;
	bool edns=true;
	int error=EAI_AGAIN,result=EAI_AGAIN;
	char validation[128];
	(void)now;
	if(!d||!link||!name||!out||!length)return EINVAL;
	if(!link->nservers)return EAI_NONAME;
	if(!(query=malloc(DNSD_PACKET_MAX))||!(answer=malloc(DNSD_PACKET_MAX))){
		result=ENOMEM;
		goto done;
	}
	for(unsigned attempt=0;attempt<MAX(d->attempts,1U);attempt++){
		for(size_t i=0;i<link->nservers;i++){
			const dnsd_server*server=&link->servers[i];
			if(dnsd_forward_validate(server,validation,
			   sizeof(validation)))continue;
			if(edns){
				if(dns_wire_query_edns(name,type,class_,1232,query_id(),
				   query,DNSD_PACKET_MAX,&query_length))continue;
			}else if(dns_wire_query(name,type,class_,query_id(),query,
				DNSD_PACKET_MAX,&query_length))continue;
			error=exchange_udp(query,query_length,server,link,
				MAX(d->timeout_ms,100U),edns,answer,DNSD_PACKET_MAX,
				&answer_length);
			if(error==EOPNOTSUPP&&edns){
				edns=false;
				i--;
				continue;
			}
			if(error)continue;
			{
				bool negative=false;
				int r=dns_wire_ttl(answer,answer_length,&negative,ttl);
				if(r&&r!=-ENODATA){result=r;goto done;}
				if(r==-ENODATA)*ttl=0;
			}
			if(answer_length>capacity){result=ENOSPC;goto done;}
			memcpy(out,answer,answer_length);
			*length=answer_length;
			result=0;
			goto done;
		}
	}
	result=error;
done:
	free(query);
	free(answer);
	return result;
}

static int build_query(dnsd_job*job){
	const dnsd_server*server=&job->link.servers[job->server];
	char error[128];
	int r;
	if(dnsd_forward_validate(server,error,sizeof(error)))return -EINVAL;
	if(job->edns)
		r=dns_wire_query_edns(job->question.name,job->question.type,
			job->question.class_,1232,query_id(),job->query,
			sizeof(job->query),&job->query_length);
	else
		r=dns_wire_query(job->question.name,job->question.type,
			job->question.class_,query_id(),job->query,
			sizeof(job->query),&job->query_length);
	return r?-r:0;
}

int dnsd_forward_udp_start(dnsd_job*job,uint64_t now){
	const dnsd_server*server;
	int fd=-1,error;
	if(!job||!job->have_link||job->server>=job->link.nservers)return -EINVAL;
	server=&job->link.servers[job->server];
	if((error=build_query(job)))return error;
	if((error=endpoint(server,&job->link,&job->target,
	   &job->target_length)))return -error;
	if((fd=test_socket(job->target.ss_family,SOCK_DGRAM|SOCK_CLOEXEC|
	   SOCK_NONBLOCK,0))<0)return -errno;
	if((error=bind_device(fd,&job->link)))goto fail;
	if(connect(fd,(struct sockaddr*)&job->target,job->target_length)<0){
		error=errno;
		goto fail;
	}
	if(sendto(fd,job->query,job->query_length,0,
	   (struct sockaddr*)&job->target,job->target_length)<0){
		error=errno;
		goto fail;
	}
	job->fd=fd;
	job->state=DNSD_JOB_UDP;
	job->deadline=now+MAX(job->d->timeout_ms,100U);
	return 0;
fail:
	close(fd);
	return -error;
}

int dnsd_forward_tcp_start(dnsd_job*job,uint64_t now){
	int fd=-1,error,connected;
	if(!job||!job->have_link||job->server>=job->link.nservers)return -EINVAL;
	if((error=build_query(job)))return error;
	if((error=endpoint(&job->link.servers[job->server],&job->link,
	   &job->target,&job->target_length)))return -error;
	if((fd=socket(job->target.ss_family,SOCK_STREAM|SOCK_CLOEXEC|
	   SOCK_NONBLOCK,0))<0)return -errno;
	if((error=bind_device(fd,&job->link)))goto fail;
	connected=connect(fd,(struct sockaddr*)&job->target,job->target_length);
	if(connected<0&&errno!=EINPROGRESS){
		error=errno;
		goto fail;
	}
	job->fd=fd;
	job->tcp_used=0;
	job->reply[0]=(uint8_t)(job->query_length>>8);
	job->reply[1]=(uint8_t)job->query_length;
	job->state=connected?DNSD_JOB_TCP_CONNECT:DNSD_JOB_TCP_WRITE;
	job->deadline=now+MAX(job->d->timeout_ms,100U);
	return 0;
fail:
	close(fd);
	return -error;
}

static int tcp_write(dnsd_job*job){
	while(job->tcp_used<2+job->query_length){
		const uint8_t*data;
		size_t left;
		ssize_t put;
		if(job->tcp_used<2){
			data=job->reply+job->tcp_used;
			left=2-job->tcp_used;
		}else{
			data=job->query+job->tcp_used-2;
			left=2+job->query_length-job->tcp_used;
		}
		put=write(job->fd,data,left);
		if(put>0){job->tcp_used+=(size_t)put;continue;}
		if(put<0&&errno==EINTR)continue;
		if(put<0&&(errno==EAGAIN||errno==EWOULDBLOCK))return 0;
		return put?-(int)errno:-EPIPE;
	}
	job->tcp_used=0;
	job->state=DNSD_JOB_TCP_READ_PREFIX;
	return 0;
}

static int tcp_read(dnsd_job*job){
	for(;;){
		ssize_t got;
		size_t want;
		if(job->state==DNSD_JOB_TCP_READ_PREFIX){
			want=2-job->tcp_used;
			got=read(job->fd,job->reply+job->tcp_used,want);
			if(got>0){
				job->tcp_used+=(size_t)got;
				if(job->tcp_used<2)continue;
				job->tcp_length=(uint16_t)((uint16_t)job->reply[0]<<8|
					job->reply[1]);
				if(job->tcp_length<12||job->tcp_length>
				   sizeof(job->reply))return -EPROTO;
				job->tcp_used=0;
				job->state=DNSD_JOB_TCP_READ_BODY;
				continue;
			}
		}else{
			want=job->tcp_length-job->tcp_used;
			got=read(job->fd,job->reply+job->tcp_used,want);
			if(got>0){
				job->tcp_used+=(size_t)got;
				if(job->tcp_used<job->tcp_length)continue;
				job->reply_length=job->tcp_length;
				return 1;
			}
		}
		if(!got)return -EPIPE;
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
		return -(int)errno;
	}
}

int dnsd_forward_tcp_data(dnsd_job*job,short revents){
	dns_question question;
	int error;
	(void)revents;
	if(job->state==DNSD_JOB_TCP_CONNECT){
		socklen_t size=sizeof(error);
		error=0;
		if(getsockopt(job->fd,SOL_SOCKET,SO_ERROR,&error,&size)<0)
			return -(int)errno;
		if(error)return -error;
		job->state=DNSD_JOB_TCP_WRITE;
	}
	if(job->state==DNSD_JOB_TCP_WRITE){
		if((error=tcp_write(job)))return error;
		if(job->state==DNSD_JOB_TCP_WRITE)return 0;
	}
	if((error=tcp_read(job))<=0)return error;
	if(dns_wire_response(job->query,job->query_length,job->reply,
	   job->reply_length,&question))return -EPROTO;
	return 1;
}

int dnsd_forward_udp_data(dnsd_job*job,short revents){
	struct sockaddr_storage from;
	socklen_t from_length=sizeof(from);
	dns_question question;
	ssize_t got;
	int error;
	(void)revents;
	got=recvfrom(job->fd,job->reply,sizeof(job->reply),0,
		(struct sockaddr*)&from,&from_length);
	if(got<0){
		if(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK)return 0;
		return -(int)errno;
	}
	if(!same_source(&from,&job->target))return 0;
	if((error=dns_wire_response(job->query,job->query_length,job->reply,
	   (size_t)got,&question)))return 0;
	if(job->edns&&((job->reply[3]&15U)==1))return 2;
	if(job->reply[2]&0x02)return 3;
	job->reply_length=(size_t)got;
	job->reply[3]&=~(uint8_t)0x20;
	return 1;
}
