/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Protocol-independent socket objects backed by anonymous file handles.
 */

#define TAG "socket"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/kernel.h>
#include<kernel/filesystem.h>
#include<kernel/poll.h>
#include<kernel/vma.h>
#include<kernel/socket.h>

static spinlock family_lock=spinlock_initiator;
static socket_family*families;

int socket_family_register(socket_family*family){
	socket_family*it;
	if(unlikely(!family||!family->create||family->family<0||
		family->family>=AF_MAX))RET(EINVAL);
	spinlock_lock(&family_lock);
	for(it=families;it;it=it->next)
		if(it==family||it->family==family->family)break;
	if(it||family->registered){spinlock_unlock(&family_lock);RET(EEXIST);}
	family->active=0;
	family->next=families;
	families=family;
	family->registered=true;
	spinlock_unlock(&family_lock);
	return 0;
}

int socket_family_unregister(socket_family*family){
	socket_family**at;
	if(unlikely(!family))RET(EINVAL);
	spinlock_lock(&family_lock);
	for(at=&families;*at&&*at!=family;at=&(*at)->next);
	if(!*at){spinlock_unlock(&family_lock);RET(ENOENT);}
	if(family->active){spinlock_unlock(&family_lock);RET(EBUSY);}
	*at=family->next;
	family->next=NULL;
	family->registered=false;
	spinlock_unlock(&family_lock);
	return 0;
}

socket_family*socket_family_find(int family){
	socket_family*it;
	if(unlikely(family<0||family>=AF_MAX)){
		SETERR(EAFNOSUPPORT);
		return NULL;
	}
	spinlock_lock(&family_lock);
	for(it=families;it&&it->family!=family;it=it->next);
	spinlock_unlock(&family_lock);
	if(!it)SETERR(EAFNOSUPPORT);
	return it;
}

static void family_put(socket_family*family){
	if(!family)return;
	spinlock_lock(&family_lock);
	WARN_ON(!family->active);
	if(family->active)family->active--;
	spinlock_unlock(&family_lock);
}

static socket*socket_alloc(int domain,int type,int protocol,bool create){
	socket_family*family;
	socket*sock;
	int r;
	if(unlikely(domain<0||domain>=AF_MAX))EPRET(EAFNOSUPPORT);
	if(unlikely(type<=0||type>SOCK_PACKET))EPRET(EINVAL);
	spinlock_lock(&family_lock);
	for(family=families;family&&family->family!=domain;family=family->next);
	if(!family){spinlock_unlock(&family_lock);EPRET(EAFNOSUPPORT);}
	family->active++;
	spinlock_unlock(&family_lock);
	if(unlikely(!(sock=zalloc(sizeof(*sock))))){
		family_put(family);
		return NULL;
	}
	spinlock_init(&sock->lock);
	sock->family=family;
	sock->domain=domain;
	sock->type=type;
	sock->protocol=protocol;
	sock->state=SOCKET_UNCONNECTED;
	if(!create)return sock;
	r=family->create(sock,protocol);
	if(unlikely(r!=0||!sock->ops)){
		if(!r)r=EPROTONOSUPPORT;
		if(sock->ops&&sock->ops->release)sock->ops->release(sock);
		family_put(family);
		free(sock);
		SETERR(r);
		return NULL;
	}
	return sock;
}

static void socket_release(socket*sock){
	socket_family*family;
	if(!sock)return;
	if(sock->ops&&sock->ops->release)sock->ops->release(sock);
	family=sock->family;
	sock->family=NULL;
	sock->ops=NULL;
	sock->file=NULL;
	sock->private=NULL;
	family_put(family);
	free(sock);
}

