/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * System call dispatch
 *
 */

// esr.h before context.h: it is what gives cpu_context its decoded esr view
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<reference/esr.h>
#include<context.h>
#include"task.h"
#undef LOG_PREFIX
#define LOG_PREFIX "syscall: "
#include<stdio.h>
#include<platform.h>
#include<context.h>
// sections.h has to come first, initdata.h only defines INITDATA with it
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/syscall.h>
#include<kernel/elf_load.h>
#include<kernel/fd.h>
#include<config.h>

static uint64_t syscalls=0;

uint64_t syscall_count(void){
	return syscalls;
}

// the address space of the calling task, NULL when it has none
static mm_struct*current_mm(void){
	task*t=task_current();
	return t?t->mm:NULL;
}

// ---------------------------------------------------------------- process

static intn_t sys_exit(uintn_t code,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	log_verbose("task exiting with code %d",(int)code);
	// never comes back, the task is off the run queue for good
	task_exit((int)code);
	return 0;
}

static intn_t sys_getpid(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	return t?(intn_t)t->pid:-ESRCH;
}

static intn_t sys_getppid(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	return t?(intn_t)t->ppid:-ESRCH;
}

static intn_t sys_setpgid(uintn_t pid,uintn_t pgid,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*cur=task_current(),*target;
	bool held=false;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!cur)return -ESRCH;
	if(pid==0||pid==(uintn_t)cur->pid)target=cur;
	else target=task_find_get((pid_t)pid),held=true;
	if(!target)return -ESRCH;
	r=task_set_pgid(target,(pid_t)pgid);
	if(held)task_put(target);
	return r==0?0:-r;
}

static intn_t sys_getpgid(uintn_t pid,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*cur=task_current(),*target;
	bool held=false;
	pid_t value;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!cur)return -ESRCH;
	if(pid==0)target=cur;
	else target=task_find_get((pid_t)pid),held=true;
	if(!target)return -ESRCH;
	sched_lock_acquire();
	value=target->state==TASK_DEAD?-1:target->pgid;
	sched_lock_release();
	if(held)task_put(target);
	return value<0?-ESRCH:(intn_t)value;
}

static intn_t sys_getsid(uintn_t pid,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*cur=task_current(),*target;
	bool held=false;
	pid_t value;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!cur)return -ESRCH;
	if(pid==0)target=cur;
	else target=task_find_get((pid_t)pid),held=true;
	if(!target)return -ESRCH;
	sched_lock_acquire();
	value=target->state==TASK_DEAD?-1:target->sid;
	sched_lock_release();
	if(held)task_put(target);
	return value<0?-ESRCH:(intn_t)value;
}

static intn_t sys_setsid(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*t=task_current();
	int r;
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!t)return -ESRCH;
	r=task_set_sid(t);
	return r==0?(intn_t)t->sid:-r;
}

static void free_strv(char**v){
	size_t i;
	if(!v)return;
	for(i=0;v[i];i++)free(v[i]);
	free(v);
}

static int copy_strv(mm_struct*mm,uintn_t src,char***out){
	char**v;
	char*tmp;
	size_t i,total=0;
	uintn_t p;
	if(unlikely(!out))RET(EINVAL);
	*out=NULL;
	if(unlikely(!(v=zalloc(129*sizeof(*v)))))RET(ENOMEM);
	if(!src){
		*out=v;
		return 0;
	}
	if(unlikely(!(tmp=malloc(4096)))){
		free(v);
		RET(ENOMEM);
	}
	for(i=0;i<128;i++){
		if(mm_copy_from_user(mm,&p,src+i*sizeof(p),sizeof(p))!=0){
			free(tmp),free_strv(v);
			RET(EFAULT);
		}
		if(!p)break;
		if(mm_copy_str_from_user(mm,tmp,p,4096)!=0){
			free(tmp),free_strv(v);
			RET(EFAULT);
		}
		total+=strlen(tmp)+1;
		if(unlikely(total>32768||!(v[i]=strdup(tmp)))){
			free(tmp),free_strv(v);
			RET(total>32768?E2BIG:ENOMEM);
		}
	}
	free(tmp);
	if(unlikely(i==128)){
		free_strv(v);
		RET(E2BIG);
	}
	*out=v;
	return 0;
}

