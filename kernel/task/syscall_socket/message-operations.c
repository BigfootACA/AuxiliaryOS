#include"socket-private.h"
#include"../syscall_poll/poll-private.h"
#include<kernel/task/restart.h>

#define SOCKET_MMSG_MAX SOCKET_IOV_MAX

static int mmsg_address(
	uintn_t vector,unsigned int index,uintn_t*address
){
	uintn_t offset;
	uintn_t span=sizeof(struct mmsghdr);
	if(unlikely(!address||(uintn_t)index>UINTN_MAX/sizeof(struct mmsghdr)))RET(EFAULT);
	offset=(uintn_t)index*sizeof(struct mmsghdr);
	if(unlikely(span>UINTN_MAX-offset||vector>UINTN_MAX-offset-span))RET(EFAULT);
	*address=vector+offset;
	return 0;
}

static int mmsg_length_output(
	mm_struct*mm,uintn_t vector,unsigned int index,size_t length
){
	uintn_t address=0;
	unsigned int result;
	int r;
	if(unlikely(length>UINT_MAX))RET(EOVERFLOW);
	if((r=mmsg_address(vector,index,&address))!=0)return r;
	result=(unsigned int)length;
	if(mm_copy_to_user(
		mm,address+offsetof(struct mmsghdr,msg_len),&result,sizeof(result)
	)!=0)RET(EFAULT);
	return 0;
}

static int mmsg_timeout_import(
	mm_struct*mm,uintn_t user,bool time32,poll_timeout*timeout,
	struct poll_timespec64*started
){
	struct poll_timespec64 ts;
	struct poll_timespec32 old;
	int r;
	if(!user){
		timeout->finite=false;
		return 0;
	}
	if(time32){
		if(mm_copy_from_user(mm,&old,user,sizeof(old))!=0)RET(EFAULT);
		ts=(struct poll_timespec64){.tv_sec=old.tv_sec,.tv_nsec=old.tv_nsec};
	}else if(mm_copy_from_user(mm,&ts,user,sizeof(ts))!=0)RET(EFAULT);
	if((r=poll_timeout64(&ts,timeout))!=0)return r;
	*started=poll_now_timespec();
	return 0;
}

static int mmsg_timeout_commit(
	mm_struct*mm,uintn_t user,bool time32,
	const poll_timeout*timeout,struct poll_timespec64 started
){
	struct poll_timespec64 remaining;
	struct poll_timespec32 old;
	if(!user||!timeout->finite)return 0;
	remaining=poll_remaining_timespec(timeout,started);
	if(time32){
		if(remaining.tv_sec>INT32_MAX)remaining.tv_sec=INT32_MAX;
		old=(struct poll_timespec32){
			.tv_sec=(int32_t)remaining.tv_sec,
			.tv_nsec=(int32_t)remaining.tv_nsec,
		};
		if(mm_copy_to_user(mm,user,&old,sizeof(old))!=0)RET(EFAULT);
		return 0;
	}
	if(mm_copy_to_user(mm,user,&remaining,sizeof(remaining))!=0)RET(EFAULT);
	return 0;
}

static int mmsg_wait(
	uintn_t fd,const poll_timeout*timeout,struct poll_timespec64 started
){
	struct pollfd descriptor={.fd=(int)(uint32_t)fd,.events=POLLIN};
	poll_timeout remaining;
	struct poll_timespec64 left;
	int r;
	if(!timeout->finite)return 0;
	left=poll_remaining_timespec(timeout,started);
	if(!left.tv_sec&&!left.tv_nsec)RET(EAGAIN);
	if((r=poll_timeout64(&left,&remaining))!=0)return r;
	r=poll_run(&descriptor,1,&remaining);
	if(r==-EINTR)return syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(r<0)return -r;
	if(!r)RET(EAGAIN);
	return 0;
}

static int mmsg_socket_error_take(socket*sock){
	int error;
	if(unlikely(!sock))return 0;
	spinlock_lock(&sock->lock);
	error=sock->error;
	sock->error=0;
	spinlock_unlock(&sock->lock);
	return error;
}

