/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible socket system calls.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<fcntl.h>
#include<sys/socket.h>
#include"task.h"
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/syscall.h>
#include<kernel/filesystem.h>
#include<kernel/fd.h>
#include<kernel/vma.h>
#include<kernel/socket.h>

typedef struct imported_message{
	struct msghdr user;
	socket_message message;
	socket_iovec*iov;
	size_t name_capacity;
	size_t control_capacity;
}imported_message;

typedef struct user_address_output{
	uintn_t address;
	uintn_t length;
	socklen_t capacity;
	bool enabled;
}user_address_output;

static mm_struct*socket_syscall_mm(void){
	task*current=task_current();
	return current?current->mm:NULL;
}

static int socket_fd_get(uintn_t fd,file**file_out,socket**socket_out){
	file*fo;
	socket*sock;
	if(unlikely(!file_out||!socket_out))RET(EINVAL);
	*file_out=NULL,*socket_out=NULL;
	if(unlikely(!(fo=fd_get((int)fd))))RET(EBADF);
	if(unlikely(!(sock=socket_from_file(fo)))){
		file_unref(fo);
		RET(ENOTSOCK);
	}
	*file_out=fo,*socket_out=sock;
	return 0;
}

static int socket_call_flags(file*fo,uintn_t flags){
	int result=(int)(uint32_t)flags;
	if(fo&&has_bit(fo->flags,FILE_NONBLOCK))result|=MSG_DONTWAIT;
	return result;
}

static int address_from_user(
	mm_struct*mm,uintn_t user,uintn_t length,socket_address*address
){
	if(unlikely(!mm||!address))RET(EFAULT);
	memzero(address,sizeof(*address));
	if(unlikely(length>sizeof(address->data)))RET(EINVAL);
	address->length=(socklen_t)length;
	if(!length)return 0;
	if(unlikely(!user||mm_copy_from_user(
		mm,address->data,user,(size_t)length
	)!=0))RET(EFAULT);
	return 0;
}

