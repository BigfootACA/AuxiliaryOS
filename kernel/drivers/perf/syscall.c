/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Task-scoped perf_event_open file descriptors.
 */

#define TAG "perf"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#undef TAG
#include"../../task/task.h"
#undef TAG
#define TAG "perf"
#include<linux/perf_event.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/fd.h>
#include<kernel/fs/filesystem.h>
#include<kernel/perf/perf.h>
#include<kernel/task/syscall.h>
#include<kernel/mm/vma.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/context.h>
#include<kernel/time/timer.h>
#include<kernel/ns/capable.h>

/* Samples an event keeps until they are read; past this, new ones are dropped and counted. */
#define PERF_SAMPLE_CAPACITY 16384U
/* Samples one read hands out at most, to keep interrupts off only briefly. */
#define PERF_SAMPLE_READ_MAX 256U

struct perf_task_event{
	perf_event event;
	spinlock lock;
	task*target;
	struct perf_task_event*next;
	volatile unsigned refs;
	bool attached;
	bool enabled;
	bool closed;
	int error;
	/* A sampling event's ring, filled from the PMU interrupt; NULL for a counting one. */
	struct perf_sample*samples;
	spinlock sample_lock;
	size_t sample_first;
	size_t sample_count;
	uint32_t samples_lost;
};

static void perf_task_event_get(perf_task_event*pte){
	__atomic_add_fetch(&pte->refs,1,__ATOMIC_RELAXED);
}

static void perf_task_event_put(perf_task_event*pte){
	task*t;
	if(!pte||__atomic_sub_fetch(&pte->refs,1,__ATOMIC_ACQ_REL)!=0)return;
	spinlock_lock(&pte->lock);
	t=pte->target;
	pte->target=NULL;
	spinlock_unlock(&pte->lock);
	task_put(t);
	free(pte->samples);
	free(pte);
}

/*
 * The PMU interrupt of a sampling event: where its task was when the period
 * ran out. The interrupted frame says so exactly, kernel or user; without one
 * the task's last entry from user space stands in for it. So it does for one who
 * may not see the kernel: the interrupt can come late, once the task is inside.
 */
static void perf_task_sample(perf_event*event,void*arg){
	perf_task_event*pte=arg;
	task*t=task_current();
	cpu*current=cpu_get_current();
	cpu_context*frame=current?current->irq_frame:NULL;
	struct perf_sample sample={0};
	timespec now;
	uintn_t flags;
	if(!pte||!t||t!=__atomic_load_n(&pte->target,__ATOMIC_RELAXED))return;
	#if defined(__aarch64__)
	if(frame&&(frame->arm64.spsr&0xfU)&&(event->attr.flags&PERF_ATTR_EXCLUDE_KERNEL))frame=NULL;
	if(frame){
		sample.ip=frame->arm64.elr;
		/* SPSR.M[3:0] is 0 for EL0t: anything else broke into the kernel. */
		if(frame->arm64.spsr&0xfU)sample.flags|=PERF_SAMPLE_KERNEL;
	}else if(t->user_frame)sample.ip=t->user_frame->arm64.elr;
	if(t->user_frame)sample.caller=t->user_frame->arm64.lr;
	#else
	(void)event,(void)frame;
	#endif
	if(timer_read_timespec(&now))sample.time=(uint64_t)now.tv_sec*1000000000ULL+(uint64_t)now.tv_nsec;
	sample.pid=(uint32_t)t->tgid;
	sample.tid=(uint32_t)t->pid;
	flags=spinlock_lock_irqsave(&pte->sample_lock);
	if(pte->sample_count<PERF_SAMPLE_CAPACITY){
		sample.lost=pte->samples_lost;
		pte->samples_lost=0;
		pte->samples[(pte->sample_first+pte->sample_count++)%PERF_SAMPLE_CAPACITY]=sample;
	}else pte->samples_lost++;
	spinlock_unlock_irqrestore(&pte->sample_lock,flags);
}

