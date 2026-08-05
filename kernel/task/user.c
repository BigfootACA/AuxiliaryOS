/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Starting a user process
 *
 * A user task is an ordinary kernel task that happens to own an address
 * space and, once its kernel side has finished setting up, drops to user mode
 * and never comes back. Everything after that point reaches the kernel
 * through the exception path.
 *
 */

// context.h first, it is what gives cpu_context its architecture view
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<context.h>
#include"task.h"
// task.h sets the shared "task" tag, this file logs about user processes
#undef LOG_PREFIX
#define LOG_PREFIX "user: "
#include<kernel/elf_load.h>
#include<platform.h>

typedef struct user_start_info{
	char path[FILE_PATH_MAX];
	char**argv;
	char**envp;
}user_start_info;

static void user_context_exec(cpu_context*ctx,uintn_t entry,uintn_t sp){
	#if defined(HAVE_cpu_context_aarch64)
	memzero(&ctx->arm64,sizeof(ctx->arm64));
	ctx->arm64.elr=entry;
	ctx->arm64.sp=sp;
	ctx->arm64.spsr=0;
	#elif defined(HAVE_cpu_context_arm)
	memzero(&ctx->arm,sizeof(ctx->arm));
	ctx->arm.pc=(uint32_t)entry;
	ctx->arm.sp=(uint32_t)sp;
	ctx->arm.cpsr=ARM_CPSR_MODE_USR;
	#endif
}

static void user_context_set_fork_result(cpu_context*ctx){
	#if defined(HAVE_cpu_context_aarch64)
	ctx->arm64.x0=0;
	#elif defined(HAVE_cpu_context_arm)
	ctx->arm.r0=0;
	#endif
}

static void user_context_validate(task*t,cpu_context*ctx){
	#if defined(HAVE_cpu_context_aarch64)
	PANIC_IF(
		ctx->arch!=ARCH_ARM64,
		"forked child %"FMT_64" has a context for architecture %d",
		t->pid,(int)ctx->arch
	);
	PANIC_IF(
		(ctx->arm64.spsr&0xF)!=0,
		"forked child %"FMT_64" would return to mode 0x%"FMT_H64", not EL0t",
		t->pid,ctx->arm64.spsr&0xF
	);
	PANIC_IF(
		ctx->arm64.elr<VIRT_USER_START||ctx->arm64.elr>=VIRT_USER_END,
		"forked child %"FMT_64" would return to 0x%"FMT_H64", outside user space",
		t->pid,ctx->arm64.elr
	);
	PANIC_IF(
		ctx->arm64.sp<VIRT_USER_START||ctx->arm64.sp>=VIRT_USER_END,
		"forked child %"FMT_64" would return with sp 0x%"FMT_H64", outside user space",
		t->pid,ctx->arm64.sp
	);
	#elif defined(HAVE_cpu_context_arm)
	PANIC_IF(
		ctx->arch!=ARCH_ARM,
		"forked child %"FMT_64" has a context for architecture %d",
		t->pid,(int)ctx->arch
	);
	PANIC_IF(
		(ctx->arm.cpsr&ARM_CPSR_MODE_MASK)!=ARM_CPSR_MODE_USR,
		"forked child %"FMT_64" would return to ARM mode 0x%"FMT_H32,
		t->pid,ctx->arm.cpsr&ARM_CPSR_MODE_MASK
	);
	PANIC_IF(
		ctx->arm.pc<VIRT_USER_START||ctx->arm.pc>=VIRT_USER_END,
		"forked child %"FMT_64" would return to 0x%"FMT_H32", outside user space",
		t->pid,ctx->arm.pc
	);
	PANIC_IF(
		ctx->arm.sp<VIRT_USER_START||ctx->arm.sp>=VIRT_USER_END,
		"forked child %"FMT_64" would return with sp 0x%"FMT_H32", outside user space",
		t->pid,ctx->arm.sp
	);
	#endif
}

static void free_strings(char**strings){
	size_t i;
	if(!strings)return;
	for(i=0;strings[i];i++)free(strings[i]);
	free(strings);
}

static char**copy_strings(char*const strings[]){
	size_t i,count=0;
	char**copy;
	if(strings)while(strings[count]){
		if(unlikely(count>=128))EPRET(E2BIG);
		count++;
	}
	if(unlikely(!(copy=zalloc((count+1)*sizeof(*copy)))))return NULL;
	for(i=0;i<count;i++)if(unlikely(!(copy[i]=strdup(strings[i])))){
		free_strings(copy);
		return NULL;
	}
	return copy;
}