static void mmsg_socket_error_record(socket*sock,int error){
	if(!sock||!error)return;
	spinlock_lock(&sock->lock);
	sock->error=error;
	spinlock_unlock(&sock->lock);
}

static intn_t sys_sendmmsg(
	uintn_t fd,uintn_t user,uintn_t count,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	file*fo;
	socket*sock;
	mm_struct*mm=socket_syscall_mm();
	unsigned int total=(unsigned int)count,i;
	int call_flags,r;
	size_t sent;
	(void)a4;(void)a5;
	if(total>SOCKET_MMSG_MAX)total=SOCKET_MMSG_MAX;
	if(unlikely(total&&!user))return -EFAULT;
	if(!total)return 0;
	if(unlikely(!mm))return -EFAULT;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	call_flags=socket_call_flags(fo,flags);
	for(i=0;i<total;i++){
		imported_message imported={0};
		uintn_t address=0;
		if((r=mmsg_address(user,i,&address))==0)
			r=message_import(mm,address,call_flags,false,&imported);
		sent=0;
		if(!r)r=socket_sendmsg(sock,&imported.message,&sent);
		if(!r)r=mmsg_length_output(mm,user,i,sent);
		message_release(&imported);
		if(r)break;
	}
	file_unref(fo);
	return r?(i?((intn_t)i):-(intn_t)r):(intn_t)i;
}

static intn_t sys_recvmmsg_common(
	uintn_t fd,uintn_t user,uintn_t count,uintn_t flags,
	uintn_t timeout_user,bool time32
){
	file*fo;
	socket*sock;
	mm_struct*mm=socket_syscall_mm();
	poll_timeout timeout={.finite=false};
	struct poll_timespec64 started={0};
	unsigned int total=(unsigned int)count,i;
	int call_flags,r,timeout_result;
	size_t received;
	if(unlikely(total&&!user))return -EFAULT;
	if(unlikely(!mm))return -EFAULT;
	if((r=mmsg_timeout_import(
		mm,timeout_user,time32,&timeout,&started
	))!=0)return -r;
	if(!total)return 0;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if((r=mmsg_socket_error_take(sock))!=0){
		file_unref(fo);
		return -r;
	}
	call_flags=socket_call_flags(fo,flags)&~MSG_WAITFORONE;
	for(i=0;i<total;i++){
		imported_message imported={0};
		uintn_t address=0;
		int message_flags=call_flags;
		if(i&&has_bit(flags,MSG_WAITFORONE))message_flags|=MSG_DONTWAIT;
		if((r=mmsg_address(user,i,&address))==0)
			r=message_import(mm,address,message_flags,true,&imported);
		if(r){
			message_release(&imported);
			break;
		}
		if(!(message_flags&MSG_DONTWAIT)){
			timeout_result=mmsg_wait(fd,&timeout,started);
			if(timeout_result){
				r=timeout_result;
				message_release(&imported);
				break;
			}
		}
		received=0;
		if(!r)r=socket_recvmsg(sock,&imported.message,&received);
		if(!r)r=message_receive_commit(mm,address,&imported);
		if(!r)r=mmsg_length_output(mm,user,i,received);
		message_release(&imported);
		if(r)break;
	}
	if(i&&(timeout_result=mmsg_timeout_commit(
		mm,timeout_user,time32,&timeout,started
	))!=0){
		file_unref(fo);
		return -(intn_t)timeout_result;
	}
	// the call made again waits for what is left of the time
	if(!i&&r==EINTR&&mmsg_timeout_commit(mm,timeout_user,time32,&timeout,started)!=0)
		syscall_restart_forget();
	// a signal is over by the next call
	if(i&&r&&r!=EAGAIN&&r!=EINTR)mmsg_socket_error_record(sock,r);
	file_unref(fo);
	return r?(i?((intn_t)i):-(intn_t)r):(intn_t)i;
}

