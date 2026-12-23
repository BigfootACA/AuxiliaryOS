/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Linux process, scheduler, timing and event-descriptor calls that have no
 * other home in the kernel. Calls whose framework is absent return the
 * errno Linux uses for an unconfigured or unsupported facility.
 */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<fcntl.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<poll.h>
#include<sys/time.h>
#include<sys/uio.h>
#include<sys/wait.h>
#include<context.h>
#include"../task.h"
#include<kernel/ns/pid.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/task/signal.h>
#include<kernel/task/pidfd.h>
#include<kernel/task/poll.h>
#include<kernel/task/ktimer.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<kernel/security/commoncap.h>
#include<kernel/soc/cpu.h>
#include<kernel/mm/page.h>
#include<kernel/time/timer.h>

#define CLONE_PIDFD 0x00001000UL
#define SCHED_OTHER 0
#define SCHED_FIFO 1
#define SCHED_RR 2
#define SCHED_BATCH 3
#define SCHED_IDLE 5
#define P_ALL 0
#define P_PID 1
#define P_PGID 2
#define P_PIDFD 3
#define WEXITED 4
#define WSTOPPED 2
#define WCONTINUED 8
#define WNOWAIT 0x01000000
#define CLD_EXITED 1
#define CLD_KILLED 2
#define CLD_STOPPED 5
#define ITIMER_REAL 0
#define CLONE_ARGS_SIZE_VER0 64
#define CLONE_ARGS_SIZE_VER2 88
#define CAP_VERSION_1 0x19980330U
#define CAP_VERSION_2 0x20071026U
#define CAP_VERSION_3 0x20080522U
#define CAP_VERSION   CAP_VERSION_3

struct clone_args{
	uint64_t flags;
	uint64_t pidfd;
	uint64_t child_tid;
	uint64_t parent_tid;
	uint64_t exit_signal;
	uint64_t stack;
	uint64_t stack_size;
	uint64_t tls;
	uint64_t set_tid;
	uint64_t set_tid_size;
	uint64_t cgroup;
};

struct cap_header{
	uint32_t version;
	int32_t pid;
};

struct cap_data{
	uint32_t effective;
	uint32_t permitted;
	uint32_t inheritable;
};

struct linux_tms{
	int64_t tms_utime;
	int64_t tms_stime;
	int64_t tms_cutime;
	int64_t tms_cstime;
};

struct linux_sysinfo{
	int64_t uptime;
	uint64_t loads[3];
	uint64_t totalram;
	uint64_t freeram;
	uint64_t sharedram;
	uint64_t bufferram;
	uint64_t totalswap;
	uint64_t freeswap;
	uint16_t procs;
	uint16_t pad;
	uint64_t totalhigh;
	uint64_t freehigh;
	uint32_t mem_unit;
};

static_assert(sizeof(struct linux_sysinfo)==112,"sysinfo ABI size mismatch");

struct kernel_itimerval{
	struct timeval it_interval;
	struct timeval it_value;
};

struct kernel_itimerval32{
	struct { int32_t tv_sec,tv_usec; } it_interval,it_value;
};

struct wait_siginfo{
	int32_t si_signo;
	int32_t si_errno;
	int32_t si_code;
	int32_t pad0;
	int32_t si_pid;
	uint32_t si_uid;
	int32_t si_status;
	uint8_t rest[100];
};

static_assert(sizeof(struct wait_siginfo)==128,"siginfo ABI size mismatch");

static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

static task*target_task(uintn_t pid){
	task*cur=task_current();
	if(!cur)return NULL;
	if(!pid)return cur;
	task*target=task_find_vpid_get(pid);
	if(target==cur)task_put(target);
	return target;
}

static bool policy_supported(int policy){
	return policy==SCHED_OTHER||policy==SCHED_BATCH||policy==SCHED_IDLE;
}

static int sched_target_permission(task*t,bool raise_priority){
	task*cur=task_current();
	if ((t->cap_permitted & ~cur->cap_permitted) && !task_capable(cur, NS_CAP_SYS_NICE))
		return EPERM;
	if(t==cur||(task_app_reaches_current(t)&&(t->uid==cur->euid||t->euid==cur->euid)))
		return raise_priority?
			/* usersns: global; scheduler priority is a host resource. */
			(task_capable(cur,NS_CAP_SYS_NICE)?0:EPERM):0;
	/* usersns: global; scheduler priority is a host resource. */
	return task_capable(cur,NS_CAP_SYS_NICE)?0:EPERM;
}

