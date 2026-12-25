/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * timerfd: a timer read as the number of times it expired since the last
 * read. Every clock runs on the monotonic one underneath, a realtime or
 * absolute time being turned into a monotonic deadline when the timer is
 * set; setting the clock afterwards does not move it. A kernel timer wakes
 * readers and pollers when the deadline passes.
 */
#include"event-private.h"
#include<time.h>
#include<kernel/time/timer.h>
#include<kernel/ns/time.h>
#include<kernel/task/ktimer.h>

#define TFD_TIMER_ABSTIME       1
#define TFD_TIMER_CANCEL_ON_SET 2

#define NSEC 1000000000LL
// seconds a timer is set to at most: about 146 years, half what nanoseconds hold
#define TIMERFD_SEC_MAX (INT64_MAX/NSEC/2)

struct user_itimerspec{
	int64_t interval_sec;
	int64_t interval_nsec;
	int64_t value_sec;
	int64_t value_nsec;
};

typedef struct timerfd{
	spinlock lock;
	clockid_t clock;
	// monotonic nanoseconds of the next expiry, 0 while disarmed
	int64_t next;
	int64_t interval;
	uint64_t expired;
	uint64_t clock_generation;
	bool cancel_on_set;
	bool canceled;
	wait_queue wq;
	ktimer timer;
}timerfd;

static spinlock timerfd_clock_lock=spinlock_initiator;
static wait_queue timerfd_clock_wait=wait_queue_initiator("timerfd-clock");
static uint64_t timerfd_clock_generation=1;

void timerfd_clock_was_set(void){
	spinlock_lock(&timerfd_clock_lock);
	(void)__atomic_fetch_add(&timerfd_clock_generation,1,__ATOMIC_ACQ_REL);
	wait_queue_wake_all(&timerfd_clock_wait);
	spinlock_unlock(&timerfd_clock_lock);
}

#ifdef CONFIG_SELFTEST
uint64_t timerfd_test_clock_generation(void){
	return __atomic_load_n(&timerfd_clock_generation,__ATOMIC_ACQUIRE);
}
#endif

static int64_t mono_ns(void){
	timespec now;
	if(kernel_clock_gettime(CLOCK_MONOTONIC,&now))return (int64_t)timer_read_milliseconds()*1000000;
	return (int64_t)now.tv_sec*NSEC+now.tv_nsec;
}

static int64_t clock_ns(clockid_t clock){
	timespec now;
	if(clock==CLOCK_REALTIME||clock==CLOCK_REALTIME_ALARM){
		if(kernel_clock_gettime(CLOCK_REALTIME,&now))return 0;
	}else{
		if(!timer_read_timespec(&now)||
			time_namespace_apply(clock,&now))return 0;
	}
	return (int64_t)now.tv_sec*NSEC+now.tv_nsec;
}

// count what has passed, tf->lock held: true when the timer has expired
static bool settle_locked(timerfd*tf,int64_t now){
	uint64_t generation=__atomic_load_n(&timerfd_clock_generation,
		__ATOMIC_ACQUIRE);
	if(tf->cancel_on_set&&tf->clock_generation!=generation){
		tf->clock_generation=generation;
		tf->canceled=true;
		tf->expired=0;
		if(!tf->next&&tf->interval)tf->next=now+tf->interval;
		return true;
	}
	if(tf->canceled)return true;
	if(!tf->next||now<tf->next)return tf->expired!=0;
	if(tf->interval){
		uint64_t n=(uint64_t)((now-tf->next)/tf->interval)+1;
		tf->expired+=n;
		tf->next+=(int64_t)n*tf->interval;
	}else{
		tf->expired++;
		tf->next=0;
	}
	return true;
}

// the kernel timer for the next expiry, tf->lock held
static void arm_locked(timerfd*tf){
	if(!tf->next)return;
	ktimer_arm(&tf->timer,(uint64_t)((tf->next+999999)/1000000));
}

static void timerfd_fire(ktimer*timer){
	timerfd*tf=container_of(timer,timerfd,timer);
	spinlock_lock(&tf->lock);
	(void)settle_locked(tf,mono_ns());
	spinlock_unlock(&tf->lock);
	wait_queue_wake_all(&tf->wq);
}

