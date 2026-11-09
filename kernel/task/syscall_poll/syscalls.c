#include"poll-private.h"

struct select_sigmask{
	uintn_t mask;
	uintn_t size;
};

#define SELECT_FD_WORDS 16
struct select_fdset{
	unsigned long bits[SELECT_FD_WORDS];
};

static void select_set(int fd,struct select_fdset*set){
	set->bits[(unsigned)fd/(8*sizeof(unsigned long))]|=
		1UL<<((unsigned)fd%(8*sizeof(unsigned long)));
}

static bool select_isset(int fd,const struct select_fdset*set){
	return !!(set->bits[(unsigned)fd/(8*sizeof(unsigned long))]&
		(1UL<<((unsigned)fd%(8*sizeof(unsigned long)))));
}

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

static intn_t sys_pselect6(
	uintn_t nfds_value,uintn_t readfds,uintn_t writefds,
	uintn_t exceptfds,uintn_t timeout_ptr,uintn_t sig_ptr
){
	struct pollfd*fds=NULL;
	struct select_sigmask sig;
	struct select_fdset in_read,in_write,in_except;
	struct select_fdset out_read,out_write,out_except;
	struct poll_timespec64 ts;
	poll_timeout timeout={.finite=false};
	mm_struct*mm=task_current()?task_current()->mm:NULL;
	nfds_t nfds=(nfds_t)(uint32_t)nfds_value;
	size_t bytes;
	uint64_t saved=0;
	bool changed=false,have_sig=false;
	int r;
	if(unlikely(!mm||nfds>FD_MAX))return -EINVAL;
	bytes=(nfds+7)/8;
	memzero(&in_read,sizeof(in_read));
	memzero(&in_write,sizeof(in_write));
	memzero(&in_except,sizeof(in_except));
	if(readfds&&mm_copy_from_user(mm,&in_read,readfds,bytes))return -EFAULT;
	if(writefds&&mm_copy_from_user(mm,&in_write,writefds,bytes))return -EFAULT;
	if(exceptfds&&mm_copy_from_user(mm,&in_except,exceptfds,bytes))return -EFAULT;
	if(timeout_ptr){
		if(mm_copy_from_user(mm,&ts,timeout_ptr,sizeof(ts)))return -EFAULT;
		if(ts.tv_sec<0||ts.tv_nsec<0||ts.tv_nsec>=1000000000LL)return -EINVAL;
		timeout.finite=true;
		timeout.milliseconds=(uint64_t)ts.tv_sec>
			(UINT64_MAX-(uint64_t)(ts.tv_nsec+999999)/1000000)/1000?
			UINT64_MAX:(uint64_t)ts.tv_sec*1000+
			(uint64_t)(ts.tv_nsec+999999)/1000000;
	}
	if(sig_ptr){
		if(mm_copy_from_user(mm,&sig,sig_ptr,sizeof(sig)))return -EFAULT;
		if((r=poll_install_mask(mm,sig.mask,sig.size,&saved,&changed))!=0)
			return -r;
		have_sig=true;
	}
	if(nfds&&!(fds=zalloc(nfds*sizeof(*fds)))){
		if(have_sig)poll_restore_mask(saved,changed,false);
		return -ENOMEM;
	}
	for(nfds_t i=0;i<nfds;i++){
		fds[i].fd=-1;
		if(select_isset(i,&in_read))fds[i].fd=(int)i,fds[i].events|=POLLIN;
		if(select_isset(i,&in_write))fds[i].fd=(int)i,fds[i].events|=POLLOUT;
		if(select_isset(i,&in_except))fds[i].fd=(int)i,fds[i].events|=POLLPRI;
	}
	r=poll_run(fds,nfds,&timeout);
	if(r>=0)for(nfds_t i=0;i<nfds;i++)
		if(fds[i].fd>=0&&(fds[i].revents&POLLNVAL))r=-EBADF;
	if(have_sig)poll_restore_mask(saved,changed,r==-EINTR);
	if(r<0){free(fds);return r;}
	memzero(&out_read,sizeof(out_read));
	memzero(&out_write,sizeof(out_write));
	memzero(&out_except,sizeof(out_except));
	for(nfds_t i=0;i<nfds;i++){
		if(fds[i].revents&(POLLIN|POLLHUP|POLLERR|POLLNVAL))
			select_set(i,&out_read);
		if(fds[i].revents&(POLLOUT|POLLERR))
			select_set(i,&out_write);
		if(fds[i].revents&POLLPRI)select_set(i,&out_except);
	}
	free(fds);
	if(readfds&&mm_copy_to_user(mm,readfds,&out_read,bytes))return -EFAULT;
	if(writefds&&mm_copy_to_user(mm,writefds,&out_write,bytes))return -EFAULT;
	if(exceptfds&&mm_copy_to_user(mm,exceptfds,&out_except,bytes))return -EFAULT;
	return r;
}

REGISTER_SYSCALL(ppoll,SYS_ppoll,"ppoll",sys_ppoll);
REGISTER_SYSCALL(pselect6,SYS_pselect6,"pselect6",sys_pselect6);
REGISTER_SYSCALL(pselect6_time64,SYS_pselect6_time64,"pselect6_time64",sys_pselect6);
REGISTER_SYSCALL(ppoll_time64,SYS_ppoll_time64,"ppoll_time64",sys_ppoll);
REGISTER_SYSCALL_INTERNAL(
	ppoll_time32_compat,SYS_compat_ppoll_time32,
	"ppoll_time32",sys_ppoll_time32
);
REGISTER_SYSCALL_INTERNAL(poll_compat,SYS_compat_poll,"poll",sys_poll_compat);
