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
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/task/handoff.h>
#include<kernel/task/signal.h>
#include<kernel/task/poll.h>
#include<kernel/task/ktimer.h>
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
#define CAP_VERSION 0x20080522U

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
	if(pid==0||pid==(uintn_t)cur->pid||pid==(uintn_t)cur->tgid)return cur;
	return task_find_get((pid_t)pid);
}

static bool policy_supported(int policy){
	return policy==SCHED_OTHER||policy==SCHED_BATCH||policy==SCHED_IDLE;
}

static int affinity_cpu(uint64_t mask){
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++)if(mask&(ULL(1)<<i)){
		if(!cpus_virt_map[i]||cpus_virt_map[i]->status!=CPU_RUNNING)continue;
		return (int)i;
	}
	return -1;
}

static intn_t sys_sched_setaffinity(
	uintn_t pid,uintn_t len,uintn_t mask,uintn_t a3,uintn_t a4,uintn_t a5
){
	uint64_t value=0;
	mm_struct*mm=current_mm();
	task*t=target_task(pid);
	bool held=!t||t!=task_current();
	int r,cpu;
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!t)return -ESRCH;
	if(len<sizeof(value)){r=EINVAL;goto done;}
	if(mm_copy_from_user(mm,&value,mask,MIN((size_t)len,sizeof(value)))){
		r=EFAULT;goto done;
	}
	cpu=affinity_cpu(value);
	if(cpu<0){r=EINVAL;goto done;}
	r=task_bind_cpu(t,cpu);
done:
	if(held)task_put(t);
	return r?-r:0;
}

static intn_t sys_sched_getaffinity(
	uintn_t pid,uintn_t len,uintn_t mask,uintn_t a3,uintn_t a4,uintn_t a5
){
	uint64_t value=0;
	mm_struct*mm=current_mm();
	task*t=target_task(pid);
	bool held=!t||t!=task_current();
	int bound,r=0;
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!t)return -ESRCH;
	if(len<sizeof(value)){r=EINVAL;goto done;}
	if(task_get_cpu_binding(t,&bound)!=0)r=EINVAL;
	else if(bound>=0)value=ULL(1)<<bound;
	else for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map);i++)
		if(cpus_virt_map[i]&&cpus_virt_map[i]->status==CPU_RUNNING)
			value|=ULL(1)<<i;
	if(!r&&mm_copy_to_user(mm,mask,&value,sizeof(value)))r=EFAULT;
done:
	if(held)task_put(t);
	return r?-r:(intn_t)sizeof(value);
}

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
	if(mm_copy_from_user(mm,&value,param,sizeof(value)))r=EFAULT;
	else if(value!=0)r=EINVAL;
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
	if(mm_copy_from_user(mm,&value,param,sizeof(value)))r=EFAULT;
	else if(!policy_supported((int)policy))r=EPERM;
	else if(value!=0)r=EINVAL;
	else t->sched_policy=(uint32_t)policy;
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

static intn_t sys_getcpu(
	uintn_t cpu_ptr,uintn_t node_ptr,uintn_t unused,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	mm_struct*mm=current_mm();
	task*t=task_current();
	uint32_t cpu=0,node=0;
	(void)unused;(void)a3;(void)a4;(void)a5;
	if(!mm||!t)return -EFAULT;
	if(t->oncpu)cpu=(uint32_t)t->oncpu->index;
	else if(t->bound_cpu)cpu=(uint32_t)t->bound_cpu->index;
	if(cpu_ptr&&mm_copy_to_user(mm,cpu_ptr,&cpu,sizeof(cpu)))return -EFAULT;
	if(node_ptr&&mm_copy_to_user(mm,node_ptr,&node,sizeof(node)))return -EFAULT;
	return 0;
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
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!t)return -EFAULT;
	if(!header||!data)return -EFAULT;
	if(mm_copy_from_user(mm,&hdr,header,sizeof(hdr)))return -EFAULT;
	if(hdr.version!=CAP_VERSION)return -EINVAL;
	if(hdr.pid&&hdr.pid!=(int32_t)t->pid&&hdr.pid!=(int32_t)t->tgid)
		return -ESRCH;
	if(mm_copy_to_user(mm,data,caps,sizeof(caps)))return -EFAULT;
	return 0;
}