static int sched_policy_permission(task*t,uint32_t old_policy,uint32_t policy,bool raise_priority){
	task*cur=task_current();
	int error=security_task_setscheduler(t,policy);
	if(error)return error;
	if(policy==SCHED_IDLE)return sched_target_permission(t,false);
	if(old_policy==SCHED_IDLE&&policy!=SCHED_IDLE)
		/* usersns: global; scheduler policy is a host resource. */
		return task_capable(cur,NS_CAP_SYS_NICE)?0:EPERM;
	return sched_target_permission(t,raise_priority);
}

struct sched_attr{
	uint32_t size;
	uint32_t policy;
	uint64_t flags;
	int32_t nice;
	uint32_t priority;
	uint64_t runtime;
	uint64_t deadline;
	uint64_t period;
};

static intn_t sys_sched_getparam(
	uintn_t pid,uintn_t param,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	int value=0;
	mm_struct*mm=current_mm();
	task*t=target_task(pid);
	bool held=!t||t!=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!t)return -ESRCH;
	r=mm_copy_to_user(mm,param,&value,sizeof(value))?EFAULT:0;
	if(held)task_put(t);
	return r?-r:0;
}

static intn_t sys_sched_setparam(
	uintn_t pid,uintn_t param,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	int value;
	mm_struct*mm=current_mm();
	task*t=target_task(pid);
	bool held=!t||t!=task_current();
	int r=0;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!t)return -ESRCH;
	r=sched_target_permission(t,false);
	if(!r&&mm_copy_from_user(mm,&value,param,sizeof(value)))r=EFAULT;
	else if(!r&&value!=0)r=EINVAL;
	if(held)task_put(t);
	return r?-r:0;
}

static intn_t sys_sched_getscheduler(
	uintn_t pid,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*t=target_task(pid);
	bool held=!t||t!=task_current();
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	r=(int)t->sched_policy;
	if(held)task_put(t);
	return r;
}

static intn_t sys_sched_setscheduler(
	uintn_t pid,uintn_t policy,uintn_t param,uintn_t a3,uintn_t a4,uintn_t a5
){
	int value;
	mm_struct*mm=current_mm();
	task*t=target_task(pid);
	bool held=!t||t!=task_current();
	int r=0;
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!t)return -ESRCH;
	r=sched_policy_permission(t,t->sched_policy,policy,false);
	if(!r&&mm_copy_from_user(mm,&value,param,sizeof(value)))r=EFAULT;
	else if(!r&&!policy_supported((int)policy))r=EPERM;
	else if(!r&&value!=0)r=EINVAL;
	else if(!r)t->sched_policy=(uint32_t)policy;
	if(held)task_put(t);
	return r?-r:0;
}

static intn_t sys_sched_setattr(
	uintn_t pid,uintn_t attr,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct sched_attr value;
	mm_struct*mm=current_mm();
	task*t;
	bool held;
	int r=0;
	(void)a3;(void)a4;(void)a5;
	if(flags)return -EINVAL;
	if(!mm)return -EFAULT;
	t=target_task(pid);
	held=!t||t!=task_current();
	if(!t)return -ESRCH;
	if(mm_copy_from_user(mm,&value,attr,sizeof(value))!=0)r=EFAULT;
	else if(!r&&(value.size<48||value.size>sizeof(value)))r=EINVAL;
	else if(!r&&value.flags)r=EOPNOTSUPP;
	else if(!r&&!policy_supported((int)value.policy))r=EPERM;
	else if(!r&&value.policy==SCHED_OTHER&&value.nice<-20) r=EINVAL;
	else if(!r&&value.policy==SCHED_OTHER&&value.nice>19) r=EINVAL;
	else if(!r&&(value.priority||(value.policy!=SCHED_OTHER&&value.nice)))
		r=EINVAL;
	else if(!r&&(value.runtime||value.deadline||value.period))r=EOPNOTSUPP;
	else if(!r){
		int old_nice=0;
		if(task_get_nice(t,&old_nice))r=EIO;
		else r=sched_policy_permission(
			t,t->sched_policy,value.policy,value.nice<old_nice);
	}
	if(!r){
		t->sched_policy=value.policy;
		if(value.policy==SCHED_OTHER)r=task_set_nice(t,value.nice);
	}
	if(held)task_put(t);
	return r?-r:0;
}

