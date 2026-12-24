/*
 * Linux-compatible non-PI futex operations.
 *
 * Futex words stay in userspace. The kernel only provides the atomic
 * compare-and-sleep and address-keyed wake operations required by pthread
 * mutexes, condition variables, and CLONE_CHILD_CLEARTID joins.
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<errno.h>
#include<list.h>
#include"task.h"
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/restart.h>
#include<kernel/task/syscall.h>
#include<kernel/mm/vma.h>
#include<kernel/time/timer.h>
#include<kernel/fs/inode.h>
#include<kernel/ns/time.h>
#include"syscall_time/syscall-time-private.h"

#define FUTEX_WAIT         0
#define FUTEX_WAKE         1
#define FUTEX_WAIT_BITSET  9
#define FUTEX_WAKE_BITSET  10
#define FUTEX_PRIVATE_FLAG 128
#define FUTEX_CLOCK_REALTIME 256
#define FUTEX_CMD_MASK     0x7f
#define FUTEX_BUCKETS      64

typedef struct futex_bucket futex_bucket;
typedef struct futex_key futex_key;
typedef struct futex_waiter futex_waiter;

struct futex_bucket{
	spinlock lock;
	list*waiters;
};

struct futex_key{
	filesystem*fs;
	uint64_t object;
	off_t offset;
	mm_struct*mm;
	uintn_t addr;
	bool shared;
};

struct futex_waiter{
	list node;
	futex_key key;
	wait_queue wait;
	uint32_t bitset;
	bool linked;
	bool woken;
};

static futex_bucket futex_table[FUTEX_BUCKETS];

static futex_bucket*futex_bucket_for(const futex_key*key){
	uintptr_t hash;
	if(key->shared)hash=(uintptr_t)key->fs^(uintptr_t)key->object^
		(uintptr_t)key->offset;
	else hash=((uintptr_t)key->mm>>4)^(key->addr>>2)^(key->addr>>11);
	return &futex_table[hash&(FUTEX_BUCKETS-1)];
}

static void futex_key_for_locked(
	mm_struct*mm,uintn_t addr,uintn_t op,futex_key*key
){
	vm_area*area;
	memzero(key,sizeof(*key));
	key->mm=mm;
	key->addr=addr;
	if(op&FUTEX_PRIVATE_FLAG)return;
	area=mm_find_area_locked(mm,addr);
	if(area&&(area->flags&VM_SHARED)&&area->backing){
		file*backing=area->backing;
		while(backing->alias_of)backing=backing->alias_of;
		/* An inode number is only unique within one filesystem. */
		uint64_t ino=file_inode_number(backing);
		if(backing->f_inode||ino){
			key->shared=true;
			key->fs=backing->fs;
			key->object=ino;
			key->offset=area->offset+(off_t)(addr-area->start);
		}
	}
}

static void futex_key_for(mm_struct*mm,uintn_t addr,uintn_t op,futex_key*key){
	spinlock_lock(&mm->lock);
	futex_key_for_locked(mm,addr,op,key);
	spinlock_unlock(&mm->lock);
}

static bool futex_key_equal(const futex_key*a,const futex_key*b){
	if(a->shared!=b->shared)return false;
	if(a->shared)return a->fs==b->fs&&a->object==b->object&&
		a->offset==b->offset;
	return a->mm==b->mm&&a->addr==b->addr;
}