/* The samples gathered so far, oldest first, as many as fit. */
static int perf_file_read_samples(perf_task_event*pte,void*buf,size_t len,size_t*done){
	size_t want=len/sizeof(struct perf_sample),count;
	uintn_t flags;
	if(!want)RET(EINVAL);
	if(want>PERF_SAMPLE_READ_MAX)want=PERF_SAMPLE_READ_MAX;
	flags=spinlock_lock_irqsave(&pte->sample_lock);
	for(count=0;count<want&&pte->sample_count;count++){
		((struct perf_sample*)buf)[count]=pte->samples[pte->sample_first];
		pte->sample_first=(pte->sample_first+1U)%PERF_SAMPLE_CAPACITY;
		pte->sample_count--;
	}
	spinlock_unlock_irqrestore(&pte->sample_lock,flags);
	if(done)*done=count*sizeof(struct perf_sample);
	return 0;
}

static task*perf_task_target_get(perf_task_event*pte){
	task*t;
	spinlock_lock(&pte->lock);
	t=task_get(pte->target);
	spinlock_unlock(&pte->lock);
	return t;
}

static void perf_task_target_detach(perf_task_event*pte,task*target){
	bool drop=false;
	spinlock_lock(&pte->lock);
	if(pte->target==target){
		pte->target=NULL;
		drop=true;
	}
	spinlock_unlock(&pte->lock);
	if(drop)task_put(target);
}

static bool perf_task_unlink_locked(task*t,perf_task_event*pte){
	perf_task_event**at;
	if(!pte->attached)return false;
	for(at=&t->perf_events;*at;at=&(*at)->next)if(*at==pte){
		*at=pte->next;
		pte->next=NULL;
		pte->attached=false;
		return true;
	}
	return false;
}

static int perf_task_activate_locked(perf_task_event*pte){
	int r;
	if(pte->closed||!pte->enabled||pte->event.added)return 0;
	if((r=perf_event_activate(&pte->event,0))!=0){
		pte->error=r;
		return r;
	}
	pte->error=0;
	return 0;
}

void perf_task_sched_in(task*t){
	perf_task_event*pte;
	if(!t||!t->perf_events||t->perf_exited)return;
	spinlock_lock(&t->perf_lock);
	for(pte=t->perf_events;pte;pte=pte->next)
		(void)perf_task_activate_locked(pte);
	spinlock_unlock(&t->perf_lock);
}

void perf_task_sched_out(task*t){
	perf_task_event *pte,**at,*dead=NULL,*next;
	if(!t||!t->perf_events)return;
	spinlock_lock(&t->perf_lock);
	for(at=&t->perf_events;(pte=*at);){
		if(pte->event.added)perf_event_del(&pte->event,0);
		if(!pte->closed){
			at=&pte->next;
			continue;
		}
		*at=pte->next;
		pte->attached=false;
		pte->next=dead;
		dead=pte;
	}
	spinlock_unlock(&t->perf_lock);
	for(pte=dead;pte;pte=next){
		next=pte->next;
		pte->next=NULL;
		perf_task_event_put(pte);
	}
}

void perf_task_exit(task*t){
	perf_task_event *pte,*next;
	if(!t)return;
	spinlock_lock(&t->perf_lock);
	if(t->perf_exited){
		spinlock_unlock(&t->perf_lock);
		return;
	}
	t->perf_exited=true;
	pte=t->perf_events;
	t->perf_events=NULL;
	for(perf_task_event*at=pte;at;at=at->next){
		if(at->event.added)perf_event_del(&at->event,0);
		at->attached=false;
	}
	spinlock_unlock(&t->perf_lock);
	for(;pte;pte=next){
		next=pte->next;
		pte->next=NULL;
		/* Break task -> fdtable -> event -> task reference cycles at exit. */
		perf_task_target_detach(pte,t);
		perf_task_event_put(pte);
	}
}

