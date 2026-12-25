/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Protocol-independent socket message and option operations.
 */

#define TAG "socket-operations"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<net/if.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/security/security.h>
#include<kernel/security/attrs.h>
#include<kernel/task/task.h>
#include<kernel/task/restart.h>
#include<stdlib.h>

int socket_getname(socket*sock,socket_address*address,bool peer){
	int r;
	if(unlikely(!sock||!address))RET(EINVAL);
	if(unlikely(!sock->ops||!sock->ops->getname))RET(EOPNOTSUPP);
	memzero(address,sizeof(*address));
	r=sock->ops->getname(sock,address,peer);
	if(unlikely(!r&&address->length>sizeof(address->data)))r=EIO;
	if(r)return SETERR(r);
	return 0;
}

static int socket_message_validate(const socket_message*message){
	size_t total=0,i;
	if(unlikely(!message||message->iov_count>SOCKET_IOV_MAX))RET(EINVAL);
	if(unlikely(message->iov_count&&!message->iov))RET(EINVAL);
	if(unlikely(message->length>(size_t)INTN_MAX))RET(EMSGSIZE);
	for(i=0;i<message->iov_count;i++){
		if(unlikely(message->iov[i].length>SIZE_MAX-total))RET(EMSGSIZE);
		total+=message->iov[i].length;
	}
	if(unlikely(total!=message->length))RET(EINVAL);
	if(unlikely(message->has_name&&message->name.length>sizeof(message->name.data)))RET(EINVAL);
	return 0;
}

int socket_sendmsg(socket*sock,socket_message*message,size_t*sent){
	int r;
	size_t done=0;
	if(sent)*sent=0;
	if(unlikely(!sock))RET(EINVAL);
	if((r=socket_message_validate(message))!=0)return r;
	if((r=security_socket_sendmsg(sock,message)))return r;
	if(unlikely(!sock->ops||!sock->ops->sendmsg))RET(EOPNOTSUPP);
	r=sock->ops->sendmsg(sock,message,&done);
	if(unlikely(done>message->length)){
		r=EIO;
		done=0;
	}
	if(sent)*sent=done;
	// a wait bounded by the socket would start over, so Linux has it fail
	if(r==EINTR&&!done&&!socket_send_timeout_ms(sock))syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(r)return SETERR(r);
	return 0;
}

int socket_recvmsg(socket*sock,socket_message*message,size_t*received){
	int r;
	size_t done=0;
	bool invalid_length,invalid_name;
	if(received)*received=0;
	if(unlikely(!sock))RET(EINVAL);
	if((r=socket_message_validate(message))!=0)return r;
	if((r=security_socket_recvmsg(sock,message)))return r;
	spinlock_lock(&sock->lock);
	if(sock->error){
		r=sock->error;
		sock->error=0;
		spinlock_unlock(&sock->lock);
		return SETERR(r);
	}
	spinlock_unlock(&sock->lock);
	if(unlikely(!sock->ops||!sock->ops->recvmsg))RET(EOPNOTSUPP);
	r=sock->ops->recvmsg(sock,message,&done);
	invalid_length=done>message->length&&!has_bit(message->flags,MSG_TRUNC);
	invalid_name=message->has_name&&message->name.length>sizeof(message->name.data);
	if(unlikely(invalid_length||invalid_name)){
		r=EIO;
		done=0;
	}
	if(received)*received=done;
	if(r==EINTR&&!done&&!socket_receive_timeout_ms(sock))syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(r)return SETERR(r);
	return 0;
}

static int socket_option_int(socket_buffer*value,socklen_t*length,int result){
	size_t copy;
	socklen_t capacity;
	if(unlikely(!value||!length))RET(EINVAL);
	capacity=*length;
	copy=MIN((size_t)capacity,sizeof(result));
	if(copy&&socket_buffer_write(value,0,&result,copy)!=0)return EFAULT;
	*length=(socklen_t)copy;
	return 0;
}

static int socket_option_read_int(const socket_buffer*value,int*result){
	if(unlikely(!value||!result||value->length<sizeof(*result)))RET(EINVAL);
	return socket_buffer_read(value,0,result,sizeof(*result));
}

static int socket_option_read_linger(
	const socket_buffer*value,struct linger*result
){
	if(unlikely(!value||!result||value->length<sizeof(*result)))RET(EINVAL);
	if(socket_buffer_read(value,0,result,sizeof(*result))!=0)RET(EFAULT);
	return 0;
}

static int socket_option_read_timeout(
	const socket_buffer*value,uint64_t*milliseconds
){
	struct timeval timeout;
	uint64_t seconds,microseconds;
	if(unlikely(!value||!milliseconds||value->length<sizeof(timeout)))RET(EINVAL);
	if(socket_buffer_read(value,0,&timeout,sizeof(timeout))!=0)RET(EFAULT);
	if(unlikely(timeout.tv_sec<0||timeout.tv_usec<0||timeout.tv_usec>=1000000))
		RET(EINVAL);
	seconds=(uint64_t)timeout.tv_sec;
	microseconds=(uint64_t)timeout.tv_usec;
	if(unlikely(seconds>UINT64_MAX/1000U))RET(EOVERFLOW);
	seconds*=1000U;
	microseconds=(microseconds+999U)/1000U;
	if(unlikely(seconds>UINT64_MAX-microseconds))RET(EOVERFLOW);
	*milliseconds=seconds+microseconds;
	return 0;
}

