/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Local AF_VSOCK endpoint compatibility layer.
 */

#define TAG "vsock"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<vm_sockets.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/net/socket.h>
#include<kernel/net/unix.h>
#include<kernel/task/poll.h>

#define VSOCK_LOCAL_NAME_OFFSET 1U
#define VSOCK_LOCAL_NAME_SIZE (VSOCK_LOCAL_NAME_OFFSET+sizeof(uint32_t)+sizeof(uint32_t))

static int vsock_address_read(
	const socket_address*address,bool allow_unspec,sockaddr_vm*out
){
	if(unlikely(!address||!out||address->length<sizeof(sa_family_t)))RET(EINVAL);
	if(unlikely(address->length>sizeof(sockaddr_vm)))RET(EINVAL);
	memzero(out,sizeof(*out));
	memcpy(out,address->data,address->length);
	if(out->svm_family==AF_UNSPEC&&allow_unspec)return 0;
	if(out->svm_family!=AF_VSOCK)RET(EAFNOSUPPORT);
	if(address->length<sizeof(sockaddr_vm))RET(EINVAL);
	if(out->svm_flags&~VMADDR_FLAG_TO_HOST)RET(EINVAL);
	return 0;
}

static int vsock_address_write(
	socket_address*address,const sockaddr_vm*value
){
	if(unlikely(!address||!value))RET(EINVAL);
	memzero(address,sizeof(*address));
	address->length=sizeof(*value);
	memcpy(address->data,value,sizeof(*value));
	return 0;
}

static int vsock_unix_address(
	const sockaddr_vm*value,socket_address*address
){
	struct sockaddr_un un={.sun_family=AF_UNIX};
	if(unlikely(!value||!address))RET(EINVAL);
	un.sun_path[0]=0;
	memcpy(un.sun_path+VSOCK_LOCAL_NAME_OFFSET,&value->svm_cid,sizeof(value->svm_cid));
	memcpy(un.sun_path+VSOCK_LOCAL_NAME_OFFSET+sizeof(value->svm_cid),&value->svm_port,sizeof(value->svm_port));
	memzero(address,sizeof(*address));
	address->length=(socklen_t)(offsetof(struct sockaddr_un,sun_path)+VSOCK_LOCAL_NAME_SIZE);
	memcpy(address->data,&un,address->length);
	return 0;
}

static int vsock_from_unix_address(
	const socket_address*address,sockaddr_vm*out
){
	struct sockaddr_un un;
	socklen_t offset=offsetof(struct sockaddr_un,sun_path);
	if(unlikely(!address||!out||address->length<offset+VSOCK_LOCAL_NAME_SIZE))RET(EINVAL);
	memzero(&un,sizeof(un));
	memcpy(&un,address->data,MIN(address->length,sizeof(un)));
	if(un.sun_family!=AF_UNIX||un.sun_path[0]!=0)RET(EPROTO);
	memzero(out,sizeof(*out));
	out->svm_family=AF_VSOCK;
	memcpy(&out->svm_cid,un.sun_path+VSOCK_LOCAL_NAME_OFFSET,sizeof(out->svm_cid));
	memcpy(&out->svm_port,un.sun_path+VSOCK_LOCAL_NAME_OFFSET+sizeof(out->svm_cid),sizeof(out->svm_port));
	return 0;
}

static int vsock_bind(socket*sock,const socket_address*address){
	sockaddr_vm value;
	socket_address unix_address;
	int r;
	if((r=vsock_address_read(address,false,&value))!=0)return r;
	if(value.svm_flags)RET(EOPNOTSUPP);
	if(value.svm_cid!=VMADDR_CID_ANY&&value.svm_cid!=VMADDR_CID_LOCAL)
		RET(EADDRNOTAVAIL);
	if(value.svm_port==VMADDR_PORT_ANY){
		for(uint32_t port=1024U;port<UINT16_MAX;port++){
			value.svm_cid=VMADDR_CID_LOCAL;
			value.svm_port=port;
			vsock_unix_address(&value,&unix_address);
			r=unix_operations.bind(sock,&unix_address);
			if(r!=EADDRINUSE)return r;
		}
		RET(EADDRINUSE);
	}
	value.svm_cid=VMADDR_CID_LOCAL;
	vsock_unix_address(&value,&unix_address);
	return unix_operations.bind(sock,&unix_address);
}