int socket_buffer_read(
	const socket_buffer*buffer,size_t offset,void*out,size_t length
){
	if(unlikely(!buffer||(!out&&length)||offset>buffer->length||
		length>buffer->length-offset))RET(EINVAL);
	if(!length)return 0;
	if(unlikely(!buffer->address))RET(EFAULT);
	if(unlikely(offset>UINTN_MAX-buffer->address||
		length>UINTN_MAX-(buffer->address+offset)))RET(EFAULT);
	if(buffer->mm)
		return mm_copy_from_user(
			buffer->mm,out,buffer->address+offset,length
		)==0?0:SETERR(EFAULT);
	memcpy(out,(const void*)(uintptr_t)(buffer->address+offset),length);
	return 0;
}

int socket_buffer_write(
	const socket_buffer*buffer,size_t offset,const void*data,size_t length
){
	if(unlikely(!buffer||(!data&&length)||offset>buffer->length||
		length>buffer->length-offset))RET(EINVAL);
	if(!length)return 0;
	if(unlikely(!buffer->address))RET(EFAULT);
	if(unlikely(offset>UINTN_MAX-buffer->address||
		length>UINTN_MAX-(buffer->address+offset)))RET(EFAULT);
	if(buffer->mm)
		return mm_copy_to_user(
			buffer->mm,buffer->address+offset,data,length
		)==0?0:SETERR(EFAULT);
	memcpy((void*)(uintptr_t)(buffer->address+offset),data,length);
	return 0;
}

static int message_copy(
	const socket_message*message,size_t offset,void*data,size_t length,bool write
){
	size_t i,take,skip=offset,done=0;
	if(unlikely(!message||(!data&&length)||offset>message->length||
		length>message->length-offset))RET(EINVAL);
	for(i=0;i<message->iov_count&&done<length;i++){
		socket_buffer buffer;
		if(skip>=message->iov[i].length){
			skip-=message->iov[i].length;
			continue;
		}
		take=MIN(length-done,message->iov[i].length-skip);
		buffer=(socket_buffer){
			.mm=message->mm,
			.address=message->iov[i].base,
			.length=message->iov[i].length,
		};
		if(write){
			int r=socket_buffer_write(&buffer,skip,(const uint8_t*)data+done,take);
			if(r)return r;
		}else{
			int r=socket_buffer_read(&buffer,skip,(uint8_t*)data+done,take);
			if(r)return r;
		}
		done+=take;
		skip=0;
	}
	return done==length?0:SETERR(EFAULT);
}

int socket_message_read(
	const socket_message*message,size_t offset,void*out,size_t length
){
	return message_copy(message,offset,out,length,false);
}

int socket_message_write(
	const socket_message*message,size_t offset,const void*data,size_t length
){
	return message_copy(message,offset,(void*)data,length,true);
}

static int socket_file_close(file*fo){
	socket*sock;
	if(!fo||(sock=fo->private)==NULL)return 0;
	fo->private=NULL;
	socket_release(sock);
	return 0;
}

static int socket_file_read_common(
	file*fo,struct mm_struct*mm,uintn_t buffer,size_t length,size_t*read
){
	socket_iovec iov={.base=buffer,.length=length};
	socket_message message={
		.mm=mm,.iov=&iov,.iov_count=1,.length=length,
		.flags=has_bit(fo->flags,FILE_NONBLOCK)?MSG_DONTWAIT:0,
	};
	return socket_recvmsg(socket_from_file(fo),&message,read);
}

static int socket_file_write_common(
	file*fo,struct mm_struct*mm,uintn_t buffer,size_t length,size_t*written
){
	socket_iovec iov={.base=buffer,.length=length};
	socket_message message={
		.mm=mm,.iov=&iov,.iov_count=1,.length=length,
		.flags=has_bit(fo->flags,FILE_NONBLOCK)?MSG_DONTWAIT:0,
	};
	return socket_sendmsg(socket_from_file(fo),&message,written);
}

static int socket_file_read(file*fo,void*buffer,size_t length,size_t*read){
	return socket_file_read_common(fo,NULL,(uintn_t)buffer,length,read);
}