static intn_t sys_execve(uintn_t path,uintn_t argv,uintn_t envp,uintn_t a3,uintn_t a4,uintn_t a5){
	int r;
	intn_t ret;
	char*name=NULL,**av=NULL,**ev=NULL;
	mm_struct*mm=current_mm();
	(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(unlikely(!(name=malloc(FILE_PATH_MAX))))return -ENOMEM;
	if(mm_copy_str_from_user(mm,name,path,FILE_PATH_MAX)!=0){
		r=EFAULT;goto done;
	}
	if((r=copy_strv(mm,argv,&av))!=0)goto done;
	if((r=copy_strv(mm,envp,&ev))!=0)goto done;
	if(unlikely(!av)){
		r=ENOMEM;goto done;
	}
	if(!av[0]){
		if(unlikely(!(av[0]=strdup(name)))){
			r=ENOMEM;goto done;
		}
	}
	ret=task_execve(name,av,ev);
	free(name),free_strv(av),free_strv(ev);
	return ret;
	done:
	free(name),free_strv(av),free_strv(ev);
	return -r;
}

static intn_t sys_wait4(uintn_t pid,uintn_t status,uintn_t options,uintn_t usage,uintn_t a4,uintn_t a5){
	int st=0;
	intn_t r;
	mm_struct*mm=current_mm();
	(void)usage;(void)a4;(void)a5;
	if(options&~(uintn_t)(1|2|8))return -EINVAL;
	r=task_wait4((pid_t)(intn_t)pid,&st,(int)options);
	if(r>0&&status&&(!mm||mm_copy_to_user(mm,status,&st,sizeof(st))!=0))return -EFAULT;
	return r;
}

static intn_t sys_sched_yield(uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)a0;(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	task_yield();
	return 0;
}

/*
 * The userspace libc probes this and reads -ENOSYS as "this is Linux", so
 * answering anything else is what tells it otherwise. It reports the kernel
 * version so a program can tell which kernel it landed on.
 */
static intn_t sys_kernel_ident(uintn_t buf,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	static const char ident[]="kernel "CONFIG_VERSION;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(buf&&len>0){
		if(!(mm=current_mm()))return -EFAULT;
		if(len>sizeof(ident))len=sizeof(ident);
		if(mm_copy_to_user(mm,buf,ident,len)!=0)return -EFAULT;
	}
	return (intn_t)sizeof(ident);
}

struct user_utsname{
	char sysname[65];
	char nodename[65];
	char release[65];
	char version[65];
	char machine[65];
	char domainname[65];
};

static intn_t sys_uname(uintn_t name,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	struct user_utsname u;
	mm_struct*mm=current_mm();
	#if defined(HAVE_cpu_context_aarch64)
	static const char machine[]="aarch64";
	#elif defined(HAVE_cpu_context_arm)
	static const char machine[]="armv7l";
	#else
	static const char machine[]="unknown";
	#endif
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm||!name)return -EFAULT;
	memzero(&u,sizeof(u));
	strlcpy(u.sysname,"AuxiliaryOS",sizeof(u.sysname));
	strlcpy(u.nodename,"kernel",sizeof(u.nodename));
	strlcpy(u.release,CONFIG_VERSION,sizeof(u.release));
	strlcpy(u.version,CONFIG_BUILD_DATE,sizeof(u.version));
	strlcpy(u.machine,machine,sizeof(u.machine));
	strlcpy(u.domainname,"localdomain",sizeof(u.domainname));
	return mm_copy_to_user(mm,name,&u,sizeof(u))==0?0:-EFAULT;
}

struct user_task_info{
	int64_t pid,ppid,pgid,sid;
	int32_t state;
	int32_t reserved;
	char name[32];
};

static intn_t sys_kernel_tasks(uintn_t buf,uintn_t count,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	list*l;
	size_t n=0,cap=MIN((size_t)count,(size_t)128);
	struct user_task_info*info;
	mm_struct*mm=current_mm();
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!mm)return -EFAULT;
	if(!buf||cap==0)return 0;
	if(unlikely(!(info=zalloc(cap*sizeof(*info)))))return -ENOMEM;
	sched_lock_acquire();
	if((l=list_first(sched_tasks)))do{
		container_val(t,l,task,all);
		if(t->is_idle)continue;
		info[n].pid=t->pid,info[n].ppid=t->ppid;
		info[n].pgid=t->pgid,info[n].sid=t->sid;
		info[n].state=t->state;
		strlcpy(info[n].name,t->name?:"?",sizeof(info[n].name));
		n++;
		if(n>=cap)break;
	}while((l=list_next(l)));
	sched_lock_release();
	if(mm_copy_to_user(mm,buf,info,n*sizeof(*info))!=0){
		free(info);
		return -EFAULT;
	}
	free(info);
	return (intn_t)n;
}