static intn_t sys_sched_get_priority_max(
	uintn_t policy,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(policy==SCHED_FIFO||policy==SCHED_RR)return 99;
	if(policy_supported((int)policy))return 0;
	return -EINVAL;
}

static intn_t sys_sched_get_priority_min(
	uintn_t policy,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(policy==SCHED_FIFO||policy==SCHED_RR)return 1;
	if(policy_supported((int)policy))return 0;
	return -EINVAL;
}

static intn_t sys_sched_rr_get_interval(
	uintn_t pid,uintn_t interval,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	timespec value={0,100000000};
	mm_struct*mm=current_mm();
	task*t=target_task(pid);
	bool held=!t||t!=task_current();
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!t)return -ESRCH;
	r=t->sched_policy==SCHED_RR?0:EINVAL;
	if(!r&&mm_copy_to_user(mm,interval,&value,sizeof(value)))r=EFAULT;
	if(held)task_put(t);
	return r?-r:0;
}

static intn_t sys_times(
	uintn_t buf,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct linux_tms out={0};
	mm_struct*mm=current_mm();
	task*t=task_current();
	uint64_t ticks;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!t)return -EFAULT;
	ticks=task_runtime_milliseconds(t)/10;
	out.tms_utime=(int64_t)ticks;
	if(buf&&mm_copy_to_user(mm,buf,&out,sizeof(out)))return -EFAULT;
	return (intn_t)(timer_read_milliseconds()/10);
}

static intn_t sys_sysinfo(
	uintn_t info,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct linux_sysinfo out={0};
	task*tasks[128];
	mm_struct*mm=current_mm();
	size_t count;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!info)return -EFAULT;
	out.uptime=(int64_t)(timer_read_milliseconds()/1000);
	out.totalram=(uint64_t)mm_page_total_count()*PAGE_SIZE;
	out.freeram=(uint64_t)mm_page_free_count()*PAGE_SIZE;
	out.totalhigh=0,out.freehigh=0,out.mem_unit=1;
	count=task_snapshot_get(tasks,ARRAY_SIZE(tasks));
	for(size_t i=0;i<count;i++)task_put(tasks[i]);
	out.procs=(uint16_t)MIN(count,0xffff);
	return mm_copy_to_user(mm,info,&out,sizeof(out))?-EFAULT:0;
}

static intn_t sys_capget(
	uintn_t header,uintn_t data,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct cap_header hdr;
	struct cap_data caps[2]={0};
	mm_struct*mm=current_mm();
	task*t=task_current();
	unsigned int words;
	uint64_t effective=0,permitted=0,inheritable=0;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!t)return -EFAULT;
	if(!header||!data)return -EFAULT;
	if(mm_copy_from_user(mm,&hdr,header,sizeof(hdr)))return -EFAULT;
	switch(hdr.version){
		case CAP_VERSION_1:words=1;break;
		case CAP_VERSION_2:
		case CAP_VERSION_3:words=2;break;
		default:
			hdr.version=CAP_VERSION;
			if(mm_copy_to_user(mm,header,&hdr.version,sizeof(hdr.version)))
				return -EFAULT;
			return -EINVAL;
	}
	if(hdr.pid<0)return -EINVAL;
	if(hdr.pid&&hdr.pid!=(int32_t)t->pid&&hdr.pid!=(int32_t)t->tgid)
		return -ESRCH;
	int error=security_capget(t,&effective,&permitted,&inheritable);
	if(error)return -error;
	caps[0].effective=(uint32_t)effective;
	caps[0].permitted=(uint32_t)permitted;
	caps[0].inheritable=(uint32_t)inheritable;
	caps[1].effective=(uint32_t)(effective>>32);
	caps[1].permitted=(uint32_t)(permitted>>32);
	caps[1].inheritable=(uint32_t)(inheritable>>32);
	if(mm_copy_to_user(mm,data,caps,words*sizeof(caps[0])))return -EFAULT;
	return 0;
}