// when the wait is to end, by timer_read_milliseconds()
static int futex_deadline(mm_struct*mm,uintn_t ptr,uintn_t op,uint64_t*out){
	uint64_t ms;
	struct user_timespec{
		intn_t tv_sec;
		intn_t tv_nsec;
	}ts;
	if(unlikely(!mm||!ptr||!out))RET(EINVAL);
	if(unlikely(mm_copy_from_user(mm,&ts,ptr,sizeof(ts))!=0))RET(EFAULT);
	if(unlikely(ts.tv_sec<0||ts.tv_nsec<0||ts.tv_nsec>=1000000000L))
		RET(EINVAL);
	if((op&FUTEX_CMD_MASK)==FUTEX_WAIT_BITSET){
		clockid_t clock=op&FUTEX_CLOCK_REALTIME?CLOCK_REALTIME:CLOCK_MONOTONIC;
		timespec now;
		int r;
		if(clock==CLOCK_REALTIME){
			if((r=syscall_time_read(&now)))return r;
		}else if(!timer_read_timespec(&now))RET(ENODEV);
		if((r=time_namespace_apply(clock,&now)))return r;
		if(now.tv_sec>ts.tv_sec||(now.tv_sec==ts.tv_sec&&now.tv_nsec>=ts.tv_nsec)){
			*out=timer_read_milliseconds();
			return 0;
		}
		ts.tv_sec-=now.tv_sec;
		if(ts.tv_nsec<now.tv_nsec){
			ts.tv_sec--;
			ts.tv_nsec+=1000000000;
		}
		ts.tv_nsec-=now.tv_nsec;
	}
	ms=timer_timespec_ms(ts.tv_sec,ts.tv_nsec);
	*out=timer_deadline(timer_read_milliseconds(),ms?:1);
	return 0;
}

// a wait made again reads its time again too, which is right for a point in time but not for how long to wait
static int futex_interrupted(uintn_t op,uintn_t timeout,uint64_t deadline){
	if(!timeout)return syscall_restart_mark(SYSCALL_RESTART_SYS);
	if((op&FUTEX_CMD_MASK)==FUTEX_WAIT_BITSET)return syscall_restart_mark(SYSCALL_RESTART_NOHAND);
	return syscall_restart_mark_deadline(deadline);
}

static int futex_wait_word(
	mm_struct*mm,uintn_t addr,int32_t expected,uintn_t timeout,uintn_t op,uint32_t bitset
){
	int r;
	int32_t observed;
	uint64_t deadline=0,now;
	wait_queue*queues[1];
	wait_queue_entry entry[1];
	futex_bucket*b;
	futex_key key,current;
#ifdef CONFIG_SCHED_SELFTEST
	bool tested_prefault=false;
#endif
	futex_waiter waiter={
		.node={NULL,NULL},
		.wait=wait_queue_initiator("futex"),
		.bitset=bitset,
	};
	if(!bitset)return -EINVAL;
	if(timeout&&!syscall_restart_resume(&deadline)&&unlikely((r=futex_deadline(mm,timeout,op,&deadline))!=0))
		return -r;
	if(unlikely(!addr||(addr&3)))return -EINVAL;
	for(;;){
		futex_key_for(mm,addr,op,&key);
		b=futex_bucket_for(&key);
		spinlock_lock(&b->lock);
		spinlock_lock(&mm->lock);
		futex_key_for_locked(mm,addr,op,&current);
		if(unlikely(!futex_key_equal(&key,&current))){
			spinlock_unlock(&mm->lock);
			spinlock_unlock(&b->lock);
			continue;
		}
		r=mm_copy_from_user_nofault_locked(mm,&observed,addr,sizeof(observed));
		spinlock_unlock(&mm->lock);
		if(unlikely(r==EAGAIN)){
			spinlock_unlock(&b->lock);
			if(unlikely(mm_populate_user(mm,addr)))return -EFAULT;
#ifdef CONFIG_SCHED_SELFTEST
			if(!tested_prefault&&mm->futex_test_prefault){
				tested_prefault=true;
				mm->futex_test_prefault(mm,addr,mm->futex_test_data);
			}
#endif
			continue;
		}
		if(unlikely(r!=0)){
			spinlock_unlock(&b->lock);
			return -r;
		}
		if(observed!=expected){
			spinlock_unlock(&b->lock);
			return -EAGAIN;
		}
		now=timer_read_milliseconds();
		if(timeout&&now>=deadline){
			spinlock_unlock(&b->lock);
			return -ETIMEDOUT;
		}
		waiter.key=current;
		list_obj_insert(&b->waiters,&waiter.node);
		waiter.linked=true;
		queues[0]=&waiter.wait;
		r=wait_queue_prepare_many(entry,queues,1,timeout?deadline-now:0,timeout!=0);
		if(unlikely(r!=0)){
			list_obj_strip(&b->waiters,&waiter.node);
			waiter.linked=false;
			spinlock_unlock(&b->lock);
			return -(r==EINTR?futex_interrupted(op,timeout,deadline):r);
		}
#ifdef CONFIG_SCHED_SELFTEST
		if(mm->futex_test_prepared)
			mm->futex_test_prepared(mm,mm->futex_test_data);
#endif
		spinlock_unlock(&b->lock);
		r=wait_queue_sleep_prepared();
		spinlock_lock(&b->lock);
		if(waiter.linked){
			list_obj_strip(&b->waiters,&waiter.node);
			waiter.linked=false;
		}
		spinlock_unlock(&b->lock);
		// the one that woke it counted it, whatever came before or after that
		if(waiter.woken)return 0;
		if(timeout&&timer_read_milliseconds()>=deadline)return -ETIMEDOUT;
		if(r!=0)return -(r==EINTR?futex_interrupted(op,timeout,deadline):r);
		// neither woken nor due nor interrupted: the kernel handed over, for one
	}
}