// ---------------------------------------------------------------- memory

static intn_t sys_brk(uintn_t addr,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	uintn_t old,want;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	/*
	 * The break starts just above the highest loaded segment, which the
	 * ELF loader recorded. A zero argument is the usual "where is it now"
	 * query every allocator makes first.
	 */
	old=mm->brk_end;
	if(addr==0)return (intn_t)old;
	want=round_up(addr,PAGE_SIZE);
	if(want<mm->brk_start)return (intn_t)old;
	// the break must never be allowed to grow into the stack region
	if(want>=VIRT_USER_STACK_TOP-VIRT_USER_STACK_SIZE)return (intn_t)old;
	if(want>old){
		if(mm_map_area(
			mm,old,want-old,VM_READ|VM_WRITE,
			VM_PRIVATE|VM_ANON,NULL,0
		)!=0)return (intn_t)old;
	}else if(want<old)mm_unmap_area(mm,want,old-want);
	mm->brk_end=want;
	return (intn_t)want;
}

// ---------------------------------------------------------------- mapping

// PROT_* into region protection
static uint32_t prot_of(uintn_t prot){
	uint32_t p=0;
	if(has_bit(prot,PROT_READ))p|=VM_READ;
	if(has_bit(prot,PROT_WRITE))p|=VM_WRITE;
	if(has_bit(prot,PROT_EXEC))p|=VM_EXEC;
	return p;
}

static intn_t sys_mmap(uintn_t addr,uintn_t len,uintn_t prot,uintn_t flags,uintn_t fd,uintn_t off){
	int r;
	mm_struct*mm;
	file*backing=NULL;
	uint32_t vmflags=0;
	if(!(mm=current_mm()))return -ENOMEM;
	if(len==0)return -EINVAL;
	if(has_bit(flags,MAP_ANONYMOUS)){
		vmflags|=VM_ANON;
	}else{
		/*
		 * A file backed mapping. The region holds a reference of its
		 * own, independent of the descriptor, so closing the fd does
		 * not unmap anything: mm_populate_page reads through it on
		 * every fault and free_area releases it.
		 */
		if(!(backing=fd_get((int)fd)))return -EBADF;
		if(backing->type==FILE_FOLDER){
			file_unref(backing);
			return -ENODEV;
		}
		if(!has_bit(backing->flags,FILE_READ)){
			file_unref(backing);
			return -EACCES;
		}
		// a shared writable mapping would have to write back, and cannot yet
		if(has_bit(flags,MAP_SHARED)&&has_bit(prot,PROT_WRITE)&&
		   !has_bit(backing->flags,FILE_WRITE)){
			file_unref(backing);
			return -EACCES;
		}
		if(off%PAGE_SIZE){
			file_unref(backing);
			return -EINVAL;
		}
	}
	vmflags|=has_bit(flags,MAP_SHARED)?VM_SHARED:VM_PRIVATE;
	if(has_bit(flags,MAP_FIXED))vmflags|=VM_FIXED;
	else{
		// let the address space pick, using the caller's hint if it fits
		if(!(addr=mm_find_free_area(mm,addr,len))){
			if(backing)file_unref(backing);
			return -ENOMEM;
		}
	}
	r=mm_map_area(mm,addr,len,prot_of(prot),vmflags,backing,(off_t)off);
	// mm_map_area took its own reference, so ours goes back either way
	if(backing)file_unref(backing);
	if(r!=0)return -ENOMEM;
	// nothing is mapped yet, the pages arrive as the caller touches them
	return (intn_t)round_down(addr,PAGE_SIZE);
}

static intn_t sys_munmap(uintn_t addr,uintn_t len,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	if(len==0)return -EINVAL;
	return mm_unmap_area(mm,addr,len)==0?0:-EINVAL;
}