static intn_t sys_capset(
	uintn_t header,uintn_t data,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct cap_header hdr;
	struct cap_data caps[2]={{0}};
	mm_struct*mm=current_mm();
	task*t=task_current();
	uint64_t effective,permitted,inheritable;
	unsigned int words;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!t)return -EFAULT;
	if(!header||!data)return -EFAULT;
	if(mm_copy_from_user(mm,&hdr,header,sizeof(hdr)))return -EFAULT;
	switch(hdr.version){
		case CAP_VERSION_1:words=1;break;
		case CAP_VERSION_2:
		case CAP_VERSION_3:words=2;break;
		default:
			hdr.version=CAP_VERSION;
			if(mm_copy_to_user(mm,header,&hdr.version,sizeof(hdr.version)))
				return -EFAULT;
			return -EINVAL;
	}
	// a process may only set its own capabilities
	if(hdr.pid&&hdr.pid!=(int32_t)t->pid)
		return -EPERM;
	if(mm_copy_from_user(mm,caps,data,words*sizeof(caps[0])))return -EFAULT;
	effective=((uint64_t)caps[1].effective<<32|caps[0].effective)&NS_CAP_FULL;
	permitted=((uint64_t)caps[1].permitted<<32|caps[0].permitted)&NS_CAP_FULL;
	inheritable=((uint64_t)caps[1].inheritable<<32|
		caps[0].inheritable)&NS_CAP_FULL;
	sched_lock_acquire();
	struct security_cred old=security_cred_read(t),next=old;
	next.permitted=permitted,next.effective=effective,next.inheritable=inheritable;
	int error=security_cred_duplicate(&next,&old);
	if(!error){
		error=security_capset(&next,&old);
		if(!error)security_cred_commit(t,&next);
		else security_cred_abort(&next);
	}
	if(!error)t->generation++;
	sched_lock_release();
	if(error)return -error;
	if((error=mm_revoke_cred_mappings(mm))){
		log_warn("credential mapping revoke failed after capability change: %s",strerror(error));
		signal_send_process(t,SIGKILL,SI_KERNEL,0);
		return -error;
	}
	return 0;
}

static intn_t sys_personality(
	uintn_t persona,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*t=task_current();
	uint32_t old;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	old=t->personality;
	if((uint32_t)persona!=0xffffffffU)t->personality=(uint32_t)persona;
	return (intn_t)old;
}

static void task_itimer_fire(ktimer*timer){
	task*t=container_of(timer,task,itimer);
	uintn_t flags=spinlock_lock_irqsave(&t->itimer_lock);
	if(!t->itimer_armed){
		spinlock_unlock_irqrestore(&t->itimer_lock,flags);
		return;
	}
	if(t->itimer_interval)
		ktimer_arm(timer,timer_deadline(timer_read_milliseconds(),
			t->itimer_interval));
	else{
		t->itimer_armed=false;
		ktimer_disarm(timer);
	}
	spinlock_unlock_irqrestore(&t->itimer_lock,flags);
	(void)signal_send(t,SIGALRM,SI_KERNEL,0);
}

static void fill_itimerval(struct kernel_itimerval*out,task*t){
	uint64_t now=timer_read_milliseconds(),remaining=0;
	uintn_t flags;
	memzero(out,sizeof(*out));
	flags=spinlock_lock_irqsave(&t->itimer_lock);
	if(t->itimer_armed){
		if(t->itimer.due>now)remaining=t->itimer.due-now;
		out->it_value.tv_sec=(time_t)(remaining/1000);
		out->it_value.tv_usec=(suseconds_t)((remaining%1000)*1000);
	}
	out->it_interval.tv_sec=(time_t)(t->itimer_interval/1000);
	out->it_interval.tv_usec=(suseconds_t)((t->itimer_interval%1000)*1000);
	spinlock_unlock_irqrestore(&t->itimer_lock,flags);
}

static intn_t sys_getitimer(
	uintn_t which,uintn_t value,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct kernel_itimerval out;
	mm_struct*mm=current_mm();
	task*t=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!t)return -EFAULT;
	if(which!=ITIMER_REAL||!value)return -EINVAL;
	fill_itimerval(&out,t);
	return mm_copy_to_user(mm,value,&out,sizeof(out))?-EFAULT:0;
}

