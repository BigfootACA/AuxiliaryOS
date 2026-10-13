#include"poll-private.h"

static intn_t do_ppoll(
	uintn_t user_fds,uintn_t nfds_value,const poll_timeout*timeout,
	uintn_t mask,uintn_t mask_size
){
	struct pollfd*fds=NULL;
	mm_struct*mm;
	task*t=task_current();
	/* Linux declares the raw syscall argument as unsigned int. */
	nfds_t nfds=(nfds_t)(uint32_t)nfds_value;
	uint64_t saved=0;
	bool changed=false;
	int r;
	if(unlikely(nfds>FD_MAX))return -EINVAL;
	if(unlikely(!t||!(mm=t->mm)))return -EFAULT;
	if(nfds){
		if(unlikely(!user_fds||nfds>SIZE_MAX/sizeof(*fds)))return -EFAULT;
		if(unlikely(!(fds=malloc(nfds*sizeof(*fds)))))return -ENOMEM;
		if(mm_copy_from_user(mm,fds,user_fds,nfds*sizeof(*fds))!=0){
			free(fds);
			return -EFAULT;
		}
	}
	if((r=poll_install_mask(mm,mask,mask_size,&saved,&changed))!=0){
		r=-r;
		goto done;
	}
	r=poll_run(fds,nfds,timeout);
	poll_restore_mask(saved,changed,r==-EINTR);
	if(r>=0&&nfds&&mm_copy_to_user(
		mm,user_fds,fds,nfds*sizeof(*fds)
	)!=0)r=-EFAULT;
	done:
	free(fds);
	return r;
}

static intn_t sys_ppoll(
	uintn_t fds,uintn_t nfds,uintn_t timeout_ptr,
	uintn_t mask,uintn_t mask_size,uintn_t unused
){
	struct poll_timespec64 ts;
	poll_timeout timeout={.finite=false};
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	struct poll_timespec64 started={0},remaining;
	int r;
	(void)unused;
	if(timeout_ptr){
		if(unlikely(!mm||mm_copy_from_user(mm,&ts,timeout_ptr,sizeof(ts))!=0))
			return -EFAULT;
		if((r=poll_timeout64(&ts,&timeout))!=0)return -r;
		started=poll_now_timespec();
	}
	r=(int)do_ppoll(fds,nfds,&timeout,mask,mask_size);
	if(timeout_ptr){
		remaining=poll_remaining_timespec(&timeout,started);
		ts=remaining;
		if(unlikely(mm_copy_to_user(mm,timeout_ptr,&ts,sizeof(ts))!=0))
			return -EFAULT;
	}
	return r;
}

static intn_t sys_ppoll_time32(
	uintn_t fds,uintn_t nfds,uintn_t timeout_ptr,
	uintn_t mask,uintn_t mask_size,uintn_t unused
){
	struct poll_timespec32 old;
	struct poll_timespec64 ts;
	poll_timeout timeout={.finite=false};
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	struct poll_timespec64 started={0},remaining;
	int r;
	(void)unused;
	if(timeout_ptr){
		if(unlikely(!mm||mm_copy_from_user(mm,&old,timeout_ptr,sizeof(old))!=0))
			return -EFAULT;
		ts=(struct poll_timespec64){.tv_sec=old.tv_sec,.tv_nsec=old.tv_nsec};
		if((r=poll_timeout64(&ts,&timeout))!=0)return -r;
		started=poll_now_timespec();
	}
	r=(int)do_ppoll(fds,nfds,&timeout,mask,mask_size);
	if(timeout_ptr){
		remaining=poll_remaining_timespec(&timeout,started);
		old.tv_sec=(int32_t)remaining.tv_sec;
		old.tv_nsec=(int32_t)remaining.tv_nsec;
		if(unlikely(mm_copy_to_user(mm,timeout_ptr,&old,sizeof(old))!=0))
			return -EFAULT;
	}
	return r;
}

static intn_t sys_poll_compat(
	uintn_t fds,uintn_t nfds,uintn_t timeout_value,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	int timeout_ms=(int)(intn_t)timeout_value;
	poll_timeout timeout={
		.finite=timeout_ms>=0,
		.milliseconds=timeout_ms>=0?(uint64_t)timeout_ms:0,
	};
	(void)a3;(void)a4;(void)a5;
	return do_ppoll(fds,nfds,&timeout,0,0);
}

REGISTER_SYSCALL(ppoll,SYS_ppoll,"ppoll",sys_ppoll);
REGISTER_SYSCALL(ppoll_time64,SYS_ppoll_time64,"ppoll_time64",sys_ppoll);
REGISTER_SYSCALL(
	ppoll_time32_compat,SYS_ppoll_time32_compat,
	"ppoll_time32",sys_ppoll_time32
);
REGISTER_SYSCALL(poll_compat,SYS_poll_compat,"poll",sys_poll_compat);