static intn_t sys_capset(
	uintn_t header,uintn_t data,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct cap_header hdr;
	struct cap_data caps[2];
	mm_struct*mm=current_mm();
	task*t=task_current();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!t)return -EFAULT;
	if(!header||!data)return -EFAULT;
	if(mm_copy_from_user(mm,&hdr,header,sizeof(hdr)))return -EFAULT;
	if(hdr.version!=CAP_VERSION)return -EINVAL;
	if(hdr.pid&&hdr.pid!=(int32_t)t->pid&&hdr.pid!=(int32_t)t->tgid)
		return -EPERM;
	if(mm_copy_from_user(mm,caps,data,sizeof(caps)))return -EFAULT;
	/* No capability model exists, so only the empty set is accepted. */
	for(unsigned i=0;i<ARRAY_SIZE(caps);i++)
		if(caps[i].effective||caps[i].permitted||caps[i].inheritable)
			return -EPERM;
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
	if(!t->itimer_armed)return;
	(void)signal_send(t,SIGALRM,SI_KERNEL,0);
	if(t->itimer_armed&&t->itimer_interval)
		ktimer_arm(timer,timer_read_milliseconds()+t->itimer_interval);
	else t->itimer_armed=false;
}

static void fill_itimerval(struct kernel_itimerval*out,task*t){
	uint64_t now=timer_read_milliseconds(),remaining=0;
	memzero(out,sizeof(*out));
	if(t->itimer_armed){
		if(t->itimer.due>now)remaining=t->itimer.due-now;
		out->it_value.tv_sec=(time_t)(remaining/1000);
		out->it_value.tv_usec=(suseconds_t)((remaining%1000)*1000);
	}
	out->it_interval.tv_sec=(time_t)(t->itimer_interval/1000);
	out->it_interval.tv_usec=(suseconds_t)((t->itimer_interval%1000)*1000);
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

static intn_t sys_setitimer(
	uintn_t which,uintn_t value,uintn_t old,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct kernel_itimerval in,previous;
	mm_struct*mm=current_mm();
	task*t=task_current();
	uint64_t ms,interval;
	(void)a3;(void)a4;(void)a5;
	if(!mm||!t)return -EFAULT;
	if(which!=ITIMER_REAL||!value)return -EINVAL;
	if(mm_copy_from_user(mm,&in,value,sizeof(in)))return -EFAULT;
	if(in.it_value.tv_sec<0||in.it_interval.tv_sec<0||
		in.it_value.tv_usec<0||in.it_value.tv_usec>=1000000||
		in.it_interval.tv_usec<0||in.it_interval.tv_usec>=1000000)
		return -EINVAL;
	fill_itimerval(&previous,t);
	ms=(uint64_t)in.it_value.tv_sec*1000+
		(uint64_t)(in.it_value.tv_usec+999)/1000;
	interval=(uint64_t)in.it_interval.tv_sec*1000+
		(uint64_t)(in.it_interval.tv_usec+999)/1000;
	t->itimer_interval=interval;
	if(!ms){
		t->itimer_armed=false;
		ktimer_disarm(&t->itimer);
	}else{
		t->itimer.fn=task_itimer_fire;
		t->itimer_armed=true;
		ktimer_arm(&t->itimer,timer_read_milliseconds()+ms);
	}
	if(old&&mm_copy_to_user(mm,old,&previous,sizeof(previous)))return -EFAULT;
	return 0;
}

typedef struct pidfd{
	/*
	 * The pinned task, not its number: a retained pidfd must keep naming
	 * the same process after its pid is reaped and handed to a new task.
	 * The reference also keeps the task struct (and its final state) alive
	 * so exit readiness stays observable after the scheduler reaps it.
	 */
	task*task;
}pidfd;

static int pidfd_close(file*fo){
	pidfd*p=fo->private;
	if(p){
		task_put(p->task);
		free(p);
	}
	fo->private=NULL;
	return 0;
}

static uint32_t pidfd_poll(file*fo,poll_table*table){
	pidfd*p=fo->private;
	uint32_t mask=0;
	poll_wait(fo,&task_child_wait,table);
	if(p&&p->task&&(p->task->state==TASK_ZOMBIE||
		p->task->state==TASK_DEAD))mask=POLLIN|POLLHUP;
	return mask;
}

static const file_operations pidfd_ops={
	.close=pidfd_close,
	.poll=pidfd_poll,
};

/* Takes the caller's task reference, also on failure. */
static int pidfd_create(task*t,int*out){
	pidfd*p;
	file*fo;
	int fd;
	if(!out||!t){task_put(t);return EINVAL;}
	if(!(p=zalloc(sizeof(*p)))){task_put(t);return ENOMEM;}
	if(!(fo=file_new())){task_put(t);free(p);return ENOMEM;}
	p->task=t;
	fo->private=p;
	fo->ops=&pidfd_ops;
	fo->type=FILE_NORMAL;
	fo->mode=S_IRUSR;
	fo->flags=FILE_READ;
	strlcpy(fo->name,"anon_inode:[pidfd]",sizeof(fo->name));
	if((fd=fd_install(fo,0,FD_CLOEXEC))<0){file_unref(fo);return -fd;}
	*out=fd;
	return 0;
}

static intn_t sys_pidfd_open(
	uintn_t pid,uintn_t flags,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	task*t;
	int fd,r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if((intn_t)pid<=0||flags)return -EINVAL;
	if(!(t=task_find_get((pid_t)pid)))return -ESRCH;
	if((r=pidfd_create(t,&fd))!=0)return -r;
	return fd;
}

static intn_t sys_pidfd_send_signal(
	uintn_t fd,uintn_t sig,uintn_t info,uintn_t flags,
	uintn_t a4,uintn_t a5
){
	file*fo;
	pidfd*p;
	task*t;
	int r;
	(void)info;(void)a4;(void)a5;
	if(sig>=NSIG||flags)return -EINVAL;
	if(!(fo=fd_get((int)fd)))return -EBADF;
	if(fo->ops!=&pidfd_ops){file_unref(fo);return -EINVAL;}
	p=fo->private;
	if(!p||!(t=p->task)){file_unref(fo);return -ESRCH;}
	if(t->state==TASK_DEAD){file_unref(fo);return -ESRCH;}
	if(!signal_may_send(task_current(),t,(int)sig))r=EPERM;
	else if(sig==0)r=0;
	else r=signal_send(t,(int)sig,SI_USER,0);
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
	if(fo->ops!=&pidfd_ops){file_unref(fo);return -EINVAL;}
	file_unref(fo);
	/* No ptrace/credential relationship is available to authorize this. */
	return -EPERM;
}

static bool waitid_matches(const task*t,int idtype,pid_t id){
	switch(idtype){
		case P_ALL:return true;
		case P_PID:return t->pid==id;
		case P_PGID:return t->pgid==id;
		default:return false;
	}
}

static void waitid_fill(
	struct wait_siginfo*info,task*t,int code,int status
){
	memzero(info,sizeof(*info));
	info->si_signo=SIGCHLD;
	info->si_code=code;
	info->si_pid=t->pid;
	info->si_uid=t->uid;
	info->si_status=status;
}

static bool waitid_exit_status(task*t,int*code,int*status){
	int sig=(t->group_exited?t->group_exit_signal:t->exit_signal);
	int value=(t->group_exited?t->group_exit_code:t->exit_code);
	if(sig){
		*code=CLD_KILLED;
		*status=sig&0x7f;
	}else{
		*code=CLD_EXITED;
		*status=value&0xff;
	}
	return true;
}

static intn_t sys_waitid(
	uintn_t idtype,uintn_t id,uintn_t infop,uintn_t options,
	uintn_t rusage,uintn_t a5
){
	struct wait_siginfo info;
	task*current=task_current(),*tasks[128];
	bool child,found;
	size_t count;
	int code=0,status=0,wstatus=0,r;
	(void)rusage;(void)a5;
	if(!current)return -ESRCH;
	if(options&~((uintn_t)(WNOHANG|WEXITED|WSTOPPED|WCONTINUED|WNOWAIT)))
		return -EINVAL;
	if(!(options&(WEXITED|WSTOPPED|WCONTINUED)))return -EINVAL;
	if((int)idtype!=P_ALL&&(int)idtype!=P_PID&&(int)idtype!=P_PGID)
		return -EINVAL;
	for(;;){
		child=found=false;
		count=task_snapshot_get(tasks,ARRAY_SIZE(tasks));
		for(size_t i=0;i<count;i++){
			task*t=tasks[i];
			if(!t->signals||t->pid!=t->tgid||t->ppid!=current->tgid)
				continue;
			if(!waitid_matches(t,(int)idtype,(pid_t)id))continue;
			child=true;
			if((options&WSTOPPED)&&t->state==TASK_STOPPED&&
				!t->stop_reported){
				if(!(options&WNOWAIT)){
					r=task_wait4(t->pid,&wstatus,WNOHANG|WUNTRACED);
					if(r<=0)continue;
				}
				waitid_fill(&info,t,CLD_STOPPED,t->stop_signal&0xff);
				found=true;
				break;
			}
			if((options&WEXITED)&&t->state==TASK_ZOMBIE){
				if(options&WNOWAIT)waitid_exit_status(t,&code,&status);
				else{
					r=task_wait4(t->pid,&wstatus,WNOHANG);
					if(r<=0)continue;
					if(WIFSTOPPED(wstatus))code=CLD_STOPPED,
						status=WSTOPSIG(wstatus);
					else if(WIFSIGNALED(wstatus))code=CLD_KILLED,
						status=WTERMSIG(wstatus);
					else code=CLD_EXITED,status=WEXITSTATUS(wstatus);
				}
				waitid_fill(&info,t,code,status);
				found=true;
				break;
			}
		}
		for(size_t i=0;i<count;i++)task_put(tasks[i]);
		if(found){
			if(infop&&current->mm&&
				mm_copy_to_user(current->mm,infop,&info,sizeof(info)))
				return -EFAULT;
			return 0;
		}
		if(options&WNOHANG)return 0;
		if(!child)return -ECHILD;
		r=wait_queue_wait_timeout(&task_child_wait,100);
		if(r)return -r;
		if(signal_pending(current))return -EINTR;
	}
}

static intn_t sys_clone3(
	uintn_t args_ptr,uintn_t size,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5
){
	struct clone_args args;
	mm_struct*mm=current_mm();
	uint64_t flags;
	uintn_t stack;
	intn_t r;
	int fd;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(size<CLONE_ARGS_SIZE_VER0||size>PAGE_SIZE)return -EINVAL;
	memzero(&args,sizeof(args));
	if(mm_copy_from_user(mm,&args,args_ptr,MIN((size_t)size,sizeof(args))))
		return -EFAULT;
	if(args.set_tid_size||args.cgroup||args.exit_signal>0xff)
		return -EINVAL;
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
		(uintn_t)args.child_tid,(uintn_t)args.exit_signal
	);
	if(r<0)return r;
	if(args.flags&CLONE_PIDFD){
		task*child=task_find_get((pid_t)r);
		if(!child||pidfd_create(child,&fd)!=0)return r;
		if(mm_copy_to_user(mm,(uintn_t)args.pidfd,&fd,sizeof(fd)))
			return -EFAULT;
	}
	return r;
}