static int socket_file_write(
	file*fo,const void*buffer,size_t length,size_t*written
){
	return socket_file_write_common(fo,NULL,(uintn_t)buffer,length,written);
}

static int socket_file_read_user(
	file*fo,struct mm_struct*mm,uintn_t buffer,size_t length,size_t*read
){
	return socket_file_read_common(fo,mm,buffer,length,read);
}

static int socket_file_write_user(
	file*fo,struct mm_struct*mm,uintn_t buffer,size_t length,size_t*written
){
	return socket_file_write_common(fo,mm,buffer,length,written);
}

static int socket_file_ioctl(
	file*fo,uint64_t action,uint64_t value,struct mm_struct*mm,intn_t*result
){
	socket*sock=socket_from_file(fo);
	if(unlikely(!sock))RET(ENOTSOCK);
	if(unlikely(!sock->ops||!sock->ops->ioctl))RET(EOPNOTSUPP);
	return sock->ops->ioctl(sock,action,value,mm,result);
}

static uint32_t socket_file_poll(file*fo,poll_table*table){
	socket*sock=socket_from_file(fo);
	uint32_t mask;
	if(unlikely(!sock))return POLLNVAL;
	spinlock_lock(&sock->lock);
	mask=sock->error?POLLERR:0;
	spinlock_unlock(&sock->lock);
	if(sock->ops&&sock->ops->poll)return mask|sock->ops->poll(sock,table);
	return mask|POLLIN|POLLRDNORM|POLLOUT|POLLWRNORM;
}

static int socket_file_set_pos(file*fo,off_t pos){
	(void)fo;(void)pos;
	RET(ESPIPE);
}

static int socket_file_get_pos(file*fo,off_t*pos){
	(void)fo;
	if(pos)*pos=0;
	RET(ESPIPE);
}

static int socket_file_get_size(file*fo,size_t*size){
	(void)fo;
	if(size)*size=0;
	RET(ESPIPE);
}

static const file_operations socket_file_operations={
	.close=socket_file_close,
	.read=socket_file_read,
	.write=socket_file_write,
	.read_user=socket_file_read_user,
	.write_user=socket_file_write_user,
	.ioctl=socket_file_ioctl,
	.poll=socket_file_poll,
	.set_pos=socket_file_set_pos,
	.get_pos=socket_file_get_pos,
	.get_size=socket_file_get_size,
};

static file*socket_file_alloc(socket*sock,int flags){
	file*fo;
	if(unlikely(!sock))EPRET(EINVAL);
	if(unlikely(!(fo=file_new())))return NULL;
	fo->type=FILE_SOCKET;
	fo->mode=S_IRUSR|S_IWUSR;
	fo->flags=FILE_RW|(has_bit(flags,SOCK_NONBLOCK)?FILE_NONBLOCK:0);
	fo->ops=&socket_file_operations;
	fo->private=sock;
	sock->file=fo;
	snprintf(fo->name,sizeof(fo->name),"socket:[%llu]",
		(unsigned long long)fo->ino);
	return fo;
}

socket*socket_from_file(file*fo){
	if(!fo||fo->type!=FILE_SOCKET||fo->ops!=&socket_file_operations)
		return NULL;
	return fo->private;
}

static int socket_type_flags(int type,int*base,int*flags){
	int extra=type&~SOCK_TYPE_MASK;
	int kind=type&SOCK_TYPE_MASK;
	if(unlikely(extra&~(SOCK_NONBLOCK|SOCK_CLOEXEC)))RET(EINVAL);
	if(unlikely(kind<=0||kind>SOCK_PACKET))RET(EINVAL);
	if(base)*base=kind;
	if(flags)*flags=extra;
	return 0;
}

