/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible socket system calls.
 */

#include"socket-private.h"

mm_struct*socket_syscall_mm(void){
	task*current=task_current();
	return current?current->mm:NULL;
}

int socket_fd_get(uintn_t fd,file**file_out,socket**socket_out){
	file*fo;
	socket*sock;
	if(unlikely(!file_out||!socket_out))RET(EINVAL);
	*file_out=NULL,*socket_out=NULL;
	if(unlikely(!(fo=fd_get((int)(uint32_t)fd))))RET(EBADF);
	if(unlikely(!(sock=socket_from_file(fo)))){
		file_unref(fo);
		RET(ENOTSOCK);
	}
	*file_out=fo,*socket_out=sock;
	return 0;
}

int socket_call_flags(file*fo,uintn_t flags){
	int result=(int)(uint32_t)flags;
	if(fo&&has_bit(fo->flags,FILE_NONBLOCK))result|=MSG_DONTWAIT;
	return result;
}

int address_from_user(
	mm_struct*mm,uintn_t user,uintn_t length,socket_address*address
){
	int address_length=(int)(uint32_t)length;
	if(unlikely(!mm||!address))RET(EFAULT);
	memzero(address,sizeof(*address));
	if(unlikely(address_length<0||(size_t)address_length>sizeof(address->data)))RET(EINVAL);
	address->length=(socklen_t)address_length;
	if(!address_length)return 0;
	if(unlikely(!user||mm_copy_from_user(
		mm,address->data,user,(size_t)address_length
	)!=0))RET(EFAULT);
	return 0;
}

int address_output_prepare(
	mm_struct*mm,uintn_t address,uintn_t length,user_address_output*out
){
	int capacity;
	if(unlikely(!mm||!out))RET(EFAULT);
	memzero(out,sizeof(*out));
	if(unlikely(!length||mm_copy_from_user(
		mm,&capacity,length,sizeof(capacity)
	)!=0))RET(EFAULT);
	if(unlikely(capacity<0))RET(EINVAL);
	out->address=address;
	out->length=length;
	out->capacity=(socklen_t)capacity;
	out->enabled=true;
	return 0;
}

int address_output_commit(
	mm_struct*mm,const user_address_output*out,const socket_address*address
){
	int actual;
	size_t copy;
	if(unlikely(!mm||!out||!address))RET(EFAULT);
	if(!out->enabled)return 0;
	if(unlikely(address->length>sizeof(address->data)))RET(EIO);
	actual=(int)address->length;
	copy=MIN((size_t)out->capacity,(size_t)address->length);
	if(mm_copy_to_user(mm,out->length,&actual,sizeof(actual))!=0)RET(EFAULT);
	if(copy&&mm_copy_to_user(mm,out->address,address->data,copy)!=0)RET(EFAULT);
	return 0;
}

static int import_iovecs(
	mm_struct*mm,const struct msghdr*header,imported_message*imported
){
	struct iovec user_iov;
	uintn_t vector,offset,address;
	uintn_t span=sizeof(user_iov);
	size_t total=0,i;
	if(unlikely(header->msg_iovlen>SOCKET_IOV_MAX))RET(EMSGSIZE);
	if(!header->msg_iovlen)return 0;
	if(unlikely(!header->msg_iov))RET(EFAULT);
	vector=(uintn_t)header->msg_iov;
	if(unlikely(
		header->msg_iovlen>UINTN_MAX/sizeof(user_iov)||
		span>UINTN_MAX-(uintn_t)(header->msg_iovlen-1)*span||
		vector>UINTN_MAX-(uintn_t)(header->msg_iovlen-1)*span-span
	))RET(EFAULT);
	if(unlikely(!(imported->iov=zalloc(
		header->msg_iovlen*sizeof(*imported->iov)
	))))RET(ENOMEM);
	for(i=0;i<header->msg_iovlen;i++){
		offset=(uintn_t)i*span;
		address=vector+offset;
		if(mm_copy_from_user(
			mm,&user_iov,
			address,sizeof(user_iov)
		)!=0)RET(EFAULT);
		if(unlikely(user_iov.iov_len>SIZE_MAX-total))RET(EMSGSIZE);
		if(unlikely(user_iov.iov_len>(size_t)INTN_MAX-total))RET(EMSGSIZE);
		imported->iov[i].base=(uintn_t)user_iov.iov_base;
		imported->iov[i].length=user_iov.iov_len;
		total+=user_iov.iov_len;
	}
	imported->message.iov=imported->iov;
	imported->message.iov_count=header->msg_iovlen;
	imported->message.length=total;
	return 0;
}