static char*flatten_strings(char*const strings[],size_t*length){
	size_t total=0,len,at=0;
	char*out;
	if(unlikely(!length))EPRET(EINVAL);
	if(strings)for(size_t i=0;strings[i];i++){
		len=strlen(strings[i])+1;
		if(unlikely(len>SIZE_MAX-total))EPRET(E2BIG);
		total+=len;
	}
	if(unlikely(!(out=malloc(total?:1))))return NULL;
	if(strings)for(size_t i=0;strings[i];i++){
		len=strlen(strings[i])+1;
		memcpy(out+at,strings[i],len);
		at+=len;
	}
	if(!total)out[0]=0;
	*length=total;
	return out;
}

static void user_start_info_free(user_start_info*info){
	if(!info)return;
	free_strings(info->argv);
	free_strings(info->envp);
	free(info);
}

/*
 * Body of a user task, still running in the kernel. It builds the address
 * space, loads the image, and then leaves for user mode.
 */
static int user_task_entry(void*arg){
	int r;
	char*task_cmdline=NULL;
	size_t task_cmdline_len=0;
	uintn_t entry=0,sp=0;
	mm_struct*mm=NULL;
	file*root=NULL;
	task*t=task_current();
	user_start_info*info=arg;
	if(unlikely(!t||!info)){
		user_start_info_free(info);
		return -EINVAL;
	}
	if(unlikely(!(mm=mm_new()))){
		log_error("cannot create an address space: %s",strerr);
		user_start_info_free(info);
		return -ENOMEM;
	}
	if(unlikely((r=elf_load_path(info->path,mm,&entry))!=0)){
		log_error("cannot load %s: %s",info->path,strerror(r));
		goto fail;
	}
	if(unlikely((r=elf_setup_stack_args(mm,&sp,info->argv,info->envp))!=0)){
		log_error("cannot place the user stack: %s",strerror(r));
		goto fail;
	}
	if(unlikely(!(task_cmdline=flatten_strings(info->argv,&task_cmdline_len)))){
		r=SETERR(errno?:ENOMEM);
		log_error("cannot preserve the process command line: %s",strerr);
		goto fail;
	}
	// the trampoline a signal handler returns through, one page below the stack
	if(unlikely((r=signal_setup_mm(mm))!=0)){
		log_error("cannot place the signal page: %s",strerror(r));
		goto fail;
	}
	t->mm=mm;
	t->user_entry=entry;
	t->user_stack=sp;
	t->scope=TASK_USER;
	/*
	 * A process created from scratch has no parent to inherit descriptors
	 * from, so it gets a fresh table with the three standard streams
	 * attached to the console. A forked child never reaches here: it takes
	 * a copy of its parent's table instead.
	 */
	if(unlikely(!(t->files=fdtable_new()))){
		r=SETERR(ENOMEM);
		log_error("cannot create a descriptor table: %s",strerr);
		goto fail;
	}
	if(unlikely((r=fd_open_std())!=0))
		log_warn("cannot open the standard streams: %s",strerror(r));
	if(unlikely((r=file_open(NULL,&root,"/",FILE_PATH|FILE_DIR))!=0)){
		log_error("cannot open the working directory: %s",strerror(r));
		goto fail;
	}
	t->cwd=root;
	if(unlikely(!(t->signals=signal_state_new()))){
		r=SETERR(ENOMEM);
		log_error("cannot create the signal state: %s",strerr);
		goto fail;
	}
	log_verb(
		"%s entry 0x%"FMT_HN" stack 0x%"FMT_HN,
		info->path,entry,sp
	);
	sched_lock_acquire();
	t->cmdline=task_cmdline,t->cmdline_len=task_cmdline_len;
	sched_lock_release();
	task_cmdline=NULL;
	mm_dump(mm);
	user_start_info_free(info);
	/*
	 * Install the address space on this cpu before leaving. The scheduler
	 * does this on every switch, but nothing has switched since t->mm was
	 * set, so the first entry has to do it itself.
	 */
	mm_activate(mm);
	arch_enter_user(entry,sp);
	fail:
	free(task_cmdline);
	if(t&&t->mm==mm)t->mm=NULL;
	mm_unref(mm);
	user_start_info_free(info);
	return r;
}