static int futex_wake_word(mm_struct*mm,uintn_t addr,int count,uintn_t op,uint32_t bitset){
	int woken=0;
	list*l;
	futex_bucket*b;
	futex_key key;
	if(unlikely(!mm||!addr||(addr&3)||!bitset))return -EINVAL;
	if(count<=0)return 0;
	futex_key_for(mm,addr,op,&key);
	b=futex_bucket_for(&key);
	spinlock_lock(&b->lock);
	if((l=list_first(b->waiters)))do{
		futex_waiter*w=container_of(l,futex_waiter,node);
		if(!futex_key_equal(&w->key,&key)||w->woken||!(w->bitset&bitset))continue;
		w->woken=true;
		// one a signal or its deadline has made to run already returns as woken too
		(void)wait_queue_wake_one(&w->wait);
		if(++woken>=count)break;
	}while((l=list_next(l)));
	spinlock_unlock(&b->lock);
	return woken;
}

static intn_t sys_futex(
	uintn_t uaddr,uintn_t op,uintn_t val,uintn_t timeout,
	uintn_t uaddr2,uintn_t val3
){
	mm_struct*mm;
	(void)uaddr2;
	if(unlikely(!(mm=task_current()?task_current()->mm:NULL)))return -EFAULT;
	if((op&FUTEX_CLOCK_REALTIME)&&(op&FUTEX_CMD_MASK)!=FUTEX_WAIT_BITSET)return -ENOSYS;
	switch(op&FUTEX_CMD_MASK){
		case FUTEX_WAIT:
			return futex_wait_word(mm,uaddr,(int32_t)val,timeout,op,UINT32_MAX);
		case FUTEX_WAKE:
			return futex_wake_word(mm,uaddr,(int)val,op,UINT32_MAX);
		case FUTEX_WAIT_BITSET:
			return futex_wait_word(mm,uaddr,(int32_t)val,timeout,op,(uint32_t)val3);
		case FUTEX_WAKE_BITSET:
			return futex_wake_word(mm,uaddr,(int)val,op,(uint32_t)val3);
		default:
			return -ENOSYS;
	}
}

static intn_t sys_set_tid_address(
	uintn_t tidptr,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*t=task_current();
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(unlikely(!t))return -ESRCH;
	t->clear_child_tid=tidptr;
	return t->pid;
}

void futex_task_exit(task*t){
	int32_t zero=0;
	uintn_t addr;
	if(unlikely(!t||!t->mm||(addr=t->clear_child_tid)==0))return;
	t->clear_child_tid=0;
	if(mm_copy_to_user(t->mm,addr,&zero,sizeof(zero))!=0)return;
	(void)futex_wake_word(t->mm,addr,1,0,UINT32_MAX);
}

REGISTER_SYSCALL(futex,SYS_futex,"futex",sys_futex);
REGISTER_SYSCALL(set_tid_address,SYS_set_tid_address,"set_tid_address",sys_set_tid_address);