int socket_create_file(int domain,int type,int protocol,file**out){
	socket*sock;
	file*fo;
	int kind,flags,r;
	if(unlikely(!out))RET(EINVAL);
	*out=NULL;
	if((r=socket_type_flags(type,&kind,&flags))!=0)return r;
	if(unlikely(!(sock=socket_alloc(domain,kind,protocol,true))))
		return errno?:ENOMEM;
	if(unlikely(!(fo=socket_file_alloc(sock,flags)))){
		r=errno?:ENOMEM;
		socket_release(sock);
		RET(r);
	}
	*out=fo;
	return 0;
}

int socket_pair_files(
	int domain,int type,int protocol,file**first,file**second
){
	file*a=NULL,*b=NULL;
	socket*sa,*sb;
	int r;
	if(unlikely(!first||!second))RET(EINVAL);
	*first=*second=NULL;
	if((r=socket_create_file(domain,type,protocol,&a))!=0)return r;
	if((r=socket_create_file(domain,type,protocol,&b))!=0)goto fail;
	sa=socket_from_file(a),sb=socket_from_file(b);
	if(unlikely(!sa||!sa->ops||!sa->ops->socketpair)){r=EOPNOTSUPP;goto fail;}
	if(unlikely((r=sa->ops->socketpair(sa,sb))!=0))goto fail;
	spinlock_lock(&sa->lock),sa->state=SOCKET_CONNECTED,spinlock_unlock(&sa->lock);
	spinlock_lock(&sb->lock),sb->state=SOCKET_CONNECTED,spinlock_unlock(&sb->lock);
	*first=a,*second=b;
	return 0;
	fail:
	if(a)file_unref(a);
	if(b)file_unref(b);
	return SETERR(r);
}

int socket_bind(socket*sock,const socket_address*address){
	if(unlikely(!sock||!address||address->length>sizeof(address->data)))RET(EINVAL);
	if(unlikely(!sock->ops||!sock->ops->bind))RET(EOPNOTSUPP);
	return sock->ops->bind(sock,address);
}

int socket_connect(socket*sock,const socket_address*address,int flags){
	int r;
	if(unlikely(!sock||!address||address->length>sizeof(address->data)))RET(EINVAL);
	if(unlikely(!sock->ops||!sock->ops->connect))RET(EOPNOTSUPP);
	spinlock_lock(&sock->lock);
	sock->state=SOCKET_CONNECTING;
	spinlock_unlock(&sock->lock);
	r=sock->ops->connect(sock,address,flags);
	spinlock_lock(&sock->lock);
	if(!r&&sock->state==SOCKET_CONNECTING)sock->state=SOCKET_CONNECTED;
	else if(r!=EINPROGRESS)sock->state=SOCKET_UNCONNECTED;
	spinlock_unlock(&sock->lock);
	return r?SETERR(r):0;
}

int socket_listen(socket*sock,int backlog){
	int r;
	if(unlikely(!sock))RET(EINVAL);
	if(unlikely(!sock->ops||!sock->ops->listen))RET(EOPNOTSUPP);
	r=sock->ops->listen(sock,backlog);
	if(!r){
		spinlock_lock(&sock->lock);
		sock->accepting=true;
		spinlock_unlock(&sock->lock);
	}
	return r?SETERR(r):0;
}

int socket_accept(socket*sock,int flags,socket_address*peer,file**accepted){
	socket*child;
	file*fo;
	int r;
	if(unlikely(!sock||!accepted))RET(EINVAL);
	*accepted=NULL;
	if(unlikely(flags&~(SOCK_NONBLOCK|SOCK_CLOEXEC)))RET(EINVAL);
	if(unlikely(!sock->ops||!sock->ops->accept))RET(EOPNOTSUPP);
	if(unlikely(!(child=socket_alloc(sock->domain,sock->type,sock->protocol,false))))
		return errno?:ENOMEM;
	child->ops=sock->ops;
	if(peer)memzero(peer,sizeof(*peer));
	if(unlikely((r=sock->ops->accept(sock,child,flags,peer))!=0)){
		socket_release(child);
		return SETERR(r);
	}
	child->state=SOCKET_CONNECTED;
	if(unlikely(!(fo=socket_file_alloc(child,flags)))){
		r=errno?:ENOMEM;
		socket_release(child);
		RET(r);
	}
	*accepted=fo;
	return 0;
}