static int perf_file_close(file*fo){
	perf_task_event*pte;
	task*t;
	bool unlinked=false;
	if(!fo||(pte=fo->private)==NULL)return 0;
	fo->private=NULL;
	if(!(t=perf_task_target_get(pte))){
		perf_task_event_put(pte);
		return 0;
	}
	spinlock_lock(&t->perf_lock);
	pte->closed=true;
	pte->enabled=false;
	/* Hardware state can only be touched by the CPU on which it is installed. */
	if(pte->event.added&&task_current()==t)perf_event_del(&pte->event,0);
	if(!pte->event.added)unlinked=perf_task_unlink_locked(t,pte);
	spinlock_unlock(&t->perf_lock);
	if(unlinked)perf_task_event_put(pte);
	task_put(t);
	perf_task_event_put(pte);
	return 0;
}

static int perf_file_read(
	file*fo,void*buf,size_t len,size_t*done,off_t*pos
){
	perf_task_event*pte;
	task*t;
	uint64_t count;
	int error;
	(void)pos;
	if(done)*done=0;
	if(!fo||!(pte=fo->private))RET(EBADF);
	if(pte->samples)return perf_file_read_samples(pte,buf,len,done);
	if(len<sizeof(count))RET(EINVAL);
	if(!(t=perf_task_target_get(pte))){
		count=pte->event.count;
		error=pte->error;
		goto copy;
	}
	spinlock_lock(&t->perf_lock);
	if(pte->event.added&&task_current()==t)
		count=perf_event_read(&pte->event);
	else count=pte->event.count;
	error=pte->error;
	spinlock_unlock(&t->perf_lock);
	task_put(t);
	copy:
	if(error&&count==0)RET(error);
	memcpy(buf,&count,sizeof(count));
	if(done)*done=sizeof(count);
	return 0;
}

static int perf_file_ioctl(
	file*fo,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	perf_task_event*pte;
	task*t;
	int r=0;
	(void)mm;
	if(result)*result=0;
	if(!fo||!(pte=fo->private))RET(EBADF);
	if(value!=0)RET(EINVAL);
	if(!(t=perf_task_target_get(pte)))RET(ESRCH);
	spinlock_lock(&t->perf_lock);
	if(t->perf_exited){
		r=ESRCH;
		goto done;
	}
	switch(action){
		case PERF_EVENT_IOC_ENABLE:
			pte->enabled=true;
			if(task_current()==t)r=perf_task_activate_locked(pte);
			break;
		case PERF_EVENT_IOC_DISABLE:
			/* The event can only be removed by the CPU that installed it. */
			if (pte->event.added && task_current() != t) {
				r = EBUSY;
				break;
			}
			pte->enabled=false;
			if(pte->event.added&&task_current()==t)
				r=perf_event_del(&pte->event,0);
			break;
		case PERF_EVENT_IOC_RESET:
			if(pte->event.added&&task_current()!=t)r=EBUSY;
			else r=perf_event_reset(&pte->event);
			if(r==0)pte->error=0;
			break;
		default:r=ENOTTY;break;
	}
	done:
	spinlock_unlock(&t->perf_lock);
	task_put(t);
	return r;
}

static const file_operations perf_file_ops={
	.close=perf_file_close,
	.read=perf_file_read,
	.ioctl=perf_file_ioctl,
};

static int perf_copy_attr(mm_struct*mm,uintn_t address,struct perf_event_attr*out){
	struct{
		uint32_t type;
		uint32_t size;
	}head;
	size_t size;
	if(!address||mm_copy_from_user(mm,&head,address,sizeof(head))!=0)RET(EFAULT);
	/* Linux treats a zero size as the original 64-byte ABI. */
	size=head.size?:PERF_ATTR_SIZE_VER0;
	if(size<PERF_ATTR_SIZE_VER0)RET(EINVAL);
	if(size>sizeof(*out))RET(E2BIG);
	memzero(out,sizeof(*out));
	if(mm_copy_from_user(mm,out,address,size)!=0)RET(EFAULT);
	out->size=(uint32_t)size;
	return 0;
}