int message_import(
	mm_struct*mm,uintn_t user,int flags,bool receive,imported_message*imported
){
	int r;
	if(unlikely(!mm||!user||!imported))RET(EFAULT);
	memzero(imported,sizeof(*imported));
	if(mm_copy_from_user(mm,&imported->user,user,sizeof(imported->user))!=0)
		RET(EFAULT);
	if(!receive&&unlikely(imported->user.msg_controllen>(size_t)INT_MAX))
		RET(ENOBUFS);
	imported->message.mm=mm;
	imported->message.flags=flags;
	if(receive)
		imported->message.result_flags=flags&MSG_CMSG_CLOEXEC;
	if(unlikely((r=import_iovecs(mm,&imported->user,imported))!=0))return r;
	if(receive&&!imported->user.msg_control)
		imported->user.msg_controllen=0;
	imported->message.control=(socket_buffer){
		.mm=mm,
		.address=(uintn_t)imported->user.msg_control,
		.length=imported->user.msg_controllen,
	};
	imported->control_capacity=imported->user.msg_controllen;
	imported->message.control_length=receive?0:imported->user.msg_controllen;
	if(receive){
		imported->message.has_name=imported->user.msg_name!=NULL;
		if(imported->message.has_name){
			int32_t name_capacity=(int32_t)imported->user.msg_namelen;
			if(unlikely(name_capacity<0))RET(EINVAL);
			imported->name_capacity=MIN(
				(size_t)name_capacity,sizeof(imported->message.name.data)
			);
		}
		return 0;
	}
	if(imported->user.msg_name&&imported->user.msg_namelen){
		if(unlikely((r=address_from_user(
			mm,(uintn_t)imported->user.msg_name,
			imported->user.msg_namelen,&imported->message.name
		))!=0))return r;
		imported->message.has_name=true;
	}
	return 0;
}

void message_release(imported_message*imported){
	if(!imported)return;
	free(imported->iov);
	imported->iov=NULL;
}

int message_receive_commit(
	mm_struct*mm,uintn_t user,imported_message*imported
){
	uintn_t address;
	size_t copy;
	if(unlikely(!mm||!imported))RET(EFAULT);
	if(imported->message.has_name){
		if(unlikely(imported->message.name.length>sizeof(imported->message.name.data)))RET(EIO);
		copy=MIN(imported->name_capacity,(size_t)imported->message.name.length);
		imported->user.msg_namelen=imported->message.name.length;
		if(unlikely(
			user>UINTN_MAX-(uintn_t)offsetof(struct msghdr,msg_namelen)-
				sizeof(imported->user.msg_namelen)
		))RET(EFAULT);
		address=user+(uintn_t)offsetof(struct msghdr,msg_namelen);
		if(mm_copy_to_user(
			mm,address,
			&imported->user.msg_namelen,sizeof(imported->user.msg_namelen)
		)!=0)RET(EFAULT);
		if(copy&&mm_copy_to_user(
			mm,(uintn_t)imported->user.msg_name,
			imported->message.name.data,copy
		)!=0)RET(EFAULT);
	}
	if(imported->message.control_length>imported->control_capacity){
		imported->message.control_length=imported->control_capacity;
		imported->message.result_flags|=MSG_CTRUNC;
	}
	imported->user.msg_controllen=imported->message.control_length;
	imported->user.msg_flags=imported->message.result_flags;
	if(unlikely(
		user>UINTN_MAX-(uintn_t)offsetof(struct msghdr,msg_controllen)-
			sizeof(imported->user.msg_controllen)||
		user>UINTN_MAX-(uintn_t)offsetof(struct msghdr,msg_flags)-
			sizeof(imported->user.msg_flags)
	))RET(EFAULT);
	address=user+(uintn_t)offsetof(struct msghdr,msg_controllen);
	if(mm_copy_to_user(
		mm,address,
		&imported->user.msg_controllen,sizeof(imported->user.msg_controllen)
	)!=0||mm_copy_to_user(
		mm,user+(uintn_t)offsetof(struct msghdr,msg_flags),
		&imported->user.msg_flags,sizeof(imported->user.msg_flags)
	)!=0)RET(EFAULT);
	return 0;
}