static intn_t sys_mremap(uintn_t addr,uintn_t old,uintn_t new,uintn_t flags,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	uintn_t r;
	(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	if(old==0||new==0)return -EINVAL;
	// MREMAP_MAYMOVE is bit 0, the same as Linux
	r=mm_remap_area(mm,addr,old,new,has_bit(flags,1));
	return r?(intn_t)r:-ENOMEM;
}

static intn_t sys_mprotect(uintn_t addr,uintn_t len,uintn_t prot,uintn_t a3,uintn_t a4,uintn_t a5){
	mm_struct*mm;
	int r;
	(void)a3;(void)a4;(void)a5;
	if(!(mm=current_mm()))return -ENOMEM;
	if(len==0)return -EINVAL;
	// an unaligned start is EINVAL in Linux, the length is rounded up
	if(addr%PAGE_SIZE)return -EINVAL;
	r=mm_protect_area(mm,addr,len,prot_of(prot));
	return r==0?0:-r;
}

/*
 * clone(2) restricted to what fork does. The child gets a copy-on-write
 * duplicate of the address space and a kernel task of its own, and resumes
 * from the same instruction with 0 in its result register while the parent
 * gets its pid.
 */
static intn_t sys_clone(uintn_t flags,uintn_t stack,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	(void)flags;(void)stack;(void)a2;(void)a3;(void)a4;(void)a5;
	return task_fork();
}


// ---------------------------------------------------------------- table

REGISTER_SYSCALL(exit,SYS_exit,"exit",sys_exit);
REGISTER_SYSCALL(exit_group,SYS_exit_group,"exit_group",sys_exit);
REGISTER_SYSCALL(getpid,SYS_getpid,"getpid",sys_getpid);
REGISTER_SYSCALL(getppid,SYS_getppid,"getppid",sys_getppid);
REGISTER_SYSCALL(setpgid,SYS_setpgid,"setpgid",sys_setpgid);
REGISTER_SYSCALL(getpgid,SYS_getpgid,"getpgid",sys_getpgid);
REGISTER_SYSCALL(getsid,SYS_getsid,"getsid",sys_getsid);
REGISTER_SYSCALL(setsid,SYS_setsid,"setsid",sys_setsid);
REGISTER_SYSCALL(sched_yield,SYS_sched_yield,"sched_yield",sys_sched_yield);
REGISTER_SYSCALL(brk,SYS_brk,"brk",sys_brk);
REGISTER_SYSCALL(mmap,SYS_mmap,"mmap",sys_mmap);
REGISTER_SYSCALL(munmap,SYS_munmap,"munmap",sys_munmap);
REGISTER_SYSCALL(mremap,SYS_mremap,"mremap",sys_mremap);
REGISTER_SYSCALL(mprotect,SYS_mprotect,"mprotect",sys_mprotect);
REGISTER_SYSCALL(clone,SYS_clone,"clone",sys_clone);
REGISTER_SYSCALL(execve,SYS_execve,"execve",sys_execve);
REGISTER_SYSCALL(wait4,SYS_wait4,"wait4",sys_wait4);
REGISTER_SYSCALL(kernel_ident,SYS_kernel_ident,"kernel_ident",sys_kernel_ident);
REGISTER_SYSCALL(kernel_tasks,SYS_kernel_tasks,"kernel_tasks",sys_kernel_tasks);
REGISTER_SYSCALL(uname,SYS_uname,"uname",sys_uname);

/*
 * The initdata list keeps syscall registration independent between
 * subsystems, but walking it for every trap is needlessly expensive.  Linux
 * syscall IDs used by this kernel are below 512; leave a little headroom for
 * additions and retain the list lookup for larger/private IDs.
 */
#define SYSCALL_FAST_LIMIT 1024
static const syscall_entry*syscall_fast_table[SYSCALL_FAST_LIMIT];
static bool syscall_fast_ready;

static const syscall_entry*lookup_linear(uintn_t nr){
	FOREACH_INITDATA(INITDATA_SYSCALL,i){
		const syscall_entry*e=i.data->value;
		if(e&&e->number==nr)return e;
	}
	return NULL;
}

static void syscall_fast_init(void){
	FOREACH_INITDATA(INITDATA_SYSCALL,i){
		const syscall_entry*e=i.data->value;
		/* Keep the first registration, matching lookup_linear(). */
		if(e&&e->number<SYSCALL_FAST_LIMIT&&!syscall_fast_table[e->number])
			syscall_fast_table[e->number]=e;
	}
	mem_barrier();
	syscall_fast_ready=true;
}
KERNEL_CONSTRUCTOR(syscall_fast_init);

static const syscall_entry*lookup(uintn_t nr){
	if(likely(syscall_fast_ready&&nr<SYSCALL_FAST_LIMIT))
		return syscall_fast_table[nr];
	return lookup_linear(nr);
}

intn_t syscall_dispatch(
	uintn_t nr,
	uintn_t a0,uintn_t a1,uintn_t a2,
	uintn_t a3,uintn_t a4,uintn_t a5
){
	intn_t r;
	const syscall_entry*e;
	syscalls++;
	if(unlikely(!(e=lookup(nr)))){
		log_debug("unknown syscall %"FMT_UN,nr);
		return -ENOSYS;
	}
	log_verbose(
		"%s(0x%"FMT_HN",0x%"FMT_HN",0x%"FMT_HN")",
		e->name,a0,a1,a2
	);
	r=e->fn(a0,a1,a2,a3,a4,a5);
	if(r<0)log_verbose("%s returned %"FMT_N,e->name,r);
	return r;
}

#if defined(HAVE_cpu_context_arm)
/*
 * The internal table deliberately uses asm-generic numbers so common syscall
 * implementations have one registration site.  Linux ARM EABI predates that
 * table; normalize the externally visible r7 numbers at the architecture
 * boundary instead of duplicating every handler registration.
 */
static uintn_t arm_eabi_syscall_number(uintn_t nr){
	switch(nr){
		case 21:return SYS_mount;
		case 36:return SYS_sync;
		case 52:return SYS_umount2;
		case 88:return SYS_reboot;
		case 103:return SYS_syslog;
		case 118:return SYS_fsync;
		case 145:return SYS_readv;
		case 146:return SYS_writev;
		case 148:return SYS_fdatasync;
		case 168:return SYS_poll_compat;
		case 250:return SYS_epoll_create_compat;
		case 251:return SYS_epoll_ctl;
		case 252:return SYS_epoll_wait_compat;
		case 266:return SYS_statfs;
		case 267:return SYS_fstatfs;
		case 281:return SYS_socket;
		case 282:return SYS_bind;
		case 283:return SYS_connect;
		case 284:return SYS_listen;
		case 285:return SYS_accept;
		case 286:return SYS_getsockname;
		case 287:return SYS_getpeername;
		case 288:return SYS_socketpair;
		case 289:return SYS_socket_send_compat;
		case 290:return SYS_sendto;
		case 291:return SYS_socket_recv_compat;
		case 292:return SYS_recvfrom;
		case 293:return SYS_shutdown;
		case 294:return SYS_setsockopt;
		case 295:return SYS_getsockopt;
		case 296:return SYS_sendmsg;
		case 297:return SYS_recvmsg;
		/* ARM's symlinkat is 331, avoiding EABI sync's number 36. */
		case 331:return SYS_symlinkat;
		case 324:return SYS_mknodat;
		case 336:return SYS_ppoll_time32_compat;
		case 346:return SYS_epoll_pwait;
		case 357:return SYS_epoll_create1;
		case 364:return SYS_perf_event_open;
		case 366:return SYS_accept4;
		default:return nr;
	}
}
#endif

bool syscall_handle(cpu_context*ctx){
	task*t;
	if(unlikely(!ctx))return false;
	#if defined(HAVE_cpu_context_aarch64)
	cpu_context_aarch64*cpu=&ctx->arm64;
	if(ctx->arch!=ARCH_ARM64)return false;
	// only an SVC from aarch64 EL0 is a syscall
	if(cpu->esr_data.EC!=ESR_EC_SVC_AARCH64)return false;
	#elif defined(HAVE_cpu_context_arm)
	cpu_context_arm*cpu=&ctx->arm;
	if(ctx->arch!=ARCH_ARM)return false;
	/* Vector 2 is SVC, and a kernel SVC is never a userspace syscall. */
	if(cpu->vector!=2||(cpu->cpsr&ARM_CPSR_MODE_MASK)!=ARM_CPSR_MODE_USR)
		return false;
	#else
	return false;
	#endif
	/*
	 * Publish the trap frame for the duration of the call. fork is the
	 * only thing that needs it, but it needs the whole frame: the child
	 * resumes from exactly here.
	 */
	if((t=task_current()))t->trap_ctx=ctx;
	/*
	 * Both exception backends saved the architectural return PC, which already
	 * points past the svc. Advancing it here would skip the next instruction.
	 *
	 * Writing the ABI result register returns the value: the exception
	 * epilogue reloads general registers from this context immediately before
	 * returning to userspace.
	 */
	#if defined(HAVE_cpu_context_aarch64)
	cpu->x0=(uint64_t)syscall_dispatch(
		cpu->x8,cpu->x0,cpu->x1,cpu->x2,cpu->x3,cpu->x4,cpu->x5
	);
	#elif defined(HAVE_cpu_context_arm)
	/* ARM EABI puts the number in r7 and the first six arguments in r0-r5. */
	cpu->r0=(uint32_t)syscall_dispatch(
		arm_eabi_syscall_number(cpu->r7),
		cpu->r0,cpu->r1,cpu->r2,cpu->r3,cpu->r4,cpu->r5
	);
	#endif
	if(t)t->trap_ctx=NULL;
	return true;
}