static int socket_option_write_timeout(
	socket_buffer*value,socklen_t*length,uint64_t milliseconds
){
	struct timeval timeout={
		.tv_sec=(time_t)(milliseconds/1000U),
		.tv_usec=(suseconds_t)((milliseconds%1000U)*1000U),
	};
	size_t copy;
	if(unlikely(!value||!length))RET(EINVAL);
	copy=MIN((size_t)*length,sizeof(timeout));
	if(copy&&socket_buffer_write(value,0,&timeout,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

static int socket_bind_to_index(socket*sock,int ifindex){
	if(unlikely(!sock||ifindex<0))RET(EINVAL);
	if(sock->ops&&sock->ops->set_bound_ifindex)return sock->ops->set_bound_ifindex(sock,(uint32_t)ifindex);
	__atomic_store_n(&sock->bound_ifindex,(uint32_t)ifindex,__ATOMIC_RELEASE);
	return 0;
}

static int socket_bind_to_device(socket*sock,const socket_buffer*value){
	char name[IFNAMSIZ];
	net_device*dev;
	size_t length;
	int ifindex=0;
	if(unlikely(!sock||!value))RET(EINVAL);
	memzero(name,sizeof(name));
	length=MIN(value->length,sizeof(name)-1);
	if(length&&socket_buffer_read(value,0,name,length)!=0)RET(EFAULT);
	if(name[0]){
		dev=netdev_get_by_name(name);
		if(unlikely(!dev))return errno?:ENODEV;
		ifindex=(int)dev->ifindex;
		netdev_put(dev);
	}
	return socket_bind_to_index(sock,ifindex);
}

int socket_setsockopt(socket*sock,int level,int option,const socket_buffer*value){
	int number,r;
	uint64_t timeout=0;
	struct linger linger;
	if(unlikely(!sock||!value))RET(EINVAL);
	if((r=security_socket_setsockopt(sock,level,option)))return r;
	if(level==SOL_SOCKET&&option==SO_LINGER){
		if((r=socket_option_read_linger(value,&linger))!=0)return r;
		spinlock_lock(&sock->lock);
		sock->linger_on=linger.l_onoff!=0;
		if(!sock->linger_on)sock->linger_ms=0;
		else if(linger.l_linger<0)sock->linger_ms=UINT64_MAX;
		else sock->linger_ms=(uint64_t)(unsigned)linger.l_linger*1000U;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	if(level==SOL_SOCKET&&option==SO_BINDTODEVICE)return socket_bind_to_device(sock,value);
	if(level==SOL_SOCKET&&(option==SO_ATTACH_FILTER||option==SO_DETACH_FILTER)){
		if(unlikely(!sock->ops||!sock->ops->setsockopt))RET(ENOPROTOOPT);
		return sock->ops->setsockopt(sock,level,option,value);
	}
	if(level==SOL_SOCKET&&option==SO_BINDTOIFINDEX){
		if((r=socket_option_read_int(value,&number))!=0)return r;
		return socket_bind_to_index(sock,number);
	}
	if(level==SOL_SOCKET&&(option==SO_RCVTIMEO||option==SO_SNDTIMEO)){
		if((r=socket_option_read_timeout(value,&timeout))!=0)return r;
		spinlock_lock(&sock->lock);
		if(option==SO_RCVTIMEO)sock->receive_timeout_ms=timeout;
		else sock->send_timeout_ms=timeout;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	if(level==SOL_SOCKET&&option==SO_PRIORITY){
		if((r=socket_option_read_int(value,&number))!=0)return r;
		if(number<0)RET(EINVAL);
		spinlock_lock(&sock->lock);
		sock->priority=(uint32_t)number;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	if(level==SOL_SOCKET&&option==SO_OOBINLINE){
		if((r=socket_option_read_int(value,&number))!=0)return r;
		spinlock_lock(&sock->lock);
		sock->oob_inline=number!=0;
		spinlock_unlock(&sock->lock);
		return 0;
	}
	if(level==SOL_SOCKET&&option==SO_RCVLOWAT){
		if((r=socket_option_read_int(value,&number))!=0)return r;
		spinlock_lock(&sock->lock);
		sock->receive_lowat=(size_t)(number<0?INT_MAX:number?:1);
		spinlock_unlock(&sock->lock);
		return 0;
	}
	if(unlikely(!sock->ops||!sock->ops->setsockopt))RET(ENOPROTOOPT);
	return sock->ops->setsockopt(sock,level,option,value);
}

static int socket_bound_device_get(socket*sock,socket_buffer*value,socklen_t*length){
	char name[IFNAMSIZ];
	net_device*dev;
	net_device_info info;
	size_t bytes;
	uint32_t ifindex=__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
	int r;
	if(!ifindex){
		*length=0;
		return 0;
	}
	if(*length<IFNAMSIZ)RET(EINVAL);
	dev=netdev_get_by_index(ifindex);
	if(unlikely(!dev))return errno?:ENODEV;
	if((r=netdev_get_info(dev,&info))!=0){
		netdev_put(dev);
		return SETERR(r);
	}
	netdev_put(dev);
	strlcpy(name,info.name,sizeof(name));
	bytes=strlen(name)+1;
	if(socket_buffer_write(value,0,name,bytes)!=0)RET(EFAULT);
	*length=(socklen_t)bytes;
	return 0;
}

int socket_getsockopt(socket*sock,int level,int option,socket_buffer*value,socklen_t*length){
	int result;
	uint64_t timeout;
	struct linger linger;
	if(unlikely(!sock||!value||!length))RET(EINVAL);
	if(level==SOL_SOCKET){
		switch(option){
			case SO_PEERSEC:{
				void*context=NULL;
				size_t size=*length;
				int error=security_peer_get(sock,&context,&size);
				if(size>UINT32_MAX)error=EOVERFLOW;
				if(error==E2BIG){*length=(socklen_t)size;error=ERANGE;}
				if(!error){
					if(*length<size)error=ERANGE;
					else if(socket_buffer_write(value,0,context,size))error=EFAULT;
					*length=(socklen_t)size;
				}
				free(context);
				return error;
			}
			case SO_LINGER:
				spinlock_lock(&sock->lock);
				linger.l_onoff=sock->linger_on?1:0;
				linger.l_linger=sock->linger_on&&sock->linger_ms?
					(int)MIN(sock->linger_ms/1000U,(uint64_t)INT_MAX):0;
				spinlock_unlock(&sock->lock);
				if(*length<sizeof(linger))RET(EINVAL);
				if(socket_buffer_write(value,0,&linger,sizeof(linger))!=0)
					RET(EFAULT);
				*length=sizeof(linger);
				return 0;
			case SO_RCVTIMEO:
			case SO_SNDTIMEO:
				spinlock_lock(&sock->lock);
				timeout=option==SO_RCVTIMEO?
					sock->receive_timeout_ms:sock->send_timeout_ms;
				spinlock_unlock(&sock->lock);
				return socket_option_write_timeout(value,length,timeout);
			case SO_BINDTOIFINDEX:
				result=(int)__atomic_load_n(&sock->bound_ifindex,__ATOMIC_ACQUIRE);
				break;
			case SO_BINDTODEVICE:
				return socket_bound_device_get(sock,value,length);
			case SO_TYPE:
				result=sock->type;
				break;
			case SO_DOMAIN:
				result=sock->domain;
				break;
			case SO_PROTOCOL:
				result=sock->protocol;
				break;
			case SO_ACCEPTCONN:
				spinlock_lock(&sock->lock);
				result=sock->accepting?1:0;
				spinlock_unlock(&sock->lock);
				break;
			case SO_ERROR:
				spinlock_lock(&sock->lock);
				result=sock->error;
				sock->error=0;
				spinlock_unlock(&sock->lock);
				break;
			case SO_PRIORITY:
				spinlock_lock(&sock->lock);
				result=(int)MIN(sock->priority,(uint32_t)INT_MAX);
				spinlock_unlock(&sock->lock);
				break;
			case SO_OOBINLINE:
				spinlock_lock(&sock->lock);
				result=sock->oob_inline?1:0;
				spinlock_unlock(&sock->lock);
				break;
			case SO_RCVLOWAT:
				spinlock_lock(&sock->lock);
				result=(int)MIN(sock->receive_lowat,(size_t)INT_MAX);
				spinlock_unlock(&sock->lock);
				break;
			case SO_SNDLOWAT:
				result=1;
				break;
			default:goto protocol;
		}
		return socket_option_int(value,length,result);
	}
	protocol:
	if(unlikely(!sock->ops||!sock->ops->getsockopt))RET(ENOPROTOOPT);
	return sock->ops->getsockopt(sock,level,option,value,length);
}

int socket_shutdown(socket*sock,int how){
	int r;
	if(unlikely(!sock||how<SHUT_RD||how>SHUT_RDWR))RET(EINVAL);
	if(unlikely(!sock->ops||!sock->ops->shutdown))RET(EOPNOTSUPP);
	r=sock->ops->shutdown(sock,how);
	if(r)return SETERR(r);
	return 0;
}

uint64_t socket_receive_timeout_ms(socket*sock){
	uint64_t milliseconds;
	if(!sock)return 0;
	spinlock_lock(&sock->lock);
	milliseconds=sock->receive_timeout_ms;
	spinlock_unlock(&sock->lock);
	return milliseconds;
}

uint64_t socket_send_timeout_ms(socket*sock){
	uint64_t milliseconds;
	if(!sock)return 0;
	spinlock_lock(&sock->lock);
	milliseconds=sock->send_timeout_ms;
	spinlock_unlock(&sock->lock);
	return milliseconds;
}