int socket_getname(socket*sock,socket_address*address,bool peer){
	int r;
	if(unlikely(!sock||!address))RET(EINVAL);
	if(unlikely(!sock->ops||!sock->ops->getname))RET(EOPNOTSUPP);
	memzero(address,sizeof(*address));
	r=sock->ops->getname(sock,address,peer);
	if(unlikely(!r&&address->length>sizeof(address->data)))r=EIO;
	return r?SETERR(r):0;
}

static int socket_message_validate(const socket_message*message){
	size_t total=0,i;
	if(unlikely(!message||message->iov_count>SOCKET_IOV_MAX||
		(message->iov_count&&!message->iov)))RET(EINVAL);
	if(unlikely(message->length>(size_t)INTN_MAX))RET(EMSGSIZE);
	for(i=0;i<message->iov_count;i++){
		if(unlikely(message->iov[i].length>SIZE_MAX-total))RET(EMSGSIZE);
		total+=message->iov[i].length;
	}
	if(unlikely(total!=message->length))RET(EINVAL);
	if(unlikely(message->has_name&&
		message->name.length>sizeof(message->name.data)))RET(EINVAL);
	return 0;
}

int socket_sendmsg(socket*sock,socket_message*message,size_t*sent){
	int r;
	size_t done=0;
	if(sent)*sent=0;
	if(unlikely(!sock))RET(EINVAL);
	if((r=socket_message_validate(message))!=0)return r;
	if(unlikely(!sock->ops||!sock->ops->sendmsg))RET(EOPNOTSUPP);
	r=sock->ops->sendmsg(sock,message,&done);
	if(unlikely(done>message->length))r=EIO,done=0;
	if(sent)*sent=done;
	return r?SETERR(r):0;
}

int socket_recvmsg(socket*sock,socket_message*message,size_t*received){
	int r;
	size_t done=0;
	if(received)*received=0;
	if(unlikely(!sock))RET(EINVAL);
	if((r=socket_message_validate(message))!=0)return r;
	if(unlikely(!sock->ops||!sock->ops->recvmsg))RET(EOPNOTSUPP);
	r=sock->ops->recvmsg(sock,message,&done);
	if(unlikely(done>message->length&&
	   !has_bit(message->flags,MSG_TRUNC)))r=EIO,done=0;
	if(unlikely(message->has_name&&
		message->name.length>sizeof(message->name.data)))r=EIO,done=0;
	if(received)*received=done;
	return r?SETERR(r):0;
}

static int socket_option_int(
	socket_buffer*value,socklen_t*length,int result
){
	size_t copy;
	socklen_t capacity;
	if(unlikely(!value||!length))RET(EINVAL);
	capacity=*length;
	copy=MIN((size_t)capacity,sizeof(result));
	if(copy&&socket_buffer_write(value,0,&result,copy)!=0)return EFAULT;
	*length=sizeof(result);
	return 0;
}

int socket_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	if(unlikely(!sock||!value))RET(EINVAL);
	if(unlikely(!sock->ops||!sock->ops->setsockopt))RET(ENOPROTOOPT);
	return sock->ops->setsockopt(sock,level,option,value);
}

int socket_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	int result;
	if(unlikely(!sock||!value||!length))RET(EINVAL);
	if(level==SOL_SOCKET){
		switch(option){
			case SO_TYPE:result=sock->type;break;
			case SO_DOMAIN:result=sock->domain;break;
			case SO_PROTOCOL:result=sock->protocol;break;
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
	if(!r){
		spinlock_lock(&sock->lock);
		sock->state=SOCKET_DISCONNECTING;
		spinlock_unlock(&sock->lock);
	}
	return r?SETERR(r):0;
}