static intn_t setitimer_common(uintn_t which,uintn_t value,uintn_t old,bool compat){
	struct kernel_itimerval in,previous;
	struct kernel_itimerval32 in32;
	mm_struct*mm=current_mm();
	task*t=task_current();
	uint64_t ms,interval;
	uintn_t flags;
	if(!mm||!t)return -EFAULT;
	if(which!=ITIMER_REAL||!value)return -EINVAL;
	if(compat){
		if(mm_copy_from_user(mm,&in32,value,sizeof(in32)))return -EFAULT;
		in.it_interval.tv_sec=in32.it_interval.tv_sec;
		in.it_interval.tv_usec=in32.it_interval.tv_usec;
		in.it_value.tv_sec=in32.it_value.tv_sec;
		in.it_value.tv_usec=in32.it_value.tv_usec;
	}else if(mm_copy_from_user(mm,&in,value,sizeof(in)))return -EFAULT;
	if(in.it_value.tv_sec<0||in.it_interval.tv_sec<0||
		in.it_value.tv_usec<0||in.it_value.tv_usec>=1000000||
		in.it_interval.tv_usec<0||in.it_interval.tv_usec>=1000000)
		return -EINVAL;
	fill_itimerval(&previous,t);
	ms=timer_timeval_ms(in.it_value.tv_sec,in.it_value.tv_usec);
	interval=timer_timeval_ms(in.it_interval.tv_sec,in.it_interval.tv_usec);
	flags=spinlock_lock_irqsave(&t->itimer_lock);
	t->itimer_interval=interval;
	if(!ms){
		t->itimer_armed=false;
		ktimer_disarm(&t->itimer);
	}else{
		t->itimer.fn=task_itimer_fire;
		t->itimer_armed=true;
		ktimer_arm(&t->itimer,timer_deadline(timer_read_milliseconds(),ms));
	}
	spinlock_unlock_irqrestore(&t->itimer_lock,flags);
	if(old&&compat){
		in32.it_interval.tv_sec=(int32_t)previous.it_interval.tv_sec;
		in32.it_interval.tv_usec=(int32_t)previous.it_interval.tv_usec;
		in32.it_value.tv_sec=(int32_t)previous.it_value.tv_sec;
		in32.it_value.tv_usec=(int32_t)previous.it_value.tv_usec;
		if(mm_copy_to_user(mm,old,&in32,sizeof(in32)))return -EFAULT;
	}else if(old&&mm_copy_to_user(mm,old,&previous,sizeof(previous)))return -EFAULT;
	return 0;
}

static intn_t sys_setitimer(
	uintn_t which,uintn_t value,uintn_t old,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a3;(void)a4;(void)a5;
	return setitimer_common(which,value,old,false);
}

static intn_t sys_compat_setitimer32(
	uintn_t which,uintn_t value,uintn_t old,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a3;(void)a4;(void)a5;
	return setitimer_common(which,value,old,true);
}

static intn_t sys_pidfd_open(
	uintn_t pid,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*t;
	int fd,r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((intn_t)pid<=0||flags)return -EINVAL;
	if(!(t=task_find_vpid_get(pid)))return -ESRCH;
	if((r=pidfd_create(t,&fd))!=0)return -r;
	return fd;
}

static intn_t sys_pidfd_send_signal(
	uintn_t fd,uintn_t sig,uintn_t info,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	file*fo;
	task*t;
	int r;
	(void)info;(void)a4;(void)a5;
	if(sig>=NSIG||flags)return -EINVAL;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(!pidfd_is_file(fo)){file_unref(fo);return -EINVAL;}
	if(!(t=pidfd_get_task(fo))){file_unref(fo);return -ESRCH;}
	if(t->state==TASK_DEAD){
		task_put(t);
		file_unref(fo);
		return -ESRCH;
	}
	if((r=signal_check_permission(task_current(),t,(int)sig))){ }
	else if(sig==0)r=0;
	/* To the process, as kill: a thread which blocks it must not keep it. */
	else r=signal_send_process(t,(int)sig,SI_USER,0);
	task_put(t);
	file_unref(fo);
	return r?-r:0;
}