intn_t task_execve(const char*path,char*const argv[],char*const envp[]){
	int r;
	char*name,*oldname,*cmdline=NULL,*oldcmdline;
	size_t cmdline_len=0;
	const char*base;
	uintn_t entry=0,sp=0;
	mm_struct*old,*mm=NULL;
	task*t=task_current();
	if(unlikely(!t||!t->mm||!t->trap_ctx||!path||!path[0]))return -EINVAL;
	if(unlikely(!(mm=mm_new())))return -ENOMEM;
	if(unlikely((r=elf_load_path(path,mm,&entry))!=0))goto fail;
	if(unlikely((r=elf_setup_stack_args(mm,&sp,argv,envp))!=0))goto fail;
	if(unlikely((r=signal_setup_mm(mm))!=0))goto fail;
	if(unlikely(!(cmdline=flatten_strings(argv,&cmdline_len)))){
		r=SETERR(errno?:ENOMEM);
		goto fail;
	}
	base=strrchr(path,'/');
	base=base&&base[1]?base+1:path;
	if(unlikely(!(name=strdup(base)))){
		r=SETERR(ENOMEM);
		goto fail;
	}
	sched_lock_acquire();
	old=t->mm;
	t->mm=mm;
	oldname=t->name;
	t->name=name;
	oldcmdline=t->cmdline;
	t->cmdline=cmdline,t->cmdline_len=cmdline_len;
	sched_lock_release();
	t->user_entry=entry;
	t->user_stack=sp;
	free(oldname);
	free(oldcmdline);
	fdtable_close_exec(t->files);
	signal_state_exec(t->signals);
	/* The exec syscall returns into the new image, not to its old caller. */
	user_context_exec(t->trap_ctx,entry,sp);
	mm_activate(mm);
	mm_unref(old);
	log_verbose("task %"FMT_64" exec %s at 0x%"FMT_HN,t->pid,path,entry);
	return (intn_t)sp;
	fail:
	free(cmdline);
	mm_unref(mm);
	return -r;
}

static task*user_task_create_args_common(
	const char*name,const char*path,char*const argv[],char*const envp[],
	bool is_init
){
	task*t;
	user_start_info*info;
	if(unlikely(!path))EPRET(EINVAL);
	if(unlikely(!(info=zalloc(sizeof(user_start_info)))))EPRET(ENOMEM);
	strlcpy(info->path,path,sizeof(info->path));
	if(unlikely(!(info->argv=copy_strings(argv))))goto fail;
	if(unlikely(!(info->envp=copy_strings(envp))))goto fail;
	/*
	 * Created joinable, so a caller that wants to wait for the process can.
	 * user_task_run() detaches it for the fire and forget case.
	 */
	if(unlikely(!(t=task_create_kernel_ex(
		name?:"user",user_task_entry,info,
		TASK_PRIORITY_DEFAULT,false
	)))){
		user_start_info_free(info);
		return NULL;
	}
	if(is_init){
		/*
		 * The normal allocator permanently skips PID 1. This task has not
		 * entered the scheduler list yet, so its process identity can be
		 * installed atomically before any other CPU can observe it.
		 */
		t->pid=1;
		t->ppid=0;
		t->pgid=1;
		t->sid=1;
	}
	return t;
	fail:
	user_start_info_free(info);
	return NULL;
}

task*user_task_create_args(
	const char*name,const char*path,char*const argv[],char*const envp[]
){
	return user_task_create_args_common(name,path,argv,envp,false);
}

task*user_task_create_init_args(
	const char*name,const char*path,char*const argv[],char*const envp[]
){
	return user_task_create_args_common(name,path,argv,envp,true);
}

task*user_task_create(const char*name,const char*path){
	char*argv[]={(char*)path,NULL};
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	return user_task_create_args(name,path,argv,envp);
}

int user_task_run(const char*name,const char*path){
	int r;
	task*t;
	if(unlikely(!(t=user_task_create(name,path))))RET(errno?:ENOMEM);
	task_detach(t);
	if(unlikely((r=task_start(t))!=0))RET(r);
	return 0;
}

/*
 * Body of a forked child. It resumes from the trap frame its parent was in
 * when it called fork, with its return register already set to 0, so it returns
 * the syscall exactly as the parent does.
 */