static intn_t process_vm_copy(
	uintn_t pid,uintn_t local_iov,uintn_t liovcnt,
	uintn_t remote_iov,uintn_t riovcnt,uintn_t flags,bool write_to_remote
){
	struct iovec*local=NULL,*remote=NULL;
	mm_struct*local_mm=current_mm(),*remote_mm;
	char*buf=NULL;
	size_t li=0,ri=0,loff=0,roff=0,done=0,chunk;
	intn_t result=0;
	if(!local_mm)return -EFAULT;
	if(flags)return -EINVAL;
	if(liovcnt>1024||riovcnt>1024)return -EINVAL;
	if(!liovcnt||!riovcnt)return 0;
	if(!(remote_mm=task_mm_get((pid_t)pid)))return -ESRCH;
	if(!(local=malloc(liovcnt*sizeof(*local)))||
		!(remote=malloc(riovcnt*sizeof(*remote)))||
		!(buf=malloc(PAGE_SIZE))){result=-ENOMEM;goto done;}
	if(mm_copy_from_user(local_mm,local,local_iov,liovcnt*sizeof(*local))||
		mm_copy_from_user(local_mm,remote,remote_iov,riovcnt*sizeof(*remote))){
		result=-EFAULT;goto done;
	}
	while(li<liovcnt&&ri<riovcnt){
		size_t lrem=local[li].iov_len-loff;
		size_t rrem=remote[ri].iov_len-roff;
		if(!lrem){li++,loff=0;continue;}
		if(!rrem){ri++,roff=0;continue;}
		chunk=MIN(MIN(lrem,rrem),(size_t)PAGE_SIZE);
		if(write_to_remote){
			if(mm_copy_from_user(local_mm,buf,
				(uintn_t)local[li].iov_base+loff,chunk)||
				mm_copy_to_user(remote_mm,
				(uintn_t)remote[ri].iov_base+roff,buf,chunk)){
				if(!done)result=-EFAULT;
				goto done;
			}
		}else{
			if(mm_copy_from_user(remote_mm,buf,
				(uintn_t)remote[ri].iov_base+roff,chunk)||
				mm_copy_to_user(local_mm,
				(uintn_t)local[li].iov_base+loff,buf,chunk)){
				if(!done)result=-EFAULT;
				goto done;
			}
		}
		done+=chunk,loff+=chunk,roff+=chunk;
		if(done>SSIZE_MAX){result=-EINVAL;goto done;}
	}
	result=(intn_t)done;
done:
	free(local);free(remote);free(buf);
	mm_unref(remote_mm);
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

REGISTER_SYSCALL(sched_setaffinity,SYS_sched_setaffinity,"sched_setaffinity",sys_sched_setaffinity);
REGISTER_SYSCALL(sched_getaffinity,SYS_sched_getaffinity,"sched_getaffinity",sys_sched_getaffinity);
REGISTER_SYSCALL(sched_getparam,SYS_sched_getparam,"sched_getparam",sys_sched_getparam);
REGISTER_SYSCALL(sched_setparam,SYS_sched_setparam,"sched_setparam",sys_sched_setparam);
REGISTER_SYSCALL(sched_getscheduler,SYS_sched_getscheduler,"sched_getscheduler",sys_sched_getscheduler);
REGISTER_SYSCALL(sched_setscheduler,SYS_sched_setscheduler,"sched_setscheduler",sys_sched_setscheduler);
REGISTER_SYSCALL(sched_get_priority_max,SYS_sched_get_priority_max,"sched_get_priority_max",sys_sched_get_priority_max);
REGISTER_SYSCALL(sched_get_priority_min,SYS_sched_get_priority_min,"sched_get_priority_min",sys_sched_get_priority_min);
REGISTER_SYSCALL(sched_rr_get_interval,SYS_sched_rr_get_interval,"sched_rr_get_interval",sys_sched_rr_get_interval);
REGISTER_SYSCALL(getcpu,SYS_getcpu,"getcpu",sys_getcpu);
REGISTER_SYSCALL(times,SYS_times,"times",sys_times);
REGISTER_SYSCALL(sysinfo,SYS_sysinfo,"sysinfo",sys_sysinfo);
REGISTER_SYSCALL(capget,SYS_capget,"capget",sys_capget);
REGISTER_SYSCALL(capset,SYS_capset,"capset",sys_capset);
REGISTER_SYSCALL(personality,SYS_personality,"personality",sys_personality);
REGISTER_SYSCALL(getitimer,SYS_getitimer,"getitimer",sys_getitimer);
REGISTER_SYSCALL(setitimer,SYS_setitimer,"setitimer",sys_setitimer);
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