static intn_t sys_pidfd_getfd(
	uintn_t fd,uintn_t target,uintn_t flags,uintn_t a3,uintn_t a4,uintn_t a5
){
	file*fo;
	(void)target;(void)a3;(void)a4;(void)a5;
	if(flags)return -EINVAL;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(!pidfd_is_file(fo)){file_unref(fo);return -EINVAL;}
	file_unref(fo);
	/* No ptrace/credential relationship is available to authorize this. */
	return -EPERM;
}

static intn_t sys_waitid(
	uintn_t idtype,uintn_t id,uintn_t infop,uintn_t options,
	uintn_t rusage,uintn_t a5
){
	struct k_siginfo info;
	mm_struct*mm=current_mm();
	intn_t r;
	(void)rusage;(void)a5;
	options=(uint32_t)options;
	if(options&~((uintn_t)(WNOHANG|WEXITED|WSTOPPED|WCONTINUED|WNOWAIT|
		__WNOTHREAD|__WALL|__WCLONE)))
		return -EINVAL;
	if(!(options&(WEXITED|WSTOPPED|WCONTINUED)))return -EINVAL;
	if(idtype>P_PIDFD)return -EINVAL;
	if(idtype==P_PID&&(intn_t)id<=0)return -EINVAL;
	if(idtype==P_PGID&&(intn_t)id<0)return -EINVAL;
	if(idtype==P_PIDFD&&(intn_t)id<0)return -EINVAL;
	memzero(&info,sizeof(info));
	r=task_waitid((int)idtype,(pid_t)(intn_t)id,&info,(int)options);
	if(r==-EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	if(r==0&&infop&&(!mm||mm_copy_to_user(mm,infop,&info,sizeof(info))!=0))
		return -EFAULT;
	return r;
}

static intn_t sys_clone3(
	uintn_t args_ptr,uintn_t size,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct clone_args args;
	mm_struct*mm=current_mm();
	uint64_t flags;
	uintn_t stack;
	intn_t r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(size<CLONE_ARGS_SIZE_VER0||size>PAGE_SIZE)return -EINVAL;
	memzero(&args,sizeof(args));
	if(mm_copy_from_user(mm,&args,args_ptr,MIN((size_t)size,sizeof(args))))
		return -EFAULT;
	if(args.set_tid_size||args.cgroup||args.exit_signal>0xff)
		return -EINVAL;
	// the signal has a place of its own here, and a thread ends without one
	if(args.flags&0xff&~CLONE_NEWTIME)return -EINVAL;
	if((args.flags&CLONE_THREAD)&&args.exit_signal)return -EINVAL;
	if((args.flags&CLONE_PIDFD)&&!args.pidfd)return -EINVAL;
	flags=args.flags&~CLONE_PIDFD;
	stack=(uintn_t)args.stack;
	if(args.stack_size){
		if(args.stack_size>UINTN_MAX-stack)return -EINVAL;
		stack+=(uintn_t)args.stack_size;
	}
	r=task_clone(
		flags,stack,
		(uintn_t)args.parent_tid,(uintn_t)args.tls,
		(uintn_t)args.child_tid,(uintn_t)args.exit_signal,
		(args.flags&CLONE_PIDFD)?(uintn_t)args.pidfd:0
	);
	return r;
}

static intn_t process_vm_copy(
	uintn_t pid,uintn_t local_iov,uintn_t liovcnt,
	uintn_t remote_iov,uintn_t riovcnt,uintn_t flags,bool write_to_remote
){
	struct iovec*local=NULL,*remote=NULL;
	mm_struct*local_mm=current_mm(),*remote_mm=NULL;
	task*target=NULL;
	char*buf=NULL;
	size_t li=0,ri=0,loff=0,roff=0,done=0,chunk;
	intn_t result=0;
	if(!local_mm)return -EFAULT;
	if(flags)return -EINVAL;
	if(liovcnt>1024||riovcnt>1024)return -EINVAL;
	if(!liovcnt||!riovcnt)return 0;
	if(!(target=task_find_vpid_get(pid)))return -ESRCH;
	int access=task_ptrace_mm_get(target,TASK_PTRACE_REALCREDS,&remote_mm);
	if(access){result=access==EACCES?-EPERM:-access;goto done;}
	if(!(local=malloc(liovcnt*sizeof(*local)))||
		!(remote=malloc(riovcnt*sizeof(*remote)))||
		!(buf=malloc(PAGE_SIZE))){result=-ENOMEM;goto done;}
	if(mm_copy_from_user(local_mm,local,local_iov,liovcnt*sizeof(*local))||
		mm_copy_from_user(local_mm,remote,remote_iov,riovcnt*sizeof(*remote))){
		result=-EFAULT;goto done;
	}
	for(size_t index=0,total=0;index<liovcnt;index++){
		if(local[index].iov_len>(size_t)SSIZE_MAX-total){result=-EINVAL;goto done;}
		total+=local[index].iov_len;
	}
	for(size_t index=0,total=0;index<riovcnt;index++){
		if(remote[index].iov_len>(size_t)SSIZE_MAX-total){result=-EINVAL;goto done;}
		total+=remote[index].iov_len;
	}
	while(li<liovcnt&&ri<riovcnt){
		size_t lrem=local[li].iov_len-loff;
		size_t rrem=remote[ri].iov_len-roff;
		if(!lrem){li++,loff=0;continue;}
		if(!rrem){ri++,roff=0;continue;}
		uintn_t lbase=(uintn_t)local[li].iov_base+loff;
		uintn_t rbase=(uintn_t)remote[ri].iov_base+roff;
		chunk=MIN(MIN(lrem,rrem),MIN(PAGE_SIZE-(lbase%PAGE_SIZE),
			PAGE_SIZE-(rbase%PAGE_SIZE)));
		if(write_to_remote){
			if(mm_copy_from_user(local_mm,buf,lbase,chunk)||
				mm_copy_to_user(remote_mm,rbase,buf,chunk)){
				result=done?(intn_t)done:-EFAULT;
				goto done;
			}
		}else{
			if(mm_copy_from_user(remote_mm,buf,rbase,chunk)||
				mm_copy_to_user(local_mm,lbase,buf,chunk)){
				result=done?(intn_t)done:-EFAULT;
				goto done;
			}
		}
		done+=chunk,loff+=chunk,roff+=chunk;
	}
	result=(intn_t)done;
done:
	if(target)task_put(target);
	free(local);free(remote);free(buf);
	if(remote_mm)mm_unref(remote_mm);
	return result;
}

static intn_t sys_process_vm_readv(
	uintn_t pid,uintn_t local,uintn_t liovcnt,uintn_t remote,uintn_t riovcnt,
	uintn_t flags
){
	return process_vm_copy(pid,local,liovcnt,remote,riovcnt,flags,false);
}

static intn_t sys_process_vm_writev(
	uintn_t pid,uintn_t local,uintn_t liovcnt,uintn_t remote,uintn_t riovcnt,
	uintn_t flags
){
	return process_vm_copy(pid,local,liovcnt,remote,riovcnt,flags,true);
}

static intn_t sys_membarrier(
	uintn_t cmd,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(flags)return -EINVAL;
	if(cmd==0||cmd==1)return 0;
	return -EINVAL;
}

static intn_t sys_rseq(
	uintn_t rseq,uintn_t len,uintn_t flags,uintn_t sig,uintn_t a4,uintn_t a5
){
	(void)rseq;(void)len;(void)flags;(void)sig;(void)a4;(void)a5;
	return -ENOSYS;
}

static intn_t sys_io_uring_setup(
	uintn_t entries,uintn_t params,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)entries;(void)params;(void)a2;(void)a3;(void)a4;(void)a5;
	return -ENOSYS;
}