static int address_output_prepare(
	mm_struct*mm,uintn_t address,uintn_t length,user_address_output*out
){
	int capacity;
	if(unlikely(!mm||!out))RET(EFAULT);
	memzero(out,sizeof(*out));
	if(!address)return 0;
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

static int address_output_commit(
	mm_struct*mm,const user_address_output*out,const socket_address*address
){
	int actual;
	size_t copy;
	if(unlikely(!mm||!out||!address))RET(EFAULT);
	if(!out->enabled)return 0;
	if(unlikely(address->length>sizeof(address->data)))RET(EIO);
	actual=(int)address->length;
	copy=MIN((size_t)out->capacity,(size_t)address->length);
	if(copy&&mm_copy_to_user(mm,out->address,address->data,copy)!=0)RET(EFAULT);
	if(mm_copy_to_user(mm,out->length,&actual,sizeof(actual))!=0)RET(EFAULT);
	return 0;
}

static int import_iovecs(
	mm_struct*mm,const struct msghdr*header,imported_message*imported
){
	struct iovec user_iov;
	size_t total=0,i;
	if(unlikely(header->msg_iovlen>SOCKET_IOV_MAX))RET(EMSGSIZE);
	if(!header->msg_iovlen)return 0;
	if(unlikely(!header->msg_iov))RET(EFAULT);
	if(unlikely(!(imported->iov=zalloc(
		header->msg_iovlen*sizeof(*imported->iov)
	))))RET(ENOMEM);
	for(i=0;i<header->msg_iovlen;i++){
		if(mm_copy_from_user(
			mm,&user_iov,
			(uintn_t)header->msg_iov+i*sizeof(user_iov),sizeof(user_iov)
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

static int message_import(
	mm_struct*mm,uintn_t user,int flags,bool receive,imported_message*imported
){
	int r;
	if(unlikely(!mm||!user||!imported))RET(EFAULT);
	memzero(imported,sizeof(*imported));
	if(mm_copy_from_user(mm,&imported->user,user,sizeof(imported->user))!=0)
		RET(EFAULT);
	imported->message.mm=mm;
	imported->message.flags=flags;
	if(unlikely((r=import_iovecs(mm,&imported->user,imported))!=0))return r;
	imported->message.control=(socket_buffer){
		.mm=mm,
		.address=(uintn_t)imported->user.msg_control,
		.length=imported->user.msg_controllen,
	};
	imported->control_capacity=imported->user.msg_controllen;
	imported->message.control_length=receive?0:imported->user.msg_controllen;
	if(receive){
		imported->message.has_name=imported->user.msg_name!=NULL;
		imported->name_capacity=imported->user.msg_namelen;
		return 0;
	}
	if(imported->user.msg_name||imported->user.msg_namelen){
		if(unlikely((r=address_from_user(
			mm,(uintn_t)imported->user.msg_name,
			imported->user.msg_namelen,&imported->message.name
		))!=0))return r;
		imported->message.has_name=true;
	}
	return 0;
}

static void message_release(imported_message*imported){
	if(!imported)return;
	free(imported->iov);
	imported->iov=NULL;
}

static int message_receive_commit(
	mm_struct*mm,uintn_t user,imported_message*imported
){
	size_t copy;
	if(unlikely(!mm||!imported))RET(EFAULT);
	if(imported->message.has_name){
		if(unlikely(imported->message.name.length>
			sizeof(imported->message.name.data)))RET(EIO);
		copy=MIN(imported->name_capacity,
			(size_t)imported->message.name.length);
		if(copy&&mm_copy_to_user(
			mm,(uintn_t)imported->user.msg_name,
			imported->message.name.data,copy
		)!=0)RET(EFAULT);
		imported->user.msg_namelen=imported->message.name.length;
	}else imported->user.msg_namelen=0;
	if(imported->message.control_length>imported->control_capacity){
		imported->message.control_length=imported->control_capacity;
		imported->message.result_flags|=MSG_CTRUNC;
	}
	imported->user.msg_controllen=imported->message.control_length;
	imported->user.msg_flags=imported->message.result_flags;
	return mm_copy_to_user(mm,user,&imported->user,sizeof(imported->user))==0?
		0:SETERR(EFAULT);
}

static intn_t sys_socket(
	uintn_t domain,uintn_t type,uintn_t protocol,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo=NULL;
	int r,fd;
	uint32_t fdflags=has_bit(type,SOCK_CLOEXEC)?FD_CLOEXEC:0;
	(void)a3;(void)a4;(void)a5;
	if((r=socket_create_file((int)domain,(int)type,(int)protocol,&fo))!=0)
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
	uint32_t fdflags=has_bit(type,SOCK_CLOEXEC)?FD_CLOEXEC:0;
	mm_struct*mm=socket_syscall_mm();
	(void)a4;(void)a5;
	if(unlikely(!mm))return -EFAULT;
	if((r=socket_pair_files(
		(int)domain,(int)type,(int)protocol,&first,&second
	))!=0)return -r;
	if((fd[0]=fd_install(first,0,fdflags))<0){
		file_unref(first),file_unref(second);
		return fd[0];
	}
	if((fd[1]=fd_install(second,0,fdflags))<0){
		fd_close(fd[0]),file_unref(second);
		return fd[1];
	}
	if(mm_copy_to_user(mm,user,fd,sizeof(fd))!=0){
		fd_close(fd[0]),fd_close(fd[1]);
		return -EFAULT;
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
		r=socket_connect(sock,&address,
			has_bit(fo->flags,FILE_NONBLOCK)?SOCK_NONBLOCK:0);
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
	r=socket_listen(sock,(int)backlog);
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
	int r,newfd,operation_flags;
	if(unlikely(flags&~(SOCK_NONBLOCK|SOCK_CLOEXEC)))return -EINVAL;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if((r=address_output_prepare(mm,user_address,user_length,&output))!=0)
		goto done;
	operation_flags=(int)flags;
	if(has_bit(fo->flags,FILE_NONBLOCK))operation_flags|=SOCK_NONBLOCK;
	r=socket_accept(sock,operation_flags,output.enabled?&peer:NULL,&accepted);
	if(r)goto done;
	/* Linux accept() does not inherit O_NONBLOCK from the listening socket. */
	if(!has_bit(flags,SOCK_NONBLOCK))accepted->flags&=~FILE_NONBLOCK;
	if(output.enabled&&(r=address_output_commit(mm,&output,&peer))!=0)goto done;
	newfd=fd_install(accepted,0,has_bit(flags,SOCK_CLOEXEC)?FD_CLOEXEC:0);
	if(newfd<0){r=-newfd;goto done;}
	accepted=NULL;
	file_unref(fo);
	return newfd;
	done:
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
	if(unlikely(!user_address||!user_length))return -EFAULT;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if((r=address_output_prepare(mm,user_address,user_length,&output))==0&&
	   (r=socket_getname(sock,&address,peer))==0)
		r=address_output_commit(mm,&output,&address);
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

static intn_t sys_sendto(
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
	if(user_address||address_length){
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

static intn_t sys_recvfrom(
	uintn_t fd,uintn_t buffer,uintn_t length,uintn_t flags,
	uintn_t user_address,uintn_t user_length
){
	file*fo;
	socket*sock;
	socket_iovec iov={.base=buffer,.length=(size_t)length};
	socket_message message={.iov=&iov,.iov_count=1,.length=(size_t)length};
	user_address_output output;
	mm_struct*mm=socket_syscall_mm();
	size_t received=0;
	int r;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if((r=address_output_prepare(mm,user_address,user_length,&output))!=0)
		goto done;
	message.mm=mm;
	message.flags=socket_call_flags(fo,flags);
	message.has_name=output.enabled;
	r=socket_recvmsg(sock,&message,&received);
	if(!r&&output.enabled)r=address_output_commit(mm,&output,&message.name);
	done:
	file_unref(fo);
	return r?-(intn_t)r:(intn_t)received;
}

static intn_t sys_send_compat(
	uintn_t fd,uintn_t buffer,uintn_t length,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	(void)a4;(void)a5;
	return sys_sendto(fd,buffer,length,flags,0,0);
}

static intn_t sys_recv_compat(
	uintn_t fd,uintn_t buffer,uintn_t length,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	(void)a4;(void)a5;
	return sys_recvfrom(fd,buffer,length,flags,0,0);
}

static intn_t sys_sendmsg(
	uintn_t fd,uintn_t user,uintn_t flags,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	socket*sock;
	imported_message imported={0};
	mm_struct*mm=socket_syscall_mm();
	size_t sent=0;
	int r;
	(void)a3;(void)a4;(void)a5;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if((r=message_import(
		mm,user,socket_call_flags(fo,flags),false,&imported
	))==0)r=socket_sendmsg(sock,&imported.message,&sent);
	message_release(&imported);
	file_unref(fo);
	return r?-(intn_t)r:(intn_t)sent;
}

static intn_t sys_recvmsg(
	uintn_t fd,uintn_t user,uintn_t flags,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	socket*sock;
	imported_message imported={0};
	mm_struct*mm=socket_syscall_mm();
	size_t received=0;
	int r;
	(void)a3;(void)a4;(void)a5;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if((r=message_import(
		mm,user,socket_call_flags(fo,flags),true,&imported
	))==0){
		r=socket_recvmsg(sock,&imported.message,&received);
		if(!r)r=message_receive_commit(mm,user,&imported);
	}
	message_release(&imported);
	file_unref(fo);
	return r?-(intn_t)r:(intn_t)received;
}

static intn_t sys_setsockopt(
	uintn_t fd,uintn_t level,uintn_t option,uintn_t user,uintn_t length,
	uintn_t a5
){
	file*fo;
	socket*sock;
	mm_struct*mm=socket_syscall_mm();
	socket_buffer value={.mm=mm,.address=user,.length=(size_t)length};
	int r;
	(void)a5;
	if(unlikely(length>INT_MAX))return -EINVAL;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	r=socket_setsockopt(sock,(int)level,(int)option,&value);
	file_unref(fo);
	return r?-r:0;
}

static intn_t sys_getsockopt(
	uintn_t fd,uintn_t level,uintn_t option,uintn_t user,uintn_t user_length,
	uintn_t a5
){
	file*fo;
	socket*sock;
	mm_struct*mm=socket_syscall_mm();
	socket_buffer value;
	socklen_t actual;
	int length,r;
	(void)a5;
	if(unlikely(!mm||!user_length||mm_copy_from_user(
		mm,&length,user_length,sizeof(length)
	)!=0))return -EFAULT;
	if(unlikely(length<0))return -EINVAL;
	actual=(socklen_t)length;
	value=(socket_buffer){.mm=mm,.address=user,.length=actual};
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	r=socket_getsockopt(sock,(int)level,(int)option,&value,&actual);
	file_unref(fo);
	if(r)return -r;
	if(unlikely(actual>INT_MAX))return -EOVERFLOW;
	length=(int)actual;
	return mm_copy_to_user(mm,user_length,&length,sizeof(length))==0?0:-EFAULT;
}

static intn_t sys_shutdown(
	uintn_t fd,uintn_t how,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	socket*sock;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	r=socket_shutdown(sock,(int)how);
	file_unref(fo);
	return r?-r:0;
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
REGISTER_SYSCALL(recvfrom,SYS_recvfrom,"recvfrom",sys_recvfrom);
REGISTER_SYSCALL(setsockopt,SYS_setsockopt,"setsockopt",sys_setsockopt);
REGISTER_SYSCALL(getsockopt,SYS_getsockopt,"getsockopt",sys_getsockopt);
REGISTER_SYSCALL(shutdown,SYS_shutdown,"shutdown",sys_shutdown);
REGISTER_SYSCALL(sendmsg,SYS_sendmsg,"sendmsg",sys_sendmsg);
REGISTER_SYSCALL(recvmsg,SYS_recvmsg,"recvmsg",sys_recvmsg);
REGISTER_SYSCALL(accept4,SYS_accept4,"accept4",sys_accept4);
REGISTER_SYSCALL(
	socket_send_compat,SYS_socket_send_compat,"send",sys_send_compat
);
REGISTER_SYSCALL(
	socket_recv_compat,SYS_socket_recv_compat,"recv",sys_recv_compat
);
