/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * signalfd: the reading task's pending signals in a mask, taken as
 * signalfd_siginfo records instead of running handlers. The signals are
 * meant to be blocked, so they stay pending until read; whoever reads or
 * polls the descriptor sees its own.
 */
#include"event-private.h"
#include"../signal/signal-group.h"
#include<kernel/task/signal.h>

struct signalfd_siginfo{
	uint32_t ssi_signo;
	int32_t ssi_errno;
	int32_t ssi_code;
	uint32_t ssi_pid;
	uint32_t ssi_uid;
	int32_t ssi_fd;
	uint32_t ssi_tid;
	uint32_t ssi_band;
	uint32_t ssi_overrun;
	uint32_t ssi_trapno;
	int32_t ssi_status;
	int32_t ssi_int;
	uint64_t ssi_ptr;
	uint64_t ssi_utime;
	uint64_t ssi_stime;
	uint64_t ssi_addr;
	uint16_t ssi_addr_lsb;
	uint16_t pad2;
	int32_t ssi_syscall;
	uint64_t ssi_call_addr;
	uint32_t ssi_arch;
	uint8_t pad[28];
};
static_assert(sizeof(struct signalfd_siginfo)==128,"signalfd_siginfo is 128 bytes");

typedef struct signalfd{
	// under its own lock: signalfd4 on it may change it while it is read
	spinlock lock;
	uint64_t mask;
}signalfd;

static uint64_t mask_of(signalfd*sfd){
	uint64_t mask;
	spinlock_lock(&sfd->lock);
	mask=sfd->mask;
	spinlock_unlock(&sfd->lock);
	return mask;
}

static int signalfd_close(file*fo){
	free(fo->private);
	fo->private=NULL;
	return 0;
}

// the lowest pending signal in mask, taken off s, s->lock held; 0 for none
static void signalfd_info(
	struct signalfd_siginfo*out,int sig,const struct k_siginfo*info
){
	memzero(out,sizeof(*out));
	out->ssi_signo=(uint32_t)sig;
	out->ssi_errno=info->si_errno;
	out->ssi_code=info->si_code;
	out->ssi_pid=(uint32_t)info->kill.si_pid;
	out->ssi_uid=(uint32_t)info->kill.si_uid;
	if(sig==SIGCHLD&&info->si_code>SI_USER)out->ssi_status=info->child.si_status;
}

static int take_locked(signal_state*s,uint64_t mask,struct signalfd_siginfo*out){
	uint64_t ready=s->pending&mask;
	struct k_siginfo*info;
	int sig;
	if(!ready)return 0;
	sig=__builtin_ctzll(ready)+1;
	info=&s->info[sig-1];
	signalfd_info(out,sig,info);
	s->pending&=~sigmask(sig);
	return sig;
}