static intn_t sys_io_uring_enter(
	uintn_t fd,uintn_t to_submit,uintn_t min_complete,uintn_t flags,
	uintn_t sig,uintn_t a5
){
	(void)fd;(void)to_submit;(void)min_complete;(void)flags;(void)sig;(void)a5;
	return -ENOSYS;
}

static intn_t sys_io_uring_register(
	uintn_t fd,uintn_t opcode,uintn_t arg,uintn_t nr_args,
	uintn_t a4,uintn_t a5
){
	(void)fd;(void)opcode;(void)arg;(void)nr_args;(void)a4;(void)a5;
	return -ENOSYS;
}

static intn_t sys_memfd_secret(
	uintn_t flags,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	(void)flags;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	return -ENOSYS;
}

static intn_t sys_process_madvise(
	uintn_t pidfd,uintn_t vec,uintn_t vlen,uintn_t advice,
	uintn_t flags,uintn_t a5
){
	(void)pidfd;(void)vec;(void)vlen;(void)advice;(void)flags;(void)a5;
	return -ENOSYS;
}

REGISTER_SYSCALL(sched_getparam,SYS_sched_getparam,"sched_getparam",sys_sched_getparam);
REGISTER_SYSCALL(sched_setparam,SYS_sched_setparam,"sched_setparam",sys_sched_setparam);
REGISTER_SYSCALL(sched_getscheduler,SYS_sched_getscheduler,"sched_getscheduler",sys_sched_getscheduler);
REGISTER_SYSCALL(sched_setscheduler,SYS_sched_setscheduler,"sched_setscheduler",sys_sched_setscheduler);
REGISTER_SYSCALL(sched_setattr,SYS_sched_setattr,"sched_setattr",sys_sched_setattr);
REGISTER_SYSCALL(sched_get_priority_max,SYS_sched_get_priority_max,"sched_get_priority_max",sys_sched_get_priority_max);
REGISTER_SYSCALL(sched_get_priority_min,SYS_sched_get_priority_min,"sched_get_priority_min",sys_sched_get_priority_min);
REGISTER_SYSCALL(sched_rr_get_interval,SYS_sched_rr_get_interval,"sched_rr_get_interval",sys_sched_rr_get_interval);
REGISTER_SYSCALL(times,SYS_times,"times",sys_times);
REGISTER_SYSCALL(sysinfo,SYS_sysinfo,"sysinfo",sys_sysinfo);
REGISTER_SYSCALL(capget,SYS_capget,"capget",sys_capget);
REGISTER_SYSCALL(capset,SYS_capset,"capset",sys_capset);
REGISTER_SYSCALL(personality,SYS_personality,"personality",sys_personality);
REGISTER_SYSCALL(getitimer,SYS_getitimer,"getitimer",sys_getitimer);
REGISTER_SYSCALL(setitimer,SYS_setitimer,"setitimer",sys_setitimer);
REGISTER_SYSCALL_INTERNAL(setitimer32,SYS_compat_setitimer32,"setitimer32",sys_compat_setitimer32);
REGISTER_SYSCALL(pidfd_open,SYS_pidfd_open,"pidfd_open",sys_pidfd_open);
REGISTER_SYSCALL(pidfd_send_signal,SYS_pidfd_send_signal,"pidfd_send_signal",sys_pidfd_send_signal);
REGISTER_SYSCALL(pidfd_getfd,SYS_pidfd_getfd,"pidfd_getfd",sys_pidfd_getfd);
REGISTER_SYSCALL(waitid,SYS_waitid,"waitid",sys_waitid);
REGISTER_SYSCALL(clone3,SYS_clone3,"clone3",sys_clone3);
REGISTER_SYSCALL(process_vm_readv,SYS_process_vm_readv,"process_vm_readv",sys_process_vm_readv);
REGISTER_SYSCALL(process_vm_writev,SYS_process_vm_writev,"process_vm_writev",sys_process_vm_writev);
REGISTER_SYSCALL(membarrier,SYS_membarrier,"membarrier",sys_membarrier);
REGISTER_SYSCALL(rseq,SYS_rseq,"rseq",sys_rseq);
REGISTER_SYSCALL(io_uring_setup,SYS_io_uring_setup,"io_uring_setup",sys_io_uring_setup);
REGISTER_SYSCALL(io_uring_enter,SYS_io_uring_enter,"io_uring_enter",sys_io_uring_enter);
REGISTER_SYSCALL(io_uring_register,SYS_io_uring_register,"io_uring_register",sys_io_uring_register);
REGISTER_SYSCALL(memfd_secret,SYS_memfd_secret,"memfd_secret",sys_memfd_secret);
REGISTER_SYSCALL(process_madvise,SYS_process_madvise,"process_madvise",sys_process_madvise);