static int timerfd_close(file*fo){
	timerfd*tf=fo->private;
	fo->private=NULL;
	if(!tf)return 0;
	ktimer_cancel(&tf->timer);
	free(tf);
	return 0;
}

static int timerfd_read(
	file*fo,void*buff,size_t len,size_t*reads,off_t*pos
){
	timerfd*tf=fo->private;
	uint64_t count=0;
	int64_t now;
	int r=0;
	(void)pos;
	if(len<sizeof(count))return EINVAL;
	for(;;){
		spinlock_lock(&tf->lock);
		if(settle_locked(tf,now=mono_ns())){
			if(tf->canceled){
				tf->canceled=false;
				tf->expired=0;
				arm_locked(tf);
				spinlock_unlock(&tf->lock);
				return ECANCELED;
			}
			count=tf->expired;
			tf->expired=0;
			// a periodic timer runs on: the next expiry has to wake pollers too
			arm_locked(tf);
			spinlock_unlock(&tf->lock);
			break;
		}
		// from the same now it was settled at, and a wait of a millisecond at least
		int64_t left=tf->next?tf->next-now:0;
		uint64_t ms=(uint64_t)((left>0?left:0)+999999)/1000000;
		if(has_bit(fo->flags,FILE_NONBLOCK)){
			spinlock_unlock(&tf->lock);
			return EAGAIN;
		}
		bool timed=tf->next!=0;
		bool cancel=tf->cancel_on_set;
		spinlock_unlock(&tf->lock);
		wait_queue*queues[2]={&tf->wq,&timerfd_clock_wait};
		wait_queue_entry entries[2];
		r=wait_queue_prepare_many(entries,queues,cancel?2:1,
			ms?ms:1,timed);
		if(r)break;
		spinlock_lock(&tf->lock);
		bool ready=settle_locked(tf,mono_ns());
		spinlock_unlock(&tf->lock);
		if(ready){
			wait_queue_cancel_prepared();
			continue;
		}
		r=wait_queue_sleep_prepared();
		if(r)break;
	}
	if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(r)return r;
	memcpy(buff,&count,sizeof(count));
	*reads=sizeof(count);
	return 0;
}

static uint32_t timerfd_poll(file*fo,poll_table*table){
	timerfd*tf=fo->private;
	uint32_t mask=0;
	poll_wait_key(fo,&tf->wq,table,POLLIN|POLLRDNORM);
	poll_wait_key(fo,&timerfd_clock_wait,table,POLLIN|POLLRDNORM);
	spinlock_lock(&tf->lock);
	if(settle_locked(tf,mono_ns()))mask|=POLLIN|POLLRDNORM;
	spinlock_unlock(&tf->lock);
	return mask;
}

static const file_operations timerfd_ops={
	.close=timerfd_close,
	.read=timerfd_read,
	.poll=timerfd_poll,
};

static bool valid_clock(clockid_t clock){
	return clock==CLOCK_REALTIME||clock==CLOCK_MONOTONIC||clock==CLOCK_BOOTTIME||
		clock==CLOCK_REALTIME_ALARM||clock==CLOCK_BOOTTIME_ALARM;
}

static intn_t sys_timerfd_create(uintn_t clock,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	timerfd*tf;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!valid_clock((clockid_t)clock))return -EINVAL;
	if(flags&~(uintn_t)(O_NONBLOCK|O_CLOEXEC))return -EINVAL;
	if(!(tf=zalloc(sizeof(*tf))))return -ENOMEM;
	tf->lock=(spinlock)spinlock_initiator;
	tf->clock=(clockid_t)clock;
	tf->wq=wait_queue_initiator("timerfd");
	tf->timer=ktimer_initiator(timerfd_fire);
	return event_publish(&timerfd_ops,tf,"anon_inode:[timerfd]",flags);
}

static timerfd*timerfd_get(intn_t fd,file**fo){
	if(!(*fo=fd_get((int)fd)))return NULL;
	if((*fo)->ops!=&timerfd_ops||!(*fo)->private){
		file_unref(*fo);
		return NULL;
	}
	return (*fo)->private;
}

// what is left and the interval, tf->lock held
static void current_locked(timerfd*tf,struct user_itimerspec*out){
	int64_t left=0;
	memzero(out,sizeof(*out));
	if(tf->next&&(left=tf->next-mono_ns())<1)left=1;
	out->value_sec=left/NSEC;
	out->value_nsec=left%NSEC;
	out->interval_sec=tf->interval/NSEC;
	out->interval_nsec=tf->interval%NSEC;
}