static int fork_child_entry(void*arg){
	cpu_context ctx;
	task*t=task_current();
	if(unlikely(!arg))return -EINVAL;
	// take a private copy so the heap block can go before we leave for user mode
	memcpy(&ctx,arg,sizeof(ctx));
	free(arg);
	if(unlikely(!t||!t->mm))return -EINVAL;
	/*
	 * Everything below drops to user mode with whatever this context says, so a
	 * corrupted one turns into an unexplained fault at some random address
	 * with nothing to trace it back to. Check it while its provenance is
	 * still obvious.
	 */
	user_context_validate(t,&ctx);
	mm_activate(t->mm);
	/*
	 * This path returns to user mode without going through trap_handler, so the
	 * work that normally happens on the way out has to happen here: a
	 * signal posted to the child before it ever ran would otherwise not be
	 * delivered until its next trap.
	 */
	signal_deliver(&ctx);
	arch_user_return(&ctx);
	return 0;
}

intn_t task_fork(void){
	int r;
	char*cmdline;
	pid_t pid;
	task*parent=task_current(),*child;
	cpu_context*saved;
	mm_struct*mm;
	if(unlikely(!parent||!parent->mm))return -EINVAL;
	// only a task that is inside a syscall has a frame to duplicate
	if(unlikely(!parent->trap_ctx))return -EINVAL;
	if(unlikely(!(cmdline=malloc(parent->cmdline_len?:1))))return -ENOMEM;
	if(parent->cmdline_len)memcpy(cmdline,parent->cmdline,parent->cmdline_len);
	else cmdline[0]=0;
	if(unlikely(!(saved=mm_mem_alloc(sizeof(cpu_context))))){
		free(cmdline);
		return -ENOMEM;
	}
	/*
	 * Only the part the exception vector actually built is meaningful.
	 * cpu_context is padded out to 2 KiB, but an exception frame contains only
	 * its header and the active architecture's registers. Copying the padded
	 * size would read beyond the frame into the kernel stack above it.
	 */
	memzero(saved,sizeof(cpu_context));
	memcpy(saved,parent->trap_ctx,CPU_CONTEXT_FRAME_SIZE);
	// this is what makes fork return 0 in the child and a pid in the parent
	user_context_set_fork_result(saved);
	if(unlikely(!(mm=mm_clone(parent->mm)))){
		free(cmdline);
		mm_mem_free(saved);
		return -ENOMEM;
	}
	child=task_create_kernel_ex(
		parent->name?:"forked",fork_child_entry,saved,
		parent->priority,false
	);
	if(unlikely(!child)){
		free(cmdline);
		mm_unref(mm);
		mm_mem_free(saved);
		return -ENOMEM;
	}
	child->mm=mm;
	child->cmdline=cmdline,child->cmdline_len=parent->cmdline_len;
	child->scope=TASK_USER;
	child->user_entry=parent->user_entry;
	child->user_stack=parent->user_stack;
	child->ppid=parent->pid;
	child->pgid=parent->pgid;
	child->sid=parent->sid;
	child->cwd=parent->cwd?file_ref(parent->cwd):NULL;
	/*
	 * The child gets its own table of descriptors pointing at its
	 * parent's open file descriptions, so the two share a position per
	 * open file but close independently.
	 */
	if(unlikely(!(child->files=fdtable_clone(parent->files)))){
		child->mm=NULL;
		mm_unref(mm);
		task_free(child);
		mm_mem_free(saved);
		return -ENOMEM;
	}
	/*
	 * Handlers and the blocked mask are inherited; the pending set is not,
	 * because a signal sent to the parent was sent to the parent.
	 */
	if(unlikely(!(child->signals=signal_state_clone(parent->signals)))){
		child->mm=NULL;
		mm_unref(mm);
		task_free(child);
		mm_mem_free(saved);
		return -ENOMEM;
	}
	/*
	 * Read the pid before starting it. The child is detached, so from the
	 * moment task_start() queues it another cpu may run it to completion
	 * and let the reaper free it; touching child at all after that reads
	 * memory that has been handed back to the allocator.
	 */
	pid=child->pid;
	if(unlikely((r=task_start(child))!=0)){
		child->mm=NULL;
		mm_unref(mm);
		task_free(child);
		mm_mem_free(saved);
		return -r;
	}
	log_verbose("task %"FMT_64" forked into %"FMT_64,parent->pid,pid);
	return (intn_t)pid;
}