static intn_t sys_perf_event_open(
	uintn_t attr_address,uintn_t pid_value,uintn_t cpu_value,
	uintn_t group_value,uintn_t flags,uintn_t unused
){
	struct perf_event_attr attr;
	perf_task_event*pte=NULL;
	file*fo=NULL;
	task*target=NULL;
	mm_struct*mm;
	intn_t pid=(intn_t)pid_value,cpu=(intn_t)cpu_value;
	intn_t group=(intn_t)group_value;
	int fd,r;
	(void)unused;
	if(!(mm=task_current()?task_current()->mm:NULL))return -EFAULT;
	if((r=perf_copy_attr(mm,attr_address,&attr))!=0)return -r;
	if(cpu!=-1)return -EOPNOTSUPP;
	if(pid<0)return -EOPNOTSUPP;
	if(group!=-1)return -EOPNOTSUPP;
	if(flags&~PERF_FLAG_FD_CLOEXEC)return -EINVAL;
	if (!(attr.flags & PERF_ATTR_EXCLUDE_KERNEL) && !perfmon_capable())
		return -EACCES;
	if(pid==0)target=task_get(task_current());
	else target=task_find_get((pid_t)pid);
	if(!target)return -ESRCH;
	if(!task_ptrace_may_access(target,TASK_PTRACE_REALCREDS)){
		task_put(target);
		return -EACCES;
	}
	if(target->scope!=TASK_USER){
		task_put(target);
		return -EINVAL;
	}
	if(unlikely(!(pte=zalloc(sizeof(*pte))))){
		task_put(target);
		return -ENOMEM;
	}
	pte->refs=1;
	spinlock_init(&pte->lock);
	pte->target=target;
	pte->enabled=(attr.flags&PERF_ATTR_DISABLED)==0;
	if((r=perf_event_init(&pte->event,&attr,NULL))!=0)goto fail;
	if(attr.sample_type){
		spinlock_init(&pte->sample_lock);
		if(unlikely(!(pte->samples=malloc(PERF_SAMPLE_CAPACITY*sizeof(*pte->samples))))){
			r=ENOMEM;
			goto fail;
		}
		perf_event_set_overflow(&pte->event,perf_task_sample,pte);
	}
	/* Keep registration inactive until the scheduler selects this task. */
	pte->event.attr.flags|=PERF_ATTR_DISABLED;
	if(unlikely(!(fo=file_new()))){
		r=ENOMEM;
		goto fail;
	}
	fo->ops=&perf_file_ops;
	fo->private=pte;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR;
	fo->flags=FILE_READ;
	strlcpy(fo->name,"anon_inode:[perf_event]",sizeof(fo->name));
	spinlock_lock(&target->perf_lock);
	if(target->perf_exited){
		spinlock_unlock(&target->perf_lock);
		r=ESRCH;
		goto fail_file;
	}
	perf_task_event_get(pte);
	pte->attached=true;
	pte->next=target->perf_events;
	target->perf_events=pte;
	if(target==task_current())r=perf_task_activate_locked(pte);
	spinlock_unlock(&target->perf_lock);
	if(r!=0)goto fail_file;
	fd=fd_install(fo,0,(flags&PERF_FLAG_FD_CLOEXEC)?FD_CLOEXEC:0);
	if(fd<0){
		r=-fd;
		goto fail_file;
	}
	return fd;

	fail_file:
	file_unref(fo);
	return -r;
	fail:
	perf_task_event_put(pte);
	return -r;
}

REGISTER_SYSCALL(
	perf_event_open,SYS_perf_event_open,"perf_event_open",sys_perf_event_open
);