// as many as fit in len taken into buff, waiting for one first only with may_block
static int signalfd_take(file*fo,void*buff,size_t len,size_t*reads,bool may_block){
	signalfd*sfd=fo->private;
	struct signalfd_siginfo info;
	task*t=task_current();
	signal_state*s=t?t->signals:NULL;
	size_t done=0;
	int r=0;
	if(len<sizeof(info))return EINVAL;
	if(!s)return EINVAL;
	/*
	 * Looked at with signal_readers_lock held, which a sender takes to wake
	 * readers once its signal is pending: one that comes after the look
	 * wakes the wait it is registered in under the same lock.
	 */
	spinlock_lock(&signal_readers_lock);
	while(done+sizeof(info)<=len){
		uint64_t mask=mask_of(sfd);
		struct k_siginfo kinfo;
		int sig;
		uintn_t irq_flags=spinlock_lock_irqsave(&s->lock);
		sig=take_locked(s,mask,&info);
		spinlock_unlock_irqrestore(&s->lock,irq_flags);
		if(!sig&&(sig=signal_group_take(t->group,mask,0,&kinfo)))
			signalfd_info(&info,sig,&kinfo);
		if(sig){
			memcpy((uint8_t*)buff+done,&info,sizeof(info));
			done+=sizeof(info);
			continue;
		}
		// some taken already is an answer, as is a descriptor that does not wait
		if(done||!may_block)break;
		if(has_bit(fo->flags,FILE_NONBLOCK))r=EAGAIN;
		else r=wait_queue_wait_guarded(&signal_readers,&signal_readers_lock);
		if(r)break;
	}
	spinlock_unlock(&signal_readers_lock);
	if(!done&&r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(!done)return r;
	*reads=done;
	return 0;
}

static int signalfd_read(
	file*fo,void*buff,size_t len,size_t*reads,off_t*pos
){
	(void)pos;
	return signalfd_take(fo,buff,len,reads,true);
}

/*
 * Into the caller's buffer a few at a time, the first wait the only one:
 * read in chunks by the generic path, a chunk that came full would have
 * the next wait for more while those it held were not handed back yet.
 */
static int signalfd_read_user(file*fo,struct mm_struct*mm,uintn_t buff,size_t len,size_t*reads){
	struct signalfd_siginfo info[4];
	size_t done=0;
	int r=0;
	if(len<sizeof(info[0]))return EINVAL;
	while(len-done>=sizeof(info[0])){
		size_t want=MIN(len-done,sizeof(info))/sizeof(info[0])*sizeof(info[0]),got=0;
		if((r=signalfd_take(fo,info,want,&got,!done))||!got)break;
		// taken already: what does not reach the caller is lost, as with a fault in Linux's
		if(mm_copy_to_user(mm,buff+done,info,got)){
			r=EFAULT;
			break;
		}
		done+=got;
		if(got<want)break;
	}
	if(!done)return r;
	*reads=done;
	return 0;
}

static uint32_t signalfd_poll(file*fo,poll_table*table){
	signalfd*sfd=fo->private;
	task*t=task_current();
	signal_state*s=t?t->signals:NULL;
	uint32_t mask=0;
	poll_wait_key(fo,&signal_readers,table,POLLIN|POLLRDNORM);
	if(!s)return 0;
	uint64_t requested=mask_of(sfd);
	uintn_t irq_flags=spinlock_lock_irqsave(&s->lock);
	if(s->pending&requested)mask|=POLLIN|POLLRDNORM;
	spinlock_unlock_irqrestore(&s->lock,irq_flags);
	if(signal_group_pending_mask(t->group,requested,0))mask|=POLLIN|POLLRDNORM;
	return mask;
}

static const file_operations signalfd_ops={
	.close=signalfd_close,
	.read=signalfd_read,
	.read_user=signalfd_read_user,
	.poll=signalfd_poll,
};

static intn_t sys_signalfd4(uintn_t fd,uintn_t umask,uintn_t size,uintn_t flags,uintn_t a4,uintn_t a5){
	mm_struct*mm=event_mm();
	signalfd*sfd;
	uint64_t mask;
	file*fo;
	(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(size!=sizeof(mask)||flags&~(uintn_t)(O_NONBLOCK|O_CLOEXEC))return -EINVAL;
	if(mm_copy_from_user(mm,&mask,umask,sizeof(mask)))return -EFAULT;
	// neither can be taken this way, as they cannot be blocked
	mask&=~(sigmask(SIGKILL)|sigmask(SIGSTOP));
	if((intn_t)fd!=-1){
		if(!(fo=fd_get((int)(intn_t)fd)))return -EBADF;
		if(fo->ops!=&signalfd_ops||!(sfd=fo->private)){
			file_unref(fo);
			return -EINVAL;
		}
		spinlock_lock(&sfd->lock);
		sfd->mask=mask;
		spinlock_unlock(&sfd->lock);
		file_unref(fo);
		// under the lock readers look with, as a sender wakes them
		spinlock_lock(&signal_readers_lock);
		wait_queue_wake_all(&signal_readers);
		spinlock_unlock(&signal_readers_lock);
		return (intn_t)fd;
	}
	if(!(sfd=zalloc(sizeof(*sfd))))return -ENOMEM;
	sfd->lock=(spinlock)spinlock_initiator;
	sfd->mask=mask;
	return event_publish(&signalfd_ops,sfd,"anon_inode:[signalfd]",flags);
}

REGISTER_SYSCALL(signalfd4,SYS_signalfd4,"signalfd4",sys_signalfd4);