static intn_t sys_socket(
	uintn_t domain,uintn_t type,uintn_t protocol,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo=NULL;
	int r,fd;
	int socket_type=(int)(uint32_t)type;
	uint32_t fdflags=has_bit(socket_type,SOCK_CLOEXEC)?FD_CLOEXEC:0;
	(void)a3;(void)a4;(void)a5;
	if((r=socket_create_file(
		(int)(uint32_t)domain,socket_type,(int)(uint32_t)protocol,&fo
	))!=0)
		return -r;
	if((fd=fd_install(fo,0,fdflags))<0){
		file_unref(fo);
		return fd;
	}
	return fd;
}

static intn_t sys_socketpair(
	uintn_t domain,uintn_t type,uintn_t protocol,uintn_t user,
	uintn_t a4,uintn_t a5
){
	file*first=NULL,*second=NULL;
	int r,fd[2];
	int socket_type=(int)(uint32_t)type;
	uint32_t fdflags=has_bit(socket_type,SOCK_CLOEXEC)?FD_CLOEXEC:0;
	mm_struct*mm=socket_syscall_mm();
	(void)a4;(void)a5;
	if(unlikely(!mm))return -EFAULT;
	if((r=socket_pair_files(
		(int)(uint32_t)domain,socket_type,(int)(uint32_t)protocol,
		&first,&second
	))!=0)return -r;
	if((fd[0]=fd_reserve(0))<0){
		file_unref(first),file_unref(second);
		return fd[0];
	}
	if((fd[1]=fd_reserve(0))<0){
		fd_unreserve(fd[0]);
		file_unref(first),file_unref(second);
		return fd[1];
	}
	if(mm_copy_to_user(mm,user,fd,sizeof(fd))!=0){
		fd_unreserve(fd[0]),fd_unreserve(fd[1]);
		file_unref(first),file_unref(second);
		return -EFAULT;
	}
	if(unlikely((r=fd_install_reserved_pair(
		fd[0],first,fdflags,fd[1],second,fdflags
	))<0)){
		fd_unreserve(fd[0]),fd_unreserve(fd[1]);
		file_unref(first),file_unref(second);
		return r;
	}
	return 0;
}

static intn_t sys_bind(
	uintn_t fd,uintn_t user,uintn_t length,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	socket*sock;
	socket_address address;
	mm_struct*mm=socket_syscall_mm();
	int r;
	(void)a3;(void)a4;(void)a5;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if((r=address_from_user(mm,user,length,&address))==0)
		r=socket_bind(sock,&address);
	file_unref(fo);
	return r?-r:0;
}

static intn_t sys_connect(
	uintn_t fd,uintn_t user,uintn_t length,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	socket*sock;
	socket_address address;
	mm_struct*mm=socket_syscall_mm();
	int r;
	(void)a3;(void)a4;(void)a5;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if((r=address_from_user(mm,user,length,&address))==0)
		r=socket_connect(sock,&address,has_bit(fo->flags,FILE_NONBLOCK)?SOCK_NONBLOCK:0);
	file_unref(fo);
	return r?-r:0;
}

static intn_t sys_listen(
	uintn_t fd,uintn_t backlog,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	socket*sock;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	r=socket_listen(sock,(int)(uint32_t)backlog);
	file_unref(fo);
	return r?-r:0;
}