static intn_t sys_recvmmsg(
	uintn_t fd,uintn_t user,uintn_t count,uintn_t flags,
	uintn_t timeout,uintn_t a5
){
	(void)a5;
	return sys_recvmmsg_common(fd,user,count,flags,timeout,false);
}

static intn_t sys_recvmmsg_time32(
	uintn_t fd,uintn_t user,uintn_t count,uintn_t flags,
	uintn_t timeout,uintn_t a5
){
	(void)a5;
	return sys_recvmmsg_common(fd,user,count,flags,timeout,true);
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
	message.mm=mm;
	message.flags=socket_call_flags(fo,flags);
	message.has_name=user_address!=0;
	r=socket_recvmsg(sock,&message,&received);
	if(!r&&user_address){
		if((r=address_output_prepare(mm,user_address,user_length,&output))==0)
			r=address_output_commit(mm,&output,&message.name);
	}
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
	uint32_t option_length=(uint32_t)length;
	socket_buffer value={.mm=mm,.address=user,.length=option_length};
	int r;
	(void)a5;
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if(unlikely(option_length>INT_MAX))r=EINVAL;
	else r=socket_setsockopt(
		sock,(int)(uint32_t)level,(int)(uint32_t)option,&value
	);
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
	if((r=socket_fd_get(fd,&fo,&sock))!=0)return -r;
	if(unlikely(!mm||!user_length||mm_copy_from_user(
		mm,&length,user_length,sizeof(length)
	)!=0)){
		r=EFAULT;
		goto done;
	}
	if(unlikely(length<0)){
		r=EINVAL;
		goto done;
	}
	actual=(socklen_t)length;
	value=(socket_buffer){.mm=mm,.address=user,.length=actual};
	r=socket_getsockopt(
		sock,(int)(uint32_t)level,(int)(uint32_t)option,&value,&actual
	);
	if(r&&!(r==ERANGE&&(int)level==SOL_SOCKET&&(int)option==SO_PEERSEC))goto done;
	if(unlikely(actual>INT_MAX)){
		r=EOVERFLOW;
		goto done;
	}
	length=(int)actual;
	if(mm_copy_to_user(mm,user_length,&length,sizeof(length))!=0)r=EFAULT;
	done:
	file_unref(fo);
	return r?-r:0;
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
	r=socket_shutdown(sock,(int)(uint32_t)how);
	file_unref(fo);
	return r?-r:0;
}

REGISTER_SYSCALL(recvfrom,SYS_recvfrom,"recvfrom",sys_recvfrom);
REGISTER_SYSCALL(setsockopt,SYS_setsockopt,"setsockopt",sys_setsockopt);
REGISTER_SYSCALL(getsockopt,SYS_getsockopt,"getsockopt",sys_getsockopt);
REGISTER_SYSCALL(shutdown,SYS_shutdown,"shutdown",sys_shutdown);
REGISTER_SYSCALL(sendmsg,SYS_sendmsg,"sendmsg",sys_sendmsg);
REGISTER_SYSCALL(recvmsg,SYS_recvmsg,"recvmsg",sys_recvmsg);
REGISTER_SYSCALL(sendmmsg,SYS_sendmmsg,"sendmmsg",sys_sendmmsg);
REGISTER_SYSCALL(recvmmsg,SYS_recvmmsg,"recvmmsg",sys_recvmmsg);
REGISTER_SYSCALL(
	recvmmsg_time64,SYS_recvmmsg_time64,"recvmmsg_time64",sys_recvmmsg
);
REGISTER_SYSCALL_INTERNAL(
	recvmmsg_time32_compat,SYS_compat_recvmmsg_time32,
	"recvmmsg_time32",sys_recvmmsg_time32
);
REGISTER_SYSCALL_INTERNAL(
	socket_send_compat,SYS_compat_socket_send,"send",sys_send_compat
);
REGISTER_SYSCALL_INTERNAL(
	socket_recv_compat,SYS_compat_socket_recv,"recv",sys_recv_compat
);