static intn_t sys_timerfd_settime(uintn_t fd,uintn_t flags,uintn_t new_value,uintn_t old_value,uintn_t a4,uintn_t a5){
	struct user_itimerspec in,out;
	mm_struct*mm=event_mm();
	int64_t value,now;
	timerfd*tf;
	file*fo;
	(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(flags&~(uintn_t)(TFD_TIMER_ABSTIME|TFD_TIMER_CANCEL_ON_SET))return -EINVAL;
	if(mm_copy_from_user(mm,&in,new_value,sizeof(in)))return -EFAULT;
	if(in.value_sec<0||in.value_nsec<0||in.value_nsec>=NSEC||in.interval_sec<0||in.interval_nsec<0||in.interval_nsec>=NSEC)return -EINVAL;
	// as good as never, and far enough from overflowing however it is added to
	if(in.value_sec>TIMERFD_SEC_MAX)in.value_sec=TIMERFD_SEC_MAX;
	if(in.interval_sec>TIMERFD_SEC_MAX)in.interval_sec=TIMERFD_SEC_MAX;
	if(!(tf=timerfd_get((intn_t)fd,&fo)))return -EBADF;
	value=in.value_sec*NSEC+in.value_nsec;
	spinlock_lock(&tf->lock);
	current_locked(tf,&out);
	tf->expired=0;
	tf->interval=in.interval_sec*NSEC+in.interval_nsec;
	bool absolute=(flags&TFD_TIMER_ABSTIME)!=0;
	bool realtime=tf->clock==CLOCK_REALTIME||tf->clock==CLOCK_REALTIME_ALARM;
	bool cancel=(flags&TFD_TIMER_CANCEL_ON_SET)&&absolute&&realtime;
	now=mono_ns();
	tf->canceled=false;
	tf->cancel_on_set=value!=0&&cancel;
	if(value&&cancel)
		tf->clock_generation=__atomic_load_n(&timerfd_clock_generation,
			__ATOMIC_ACQUIRE);
	if(!value)tf->next=0;
	// an absolute time on the timer's own clock, as a monotonic deadline from now
	else if(absolute){
		int64_t left=value-clock_ns(tf->clock);
		tf->next=now+(left>0?left:0);
	}else tf->next=now+value;
	/*
	 * Disarmed under the lock, without waiting for a fire already running,
	 * which finds nothing due: taken off after unlocking, as tf->next read
	 * then may be another thread's, it would take off a timer just armed.
	 */
	if(tf->next)arm_locked(tf);
	else (void)ktimer_disarm(&tf->timer);
	spinlock_unlock(&tf->lock);
	wait_queue_wake_all(&tf->wq);
	file_unref(fo);
	if(old_value&&mm_copy_to_user(mm,old_value,&out,sizeof(out)))return -EFAULT;
	return 0;
}

static intn_t sys_timerfd_gettime(uintn_t fd,uintn_t value,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	struct user_itimerspec out;
	mm_struct*mm=event_mm();
	timerfd*tf;
	file*fo;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!(tf=timerfd_get((intn_t)fd,&fo)))return -EBADF;
	spinlock_lock(&tf->lock);
	(void)settle_locked(tf,mono_ns());
	current_locked(tf,&out);
	spinlock_unlock(&tf->lock);
	file_unref(fo);
	return mm_copy_to_user(mm,value,&out,sizeof(out))?-EFAULT:0;
}

REGISTER_SYSCALL(timerfd_create,SYS_timerfd_create,"timerfd_create",sys_timerfd_create);
REGISTER_SYSCALL(timerfd_settime,SYS_timerfd_settime,"timerfd_settime",sys_timerfd_settime);
REGISTER_SYSCALL(timerfd_gettime,SYS_timerfd_gettime,"timerfd_gettime",sys_timerfd_gettime);
// 32 bit callers have these with the same 64 bit times
REGISTER_SYSCALL(timerfd_settime64,SYS_timerfd_settime64,"timerfd_settime64",sys_timerfd_settime);
REGISTER_SYSCALL(timerfd_gettime64,SYS_timerfd_gettime64,"timerfd_gettime64",sys_timerfd_gettime);