static int vsock_connect(
	socket*sock,const socket_address*address,int flags
){
	sockaddr_vm value;
	socket_address unix_address;
	int r;
	if((r=vsock_address_read(address,false,&value))!=0)return r;
	if(value.svm_flags)RET(EOPNOTSUPP);
	if(value.svm_cid!=VMADDR_CID_LOCAL||value.svm_port==VMADDR_PORT_ANY)
		RET(ENETUNREACH);
	{
		socket_address local;
		if(unix_operations.getname(sock,&local,false)==0&&
			local.length<=offsetof(struct sockaddr_un,sun_path)){
			sockaddr_vm bind={
				.svm_family=AF_VSOCK,
				.svm_cid=VMADDR_CID_LOCAL,
				.svm_port=VMADDR_PORT_ANY,
			};
			socket_address bind_address;
			vsock_address_write(&bind_address,&bind);
			if((r=vsock_bind(sock,&bind_address))!=0)return r;
		}
	}
	vsock_unix_address(&value,&unix_address);
	return unix_operations.connect(sock,&unix_address,flags);
}

static int vsock_getname(
	socket*sock,socket_address*address,bool peer
){
	socket_address unix_address;
	sockaddr_vm value;
	int r;
	if(unlikely(!address))RET(EINVAL);
	if((r=unix_operations.getname(sock,&unix_address,peer))!=0)return r;
	if(!peer&&unix_address.length<=offsetof(struct sockaddr_un,sun_path)){
		memzero(&value,sizeof(value));
		value.svm_family=AF_VSOCK;
		value.svm_cid=VMADDR_CID_LOCAL;
		return vsock_address_write(address,&value);
	}
	if((r=vsock_from_unix_address(&unix_address,&value))!=0)return r;
	return vsock_address_write(address,&value);
}

static int vsock_create(socket*sock,int protocol){
	int r;
	if(unlikely(!sock||protocol))RET(EPROTONOSUPPORT);
	if(sock->type!=SOCK_STREAM&&sock->type!=SOCK_SEQPACKET)
		RET(ESOCKTNOSUPPORT);
	if((r=unix_socket_create(sock,protocol))!=0)return r;
	return 0;
}

static int vsock_release(socket*sock){
	return unix_operations.release?unix_operations.release(sock):0;
}

static int vsock_socketpair(socket*first,socket*second){
	return unix_operations.socketpair?
		unix_operations.socketpair(first,second):EOPNOTSUPP;
}

static int vsock_listen(socket*sock,int backlog){
	return unix_operations.listen?unix_operations.listen(sock,backlog):EOPNOTSUPP;
}

static int vsock_accept(
	socket*sock,socket*accepted,int flags,socket_address*peer
){
	return unix_operations.accept?
		unix_operations.accept(sock,accepted,flags,peer):EOPNOTSUPP;
}

static int vsock_sendmsg(
	socket*sock,socket_message*message,size_t*sent
){
	return unix_operations.sendmsg?
		unix_operations.sendmsg(sock,message,sent):EOPNOTSUPP;
}

static int vsock_recvmsg(
	socket*sock,socket_message*message,size_t*received
){
	return unix_operations.recvmsg?
		unix_operations.recvmsg(sock,message,received):EOPNOTSUPP;
}

static int vsock_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	return unix_operations.setsockopt?
		unix_operations.setsockopt(sock,level,option,value):EOPNOTSUPP;
}

static int vsock_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	return unix_operations.getsockopt?
		unix_operations.getsockopt(sock,level,option,value,length):EOPNOTSUPP;
}

static int vsock_shutdown(socket*sock,int how){
	return unix_operations.shutdown?
		unix_operations.shutdown(sock,how):EOPNOTSUPP;
}

static uint32_t vsock_poll(socket*sock,poll_table*table){
	return unix_operations.poll?unix_operations.poll(sock,table):POLLNVAL;
}

static void vsock_file_ref_changed(void){
	if(unix_operations.file_ref_changed)unix_operations.file_ref_changed();
}

static const socket_operations vsock_operations={
	.release=vsock_release,
	.bind=vsock_bind,
	.connect=vsock_connect,
	.socketpair=vsock_socketpair,
	.listen=vsock_listen,
	.accept=vsock_accept,
	.getname=vsock_getname,
	.sendmsg=vsock_sendmsg,
	.recvmsg=vsock_recvmsg,
	.setsockopt=vsock_setsockopt,
	.getsockopt=vsock_getsockopt,
	.shutdown=vsock_shutdown,
	.poll=vsock_poll,
	.file_ref_changed=vsock_file_ref_changed,
};

static int vsock_family_create(socket*sock,int protocol){
	int r=vsock_create(sock,protocol);
	if(!r)sock->ops=&vsock_operations;
	return r;
}

static socket_family vsock_family={
	.family=AF_VSOCK,
	.create=vsock_family_create,
};

REGISTER_SOCKET_FAMILY(vsock_family);