static intn_t accept_common(
	uintn_t fd,uintn_t user_address,uintn_t user_length,uintn_t flags
){
	file*fo,*accepted=NULL;
	socket*sock;
	socket_address peer;
	user_address_output output;
	mm_struct*mm=socket_syscall_mm();
	int r,newfd=-1,installed,operation_flags;
	flags=(uintn_t)(uint32_t)flags;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if(unlikely(flags&~(SOCK_NONBLOCK|SOCK_CLOEXEC))){
		r=EINVAL;
		goto done;
	}
	if((newfd=fd_reserve(0))<0){
		r=-newfd,newfd=-1;
		goto done;
	}
	operation_flags=(int)(uint32_t)flags;
	if(has_bit(fo->flags,FILE_NONBLOCK))operation_flags|=SOCK_NONBLOCK;
	r=socket_accept(sock,operation_flags,user_address?&peer:NULL,&accepted);
	if(r)goto done;
	/* Linux accept() does not inherit O_NONBLOCK from the listening socket. */
	if(!has_bit(flags,SOCK_NONBLOCK))accepted->flags&=~FILE_NONBLOCK;
	if(user_address){
		if((r=address_output_prepare(mm,user_address,user_length,&output))!=0)goto done;
		if((r=address_output_commit(mm,&output,&peer))!=0)goto done;
	}
	installed=fd_install_reserved(
		newfd,accepted,has_bit(flags,SOCK_CLOEXEC)?FD_CLOEXEC:0
	);
	if(installed<0){
		r=-installed;
		goto done;
	}
	accepted=NULL;
	file_unref(fo);
	return newfd;
	done:
	if(newfd>=0)fd_unreserve(newfd);
	if(accepted)file_unref(accepted);
	file_unref(fo);
	return -r;
}

static intn_t sys_accept(
	uintn_t fd,uintn_t address,uintn_t length,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a3;(void)a4;(void)a5;
	return accept_common(fd,address,length,0);
}

static intn_t sys_accept4(
	uintn_t fd,uintn_t address,uintn_t length,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	(void)a4;(void)a5;
	return accept_common(fd,address,length,flags);
}

static intn_t getname_common(
	uintn_t fd,uintn_t user_address,uintn_t user_length,bool peer
){
	file*fo;
	socket*sock;
	socket_address address;
	user_address_output output;
	mm_struct*mm=socket_syscall_mm();
	int r;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	r=socket_getname(sock,&address,peer);
	if(!r)r=address_output_prepare(mm,user_address,user_length,&output);
	if(!r)r=address_output_commit(mm,&output,&address);
	file_unref(fo);
	return r?-r:0;
}

static intn_t sys_getsockname(
	uintn_t fd,uintn_t address,uintn_t length,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a3;(void)a4;(void)a5;
	return getname_common(fd,address,length,false);
}

static intn_t sys_getpeername(
	uintn_t fd,uintn_t address,uintn_t length,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a3;(void)a4;(void)a5;
	return getname_common(fd,address,length,true);
}

intn_t sys_sendto(
	uintn_t fd,uintn_t buffer,uintn_t length,uintn_t flags,
	uintn_t user_address,uintn_t address_length
){
	file*fo;
	socket*sock;
	socket_iovec iov={.base=buffer,.length=(size_t)length};
	socket_message message={.iov=&iov,.iov_count=1,.length=(size_t)length};
	mm_struct*mm=socket_syscall_mm();
	size_t sent=0;
	int r;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	message.mm=mm;
	message.flags=socket_call_flags(fo,flags);
	if(user_address){
		if((r=address_from_user(
			mm,user_address,address_length,&message.name
		))!=0)goto done;
		message.has_name=true;
	}
	r=socket_sendmsg(sock,&message,&sent);
done:
	file_unref(fo);
	return r?-(intn_t)r:(intn_t)sent;
}

REGISTER_SYSCALL(socket,SYS_socket,"socket",sys_socket);
REGISTER_SYSCALL(socketpair,SYS_socketpair,"socketpair",sys_socketpair);
REGISTER_SYSCALL(bind,SYS_bind,"bind",sys_bind);
REGISTER_SYSCALL(listen,SYS_listen,"listen",sys_listen);
REGISTER_SYSCALL(accept,SYS_accept,"accept",sys_accept);
REGISTER_SYSCALL(connect,SYS_connect,"connect",sys_connect);
REGISTER_SYSCALL(getsockname,SYS_getsockname,"getsockname",sys_getsockname);
REGISTER_SYSCALL(getpeername,SYS_getpeername,"getpeername",sys_getpeername);
REGISTER_SYSCALL(sendto,SYS_sendto,"sendto",sys_sendto);
REGISTER_SYSCALL(accept4,SYS_accept4,"accept4",sys_accept4);
