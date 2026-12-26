/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "task-objects"
#include<defines.h>
#include<errno.h>
#include<sys/types.h>
#include<sys/stat.h>
#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/mm/memory.h>
#include<kernel/task/elf_load.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include<kernel/soc/cpu.h>

#define TASK_PATH "/kernel/task"
#define TASK_PAGE_MAX 64
#define TASK_NAME_MAX 16
#define TASK_MEMORY_MAX 65536
#define TASK_COMMAND_LINE_MAX EXEC_ARG_BYTES_MAX

enum{
	TASK_ROOT_PROP_COUNT,TASK_ROOT_PROP_GENERATION,TASK_ROOT_PROP_CAPABILITIES,
};

enum{
	TASK_PROP_IDENTITY,TASK_PROP_COMM,TASK_PROP_COMMAND_LINE,
	TASK_PROP_COMMAND_LINE_INFO,TASK_PROP_CREDENTIALS,TASK_PROP_STATE,
	TASK_PROP_ACCOUNTING,TASK_PROP_MAPS,TASK_PROP_MOUNTS,
	TASK_PROP_REGISTERS,TASK_PROP_GENERATION,TASK_PROP_CAPABILITIES,
};

typedef struct task_view{
	kobject_bus*bus;
	pid_t pid;
	uint64_t start_ns,instance;
	uint64_t published_generation;
	struct task_view*next;
	/* The one sync refreshing it, which alone may unregister it meanwhile. */
	bool refreshing,fresh,stale;
	struct task_view*refresh_next;
}task_view;

static task_view*task_views;
static mutex task_views_lock=mutex_initiator("task-objects");
static kobject_bus*task_root;
static ipcbus_kchannel*task_events;
static uint64_t task_root_generation=1;
static bool task_objects_ready;
static void(*task_mm_test_hook)(void*);
static void*task_mm_test_priv;
static void(*task_cmdline_test_hook)(void*);
static void*task_cmdline_test_priv;
static void(*task_maps_test_hook)(void*);
static void*task_maps_test_priv;

void task_objects_test_set_mm_hook(void(*hook)(void*),void*priv){
	task_mm_test_hook=hook;
	task_mm_test_priv=priv;
}

void task_objects_test_set_cmdline_hook(void(*hook)(void*),void*priv){
	task_cmdline_test_hook=hook;
	task_cmdline_test_priv=priv;
}

/* Test hook: run between a Maps snapshot and its current-mm recheck. */
void task_objects_test_set_maps_hook(void(*hook)(void*),void*priv){
	task_maps_test_hook=hook;
	task_maps_test_priv=priv;
}

static void task_views_sync(void);
static void task_views_workfn(work_struct*work);
static DECLARE_DELAYED_WORK(task_views_work,task_views_workfn);

/* The caller's PID namespace, borrowed when it is the initial one. */
static int task_read_namespace(
	const ipcbus_kread*read,pid_namespace**out
){
	pid_namespace*ns=NULL;
	nsproxy*proxy=NULL;
	task*caller;
	if(unlikely(!out))return EINVAL;
	*out=NULL;
	if(!read||read->kernel){
		*out=pid_ns_initial();
		return 0;
	}
	if(!read->pid)return EINVAL;
	if(!(caller=task_find_get(read->pid)))return ESRCH;
	proxy=task_nsproxy_get(caller);
	task_put(caller);
	if(proxy&&proxy->ns[NS_PID])
		ns=container_of(ns_get(proxy->ns[NS_PID]),pid_namespace,ns);
	nsproxy_put(proxy);
	*out=ns?:pid_ns_initial();
	return 0;
}

static void task_namespace_put(pid_namespace*ns){
	if(ns&&ns!=pid_ns_initial())ns_put(&ns->ns);
}

static bool task_visible_in(task*t,pid_namespace*ns){
	return t&&ns&&task_pid_nr(t,ns)!=0;
}

/* Under sched_lock: a task's names end with its exit, zombie or being gone. */
static bool task_gone(task*t){
	bool gone;
	sched_lock_acquire();
	gone=t->exiting||t->state==TASK_ZOMBIE||t->state==TASK_DEAD;
	sched_lock_release();
	return gone;
}

static const char*task_state_string(task_state state){
	switch(state){
		case TASK_RUNNING:return "running";
		case TASK_UNINTERRUPT:return "uninterruptible";
		case TASK_SLEEP:return "sleeping";
		case TASK_NEW:return "new";
		case TASK_READY:return "ready";
		case TASK_STOPPED:return "stopped";
		case TASK_ZOMBIE:return "zombie";
		case TASK_DEAD:return "dead";
		default:return "unknown";
	}
}

/*
 * The address space authorized for this read. The reference pins the mm
 * that was checked, so an exec between the check and the copy cannot swap
 * in a different, more privileged address space.
 */
static mm_struct*task_access_mm(const ipcbus_kread*read,task*t,int*r){
	mm_struct*mm=NULL;
	if(r)*r=0;
	if(!read||read->kernel)return task_mm_ref(t);
	int result=task_ptrace_mm_get_as(t,TASK_PTRACE_REALCREDS,&read->ptrace,&mm);
	if(r)*r=result;
	return mm;
}

static bool task_mm_current(task*t,mm_struct*mm){
	bool current;
	if(!t||!mm)return false;
	sched_lock_acquire();
	current=t->mm==mm;
	sched_lock_release();
	return current;
}

static task*task_view_get(task_view*view,pid_namespace*ns){
	task*t=task_find_start(view->pid,view->start_ns);
	if(!t)return NULL;
	if(!task_visible_in(t,ns)){
		task_put(t);
		return NULL;
	}
	return t;
}

static void task_write_identity(ipcbus_writer*w,task*t,pid_namespace*ns){
	pid_t pid,tgid,ppid,sid,pgid;
	uint64_t start,instance;
	sched_lock_acquire();
	pid=(pid_t)task_pid_nr(t,ns),tgid=(pid_t)task_tgid_nr(t,ns);
	ppid=t->ppid,sid=t->sid,pgid=t->pgid;
	start=t->start_ns,instance=t->instance;
	sched_lock_release();
	if(ppid>0){
		task*parent=task_find_get(ppid);
		if(parent){
			ppid=(pid_t)task_pid_nr(parent,ns);
			task_put(parent);
		}else ppid=0;
	}
	if(sid>0){
		task*leader=task_find_get(sid);
		if(leader){
			sid=(pid_t)task_pid_nr(leader,ns);
			task_put(leader);
		}else sid=0;
	}
	if(pgid>0){
		task*leader=task_find_get(pgid);
		if(leader){
			pgid=(pid_t)task_pid_nr(leader,ns);
			task_put(leader);
		}else pgid=0;
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"pid");ipcbus_write_int(w,pid);
	ipcbus_write_key(w,"tgid");ipcbus_write_int(w,tgid);
	ipcbus_write_key(w,"ppid");ipcbus_write_int(w,ppid);
	ipcbus_write_key(w,"sid");ipcbus_write_int(w,sid);
	ipcbus_write_key(w,"pgid");ipcbus_write_int(w,pgid);
	ipcbus_write_key(w,"start_ns");ipcbus_write_int(w,start);
	ipcbus_write_key(w,"instance");ipcbus_write_int(w,instance);
	ipcbus_write_map_end(w);
}

static int task_write_comm(ipcbus_writer*w,task*t){
	char name[TASK_NAME_MAX];
	sched_lock_acquire();
	strlcpy(name,t->name?:"",sizeof(name));
	sched_lock_release();
	return ipcbus_write_string(w,name);
}

static int task_cmdline_snapshot(task*t,char**out,size_t*len){
	size_t needed=0,got=0;
	char*buffer=NULL;
	int r;
	if(unlikely(!t||!out||!len))return EINVAL;
	*out=NULL,*len=0;
	if((r=task_cmdline_copy(t->pid,NULL,0,&needed)))return r;
	if(needed>TASK_COMMAND_LINE_MAX)return EMSGSIZE;
	if(!(buffer=kvmalloc(needed?:1)))return ENOMEM;
	if((r=task_cmdline_copy(t->pid,buffer,needed,&got))){
		kvfree(buffer);
		return r;
	}
	if(task_cmdline_test_hook)task_cmdline_test_hook(task_cmdline_test_priv);
	*out=buffer,*len=got;
	return 0;
}

static int task_write_command_line(ipcbus_writer*w,task*t){
	char*data=NULL;
	size_t len=0;
	int r=task_cmdline_snapshot(t,&data,&len);
	if(r)return r;
	r=ipcbus_write_blob(w,data,len);
	kvfree(data);
	return r;
}

static int task_write_command_line_info(ipcbus_writer*w,task*t){
	size_t len;
	sched_lock_acquire();
	len=t->cmdline_len;
	sched_lock_release();
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,task_generation(t));
	ipcbus_write_key(w,"bytes");ipcbus_write_int(w,len);
	ipcbus_write_map_end(w);
	return 0;
}

static void task_write_credentials(ipcbus_writer*w,task*t){
	uid_t uid,euid,suid,fsuid;
	gid_t gid,egid,sgid,fsgid;
	uint32_t ngroups;
	uint8_t role;
	char role_unit[64];
	gid_t groups[TASK_NGROUPS];
	sched_lock_acquire();
	uid=t->uid,euid=t->euid,suid=t->suid,fsuid=t->fsuid;
	gid=t->gid,egid=t->egid,sgid=t->sgid,fsgid=t->fsgid;
	ngroups=MIN(t->ngroups,TASK_NGROUPS);
	memcpy(groups,t->groups,ngroups*sizeof(groups[0]));
	role=t->aux_role;
	strlcpy(role_unit,t->aux_role_unit,sizeof(role_unit));
	sched_lock_release();
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"uid");ipcbus_write_int(w,uid);
	ipcbus_write_key(w,"euid");ipcbus_write_int(w,euid);
	ipcbus_write_key(w,"suid");ipcbus_write_int(w,suid);
	ipcbus_write_key(w,"fsuid");ipcbus_write_int(w,fsuid);
	ipcbus_write_key(w,"gid");ipcbus_write_int(w,gid);
	ipcbus_write_key(w,"egid");ipcbus_write_int(w,egid);
	ipcbus_write_key(w,"sgid");ipcbus_write_int(w,sgid);
	ipcbus_write_key(w,"fsgid");ipcbus_write_int(w,fsgid);
	ipcbus_write_key(w,"groups");ipcbus_write_array_begin(w);
	for(uint32_t i=0;i<ngroups;i++)ipcbus_write_int(w,groups[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"role");ipcbus_write_int(w,role);
	ipcbus_write_key(w,"role_unit");ipcbus_write_string(w,role_unit);
	ipcbus_write_map_end(w);
}

static void task_write_state(ipcbus_writer*w,task*t){
	task_state state;
	int priority,nice=0,cpu=-1,exit_code=0;
	bool have_exit=false;
	sched_lock_acquire();
	state=t->state;
	priority=t->priority;
	nice=t->nice_value;
	if(t->oncpu)cpu=(int)t->oncpu->index;
	if(t->state==TASK_ZOMBIE||t->state==TASK_DEAD){
		exit_code=t->exit_code;
		have_exit=true;
	}
	sched_lock_release();
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"state");ipcbus_write_string(w,task_state_string(state));
	ipcbus_write_key(w,"threads");ipcbus_write_int(w,task_thread_count(t));
	ipcbus_write_key(w,"priority");ipcbus_write_int(w,priority);
	ipcbus_write_key(w,"nice");ipcbus_write_int(w,nice);
	ipcbus_write_key(w,"cpu");
	if(cpu>=0)ipcbus_write_int(w,cpu);else ipcbus_write_null(w);
	ipcbus_write_key(w,"exit_code");
	if(have_exit)ipcbus_write_int(w,exit_code);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
}

static void task_write_accounting(ipcbus_writer*w,task*t){
	uint64_t rss=0,vsize=0;
	uint64_t runtime=task_runtime_milliseconds(t);
	mm_struct*mm=task_mm_ref(t);
	if(mm){
		spinlock_lock(&mm->lock);
		rss=(uint64_t)mm->mapped_pages*PAGE_SIZE;
		vsize=(uint64_t)mm->total_vm*PAGE_SIZE;
		spinlock_unlock(&mm->lock);
		mm_unref(mm);
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,system_sample_ns());
	ipcbus_write_key(w,"runtime_ns");ipcbus_write_int(w,runtime>UINT64_MAX/1000000ULL?UINT64_MAX:runtime*1000000ULL);
	ipcbus_write_key(w,"user_ns");ipcbus_write_null(w);
	ipcbus_write_key(w,"system_ns");ipcbus_write_null(w);
	ipcbus_write_key(w,"rss_bytes");ipcbus_write_int(w,rss);
	ipcbus_write_key(w,"vsize_bytes");ipcbus_write_int(w,vsize);
	ipcbus_write_key(w,"minor_faults");ipcbus_write_null(w);
	ipcbus_write_key(w,"major_faults");ipcbus_write_null(w);
	ipcbus_write_map_end(w);
}

static void task_write_map_row(ipcbus_writer*w,const task_map_record*record){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"start");ipcbus_write_blob(w,&record->start,sizeof(record->start));
	ipcbus_write_key(w,"end");ipcbus_write_blob(w,&record->end,sizeof(record->end));
	ipcbus_write_key(w,"read");ipcbus_write_bool(w,record->prot&VM_READ);
	ipcbus_write_key(w,"write");ipcbus_write_bool(w,record->prot&VM_WRITE);
	ipcbus_write_key(w,"execute");ipcbus_write_bool(w,record->prot&VM_EXEC);
	ipcbus_write_key(w,"shared");ipcbus_write_bool(w,record->flags&VM_SHARED);
	ipcbus_write_key(w,"offset_bytes");ipcbus_write_int(w,record->offset);
	ipcbus_write_key(w,"major");ipcbus_write_int(w,major(record->dev));
	ipcbus_write_key(w,"minor");ipcbus_write_int(w,minor(record->dev));
	ipcbus_write_key(w,"inode");ipcbus_write_int(w,record->ino);
	ipcbus_write_key(w,"path");
	if(record->path[0])ipcbus_write_string(w,record->path);
	else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
}

static int task_write_maps(ipcbus_writer*w,task*t,const ipcbus_kread*read){
	task_map_record*rows=NULL;
	size_t count=0;
	uint64_t generation=0;
	int r=0;
	mm_struct*mm=task_access_mm(read,t,&r);
	if(!mm)return r?:ESRCH;
	r=task_maps_snapshot_mm(mm,&rows,&count,&generation);
	if(!r&&task_maps_test_hook)task_maps_test_hook(task_maps_test_priv);
	if(!r&&!task_mm_current(t,mm))r=ESTALE;
	mm_unref(mm);
	if(r){task_maps_rows_free(rows);return r;}
	ipcbus_writer measure;
	const void*data;
	size_t len;
	ipcbus_writer_init(&measure,NULL,0);
	ipcbus_write_array_begin(&measure);
	for(size_t i=0;i<count;i++)task_write_map_row(&measure,&rows[i]);
	ipcbus_write_array_end(&measure);
	size_t bytes=0;
	if(!ipcbus_writer_finish(&measure,&data,&len))bytes=len;
	ipcbus_writer_fini(&measure);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,generation);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
	ipcbus_write_key(w,"bytes");ipcbus_write_int(w,bytes);
	ipcbus_write_map_end(w);
	task_maps_rows_free(rows);
	return 0;
}

static int task_write_mounts(ipcbus_writer*w,task*t){
	uint64_t id,instance;
	char name[32],path[IPCBUS_PATH_MAX];
	int r=filesystem_mount_namespace_of_task(t->pid,t->start_ns,&id);
	if(r)return r;
	instance=filesystem_mount_namespace_instance(id);
	if(!instance)return ENODEV;
	snprintf(name,sizeof(name),"%llu",(unsigned long long)id);
	if((r=kobject_bus_path(path,sizeof(path),"/kernel/mounts",name))!=0)return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"path");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"instance");ipcbus_write_int(w,instance);
	ipcbus_write_map_end(w);
	return 0;
}

static int task_write_registers(ipcbus_writer*w,task*t){
	cpu_context ctx;
	int r=task_user_frame_get(t,&ctx);
	if(r)return r;
#if defined(HAVE_cpu_context_aarch64)
	if(ctx.arch!=ARCH_ARM64)return ENOTSUP;
	const cpu_context_aarch64*cpu=&ctx.arm64;
	char key[16];
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"arch");ipcbus_write_string(w,"aarch64");
	ipcbus_write_key(w,"word_bits");ipcbus_write_int(w,64);
	ipcbus_write_key(w,"stopped");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"registers");ipcbus_write_map_begin(w);
	for(unsigned i=0;i<31;i++){
		snprintf(key,sizeof(key),"x%u",i);
		ipcbus_write_key(w,key);
		ipcbus_write_blob(w,&cpu->gregs[i],sizeof(cpu->gregs[i]));
	}
	ipcbus_write_key(w,"sp");ipcbus_write_blob(w,&cpu->sp,sizeof(cpu->sp));
	ipcbus_write_key(w,"pc");ipcbus_write_blob(w,&cpu->elr,sizeof(cpu->elr));
	ipcbus_write_key(w,"pstate");ipcbus_write_blob(w,&cpu->spsr,sizeof(cpu->spsr));
	ipcbus_write_map_end(w);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,system_sample_ns());
	ipcbus_write_map_end(w);
	return 0;
#elif defined(HAVE_cpu_context_x86_64)
	if(ctx.arch!=ARCH_X86_64)return ENOTSUP;
	const cpu_context_x86_64*cpu=&ctx.x86_64;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"arch");ipcbus_write_string(w,"x86_64");
	ipcbus_write_key(w,"word_bits");ipcbus_write_int(w,64);
	ipcbus_write_key(w,"stopped");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"registers");ipcbus_write_map_begin(w);
#define WRITE_REG(reg) \
	do{ipcbus_write_key(w,#reg);ipcbus_write_blob(w,&cpu->reg,sizeof(cpu->reg));}while(0)
	WRITE_REG(rax);WRITE_REG(rbx);WRITE_REG(rcx);WRITE_REG(rdx);
	WRITE_REG(rsi);WRITE_REG(rdi);WRITE_REG(rbp);WRITE_REG(rsp);
	WRITE_REG(r8);WRITE_REG(r9);WRITE_REG(r10);WRITE_REG(r11);
	WRITE_REG(r12);WRITE_REG(r13);WRITE_REG(r14);WRITE_REG(r15);
	WRITE_REG(rip);WRITE_REG(rflags);WRITE_REG(cs);WRITE_REG(ss);
#undef WRITE_REG
	ipcbus_write_map_end(w);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,system_sample_ns());
	ipcbus_write_map_end(w);
	return 0;
#elif defined(HAVE_cpu_context_arm)
	if(ctx.arch!=ARCH_ARM)return ENOTSUP;
	const cpu_context_arm*cpu=&ctx.arm;
	char key[16];
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"arch");ipcbus_write_string(w,"arm");
	ipcbus_write_key(w,"word_bits");ipcbus_write_int(w,32);
	ipcbus_write_key(w,"stopped");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"registers");ipcbus_write_map_begin(w);
	for(unsigned i=0;i<13;i++){
		snprintf(key,sizeof(key),"r%u",i);
		ipcbus_write_key(w,key);ipcbus_write_blob(w,&cpu->gregs[i],sizeof(cpu->gregs[i]));
	}
	ipcbus_write_key(w,"sp");ipcbus_write_blob(w,&cpu->sp,sizeof(cpu->sp));
	ipcbus_write_key(w,"lr");ipcbus_write_blob(w,&cpu->lr,sizeof(cpu->lr));
	ipcbus_write_key(w,"pc");ipcbus_write_blob(w,&cpu->pc,sizeof(cpu->pc));
	ipcbus_write_key(w,"cpsr");ipcbus_write_blob(w,&cpu->cpsr,sizeof(cpu->cpsr));
	ipcbus_write_map_end(w);
	ipcbus_write_key(w,"sample_ns");ipcbus_write_int(w,system_sample_ns());
	ipcbus_write_map_end(w);
	return 0;
#else
	(void)w;
	return ENOTSUP;
#endif
}

static void task_write_capabilities(ipcbus_writer*w){
	static const char*const properties[]={
		"Identity","Comm","CommandLine","CommandLineInfo","Credentials",
		"State","Accounting","Maps","Mounts","Registers","Generation",
		"Capabilities",
	};
	static const char*const methods[]={"Snapshot","ReadMemory","Signal","SetComm"};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(methods);i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static int task_property_read(
	ipcbus_writer*w,const ipcbus_kread*read,void*data,unsigned id
){
	task_view*view=data;
	pid_namespace*ns=NULL;
	task*t;
	int r=0;
	if((r=task_read_namespace(read,&ns)))return r;
	t=task_view_get(view,ns);
	if(!t){r=ESRCH;goto out;}
	switch(id){
		case TASK_PROP_IDENTITY:task_write_identity(w,t,ns);break;
		case TASK_PROP_COMM:r=task_write_comm(w,t);break;
		case TASK_PROP_COMMAND_LINE:r=task_write_command_line(w,t);break;
		case TASK_PROP_COMMAND_LINE_INFO:r=task_write_command_line_info(w,t);break;
		case TASK_PROP_CREDENTIALS:task_write_credentials(w,t);break;
		case TASK_PROP_STATE:task_write_state(w,t);break;
		case TASK_PROP_ACCOUNTING:task_write_accounting(w,t);break;
		case TASK_PROP_MAPS:r=task_write_maps(w,t,read);break;
		case TASK_PROP_MOUNTS:r=task_write_mounts(w,t);break;
		case TASK_PROP_REGISTERS:{
			mm_struct*mm=NULL;
			if(read&&!read->kernel){
				mm=task_access_mm(read,t,&r);
				if(!mm){r=r?:ESRCH;break;}
			}
			task_state state;
			sched_lock_acquire();
			state=t->state;
			sched_lock_release();
			if(state!=TASK_STOPPED){mm_unref(mm);r=EBUSY;break;}
			if(!mm&&!(mm=task_access_mm(read,t,&r))){r=r?:ESRCH;break;}
			r=task_write_registers(w,t);
			if(!r&&!task_mm_current(t,mm))r=ESTALE;
			mm_unref(mm);
		}break;
		case TASK_PROP_GENERATION:ipcbus_write_int(w,task_generation(t));break;
		case TASK_PROP_CAPABILITIES:task_write_capabilities(w);break;
		default:r=EINVAL;
	}
	task_put(t);
out:
	task_namespace_put(ns);
	return r;
}

static const kobject_bus_property task_properties[]={
#define TPROP(_name,_type,_id) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.mode=0444,.lazy=true,.get_cred=task_property_read}
	TPROP("Identity",MAP,TASK_PROP_IDENTITY),
	TPROP("Comm",STRING,TASK_PROP_COMM),
	TPROP("CommandLine",BLOB,TASK_PROP_COMMAND_LINE),
	TPROP("CommandLineInfo",MAP,TASK_PROP_COMMAND_LINE_INFO),
	TPROP("Credentials",MAP,TASK_PROP_CREDENTIALS),
	TPROP("State",MAP,TASK_PROP_STATE),
	TPROP("Accounting",MAP,TASK_PROP_ACCOUNTING),
	TPROP("Maps",MAP,TASK_PROP_MAPS),
	TPROP("Mounts",MAP,TASK_PROP_MOUNTS),
	TPROP("Registers",MAP,TASK_PROP_REGISTERS),
	TPROP("Generation",INTEGER,TASK_PROP_GENERATION),
	TPROP("Capabilities",MAP,TASK_PROP_CAPABILITIES),
};

static int task_request_start(ipcbus_view request,uint64_t*start){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(request,"start_ns"),&value)||value<=0)
		return -EINVAL;
	*start=(uint64_t)value;
	return 0;
}

static int task_method_target(
	task_view*view,uint64_t start,pid_namespace*ns,task**out
){
	if(start!=view->start_ns)return -ESTALE;
	task*t=task_view_get(view,ns);
	if(!t)return -ESRCH;
	*out=t;
	return 0;
}

static int task_snapshot_method(ipcbus_kcall*call,void*data){
	task_view*view=data;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	const char*property=ipcbus_view_string(ipcbus_view_get(request,"property"),NULL);
	if(!property)return -EINVAL;
	uint64_t start=0,wanted=0;
	int have=0;
	if(task_request_start(request,&start))return -EINVAL;
	ipcbus_view gen=ipcbus_view_get(request,"generation");
	if(gen.at&&!ipcbus_view_is_null(gen)){
		int64_t value;
		if(!ipcbus_view_int(gen,&value)||value<0)return -EINVAL;
		wanted=(uint64_t)value,have=1;
	}
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"property")&&strcmp(key,"generation")&&strcmp(key,"start_ns")))
			return -EINVAL;
	}
	ipcbus_kread read={0};
	ipcbus_kcall_read(call,&read);
	pid_namespace*ns=NULL;
	int r=task_read_namespace(&read,&ns);
	if(r)return -r;
	task*t=NULL;
	r=task_method_target(view,start,ns,&t);
	if(r){task_namespace_put(ns);return r;}
	task_namespace_put(ns);
	if(!strcmp(property,"Maps")){
		mm_struct*mm=task_access_mm(&read,t,&r);
		if(!mm){r=r?:ESRCH;goto out;}
		uint64_t generation;
		task_map_record*rows=NULL;
		size_t count=0;
		r=task_maps_snapshot_mm(mm,&rows,&count,&generation);
		if(!r&&task_maps_test_hook)task_maps_test_hook(task_maps_test_priv);
		if(!r&&!task_mm_current(t,mm))r=ESTALE;
		mm_unref(mm);
		if(r){task_maps_rows_free(rows);goto out;}
		if(have&&wanted!=generation){task_maps_rows_free(rows);r=EAGAIN;goto out;}
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_array_begin(&w);
		for(size_t i=0;i<count;i++)task_write_map_row(&w,&rows[i]);
		ipcbus_write_array_end(&w);
		task_maps_rows_free(rows);
		r=kobject_bus_reply(call,&w);
		ipcbus_writer_fini(&w);
	}else if(!strcmp(property,"CommandLine")){
		char*bytes=NULL;
		size_t len=0;
		if(!(r=task_cmdline_snapshot(t,&bytes,&len))){
			ipcbus_writer w;
			ipcbus_writer_init(&w,NULL,0);
			ipcbus_write_blob(&w,bytes,len);
			r=kobject_bus_reply(call,&w);
			ipcbus_writer_fini(&w);
		}
		kvfree(bytes);
	}else if(!strcmp(property,"Registers")){
		mm_struct*mm=task_access_mm(&read,t,&r);
		task_state state;
		if(!mm){r=r?:ESRCH;goto out;}
		sched_lock_acquire();
		state=t->state;
		sched_lock_release();
		if(state!=TASK_STOPPED)r=EBUSY;
		else{
			ipcbus_writer w;
			ipcbus_writer_init(&w,NULL,0);
			if(!(r=task_write_registers(&w,t))){
				if(task_mm_current(t,mm))r=kobject_bus_reply(call,&w);
				else r=ESTALE;
			}
			ipcbus_writer_fini(&w);
		}
		mm_unref(mm);
	}else r=ENOENT;
out:
	task_put(t);
	return r?-r:0;
}

static int task_read_memory_method(ipcbus_kcall*call,void*data){
	task_view*view=data;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	uint64_t start=0;
	if(task_request_start(request,&start))return -EINVAL;
	size_t blob_len=0;
	const void*blob=ipcbus_view_blob(ipcbus_view_get(request,"address"),&blob_len);
	int64_t length;
	if(!blob||blob_len!=sizeof(uintn_t))return -EINVAL;
	uintn_t address;
	memcpy(&address,blob,sizeof(address));
	if(!ipcbus_view_int(ipcbus_view_get(request,"length"),&length)||length<0||
		length>TASK_MEMORY_MAX)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"start_ns")&&strcmp(key,"address")&&strcmp(key,"length")))
			return -EINVAL;
	}
	ipcbus_kread read={0};
	ipcbus_kcall_read(call,&read);
	pid_namespace*ns=NULL;
	int r=task_read_namespace(&read,&ns);
	if(r)return -r;
	task*t=NULL;
	r=task_method_target(view,start,ns,&t);
	task_namespace_put(ns);
	if(r)return r;
	if(task_mm_test_hook)task_mm_test_hook(task_mm_test_priv);
	mm_struct*mm=task_access_mm(&read,t,&r);
	if(!mm){r=r?:ESRCH;goto out;}
	uint8_t*buffer=kvmalloc((size_t)length?:1);
	if(!buffer){mm_unref(mm);r=ENOMEM;goto out;}
	size_t done=0;
	while(done<(size_t)length){
		uintn_t at=address+done;
		size_t chunk=MIN((size_t)length-done,PAGE_SIZE-(at&(PAGE_SIZE-1)));
		if(mm_copy_from_user(mm,buffer+done,at,chunk))break;
		done+=chunk;
	}
	if(!task_mm_current(t,mm))r=ESTALE;
	mm_unref(mm);
	if(r){kvfree(buffer);goto out;}
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"bytes");ipcbus_write_blob(&w,buffer,done);
	ipcbus_write_key(&w,"completed_bytes");ipcbus_write_int(&w,done);
	ipcbus_write_map_end(&w);
	kvfree(buffer);
	if(!done&&length)r=EIO;
	if(!r)r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
out:
	task_put(t);
	return r?-r:0;
}

static int task_signal_method(ipcbus_kcall*call,void*data){
	task_view*view=data;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	uint64_t start=0;
	if(task_request_start(request,&start))return -EINVAL;
	int64_t signal;
	if(!ipcbus_view_int(ipcbus_view_get(request,"signal"),&signal)||
		signal<0||signal>NSIG)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"start_ns")&&strcmp(key,"signal")))return -EINVAL;
	}
	pid_t sender_pid;
	ipcbus_kcall_sender(call,&sender_pid,NULL,NULL);
	ipcbus_kread read={.pid=sender_pid,.kernel=!sender_pid};
	pid_namespace*ns=NULL;
	int r=task_read_namespace(&read,&ns);
	if(r)return -r;
	task*t=NULL;
	r=task_method_target(view,start,ns,&t);
	task_namespace_put(ns);
	if(r)return r;
	task*sender=sender_pid>0?task_find_get(sender_pid):task_get(task_current());
	int allowed=sender?signal_check_permission(sender,t,(int)signal):EPERM;
	task_put(sender);
	if(allowed)r=allowed;
	else if(!signal)r=0;
	else r=signal_send(t,(int)signal,SI_USER,0);
	task_put(t);
	return r?-r:0;
}

static int task_set_comm_method(ipcbus_kcall*call,void*data){
	task_view*view=data;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	uint64_t start=0;
	if(task_request_start(request,&start))return -EINVAL;
	size_t len=0;
	const char*value=ipcbus_view_string(ipcbus_view_get(request,"value"),&len);
	if(!value)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key||(strcmp(key,"start_ns")&&strcmp(key,"value")))return -EINVAL;
	}
	pid_t sender_pid;
	ipcbus_kcall_sender(call,&sender_pid,NULL,NULL);
	task*self=sender_pid>0?task_find_get(sender_pid):task_get(task_current());
	if(!self)return -ESRCH;
	int r=0;
	if(self->pid!=view->pid||self->start_ns!=start)r=-ESRCH;
	if(!r){
		if(len>TASK_NAME_MAX-1)len=TASK_NAME_MAX-1;
		char*copy=malloc(len+1);
		if(!copy)r=-ENOMEM;
		else{
			memcpy(copy,value,len);
			copy[len]=0;
			char*old;
			sched_lock_acquire();
			old=self->name;
			self->name=copy;
			sched_lock_release();
			free(old);
			task_note_change(self);
		}
	}
	task_put(self);
	return r;
}

static const kobject_bus_method task_methods[]={
	{.name="Snapshot",.call=task_snapshot_method,.mode=0555,.group=0},
	{.name="ReadMemory",.call=task_read_memory_method,.mode=0555,.group=0},
	{.name="Signal",.call=task_signal_method,.mode=0555,.group=0},
	{.name="SetComm",.call=task_set_comm_method,.mode=0555,.group=0},
};
static const kobject_bus_desc task_desc={
	.properties=task_properties,.nproperties=ARRAY_SIZE(task_properties),
	.methods=task_methods,.nmethods=ARRAY_SIZE(task_methods),
};

static int task_root_write_count(ipcbus_writer*w,const ipcbus_kread*read){
	pid_namespace*ns=NULL;
	size_t written=0,total=0;
	int r=task_read_namespace(read,&ns);
	if(r)return r;
	r=task_pid_ns_snapshot(ns,NULL,0,&written,&total);
	task_namespace_put(ns);
	if(r)return r;
	return ipcbus_write_int(w,total);
}

static int task_root_write_generation(ipcbus_writer*w){
	return ipcbus_write_int(w,__atomic_load_n(&task_root_generation,__ATOMIC_ACQUIRE));
}

static void task_root_write_capabilities(ipcbus_writer*w){
	static const char*const properties[]={"Count","Generation","Capabilities"};
	static const char*const methods[]={"ListPage","Self","Lookup"};
	static const char*const channels[]={"Changed","Events"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(properties);i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(methods);i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<ARRAYLEN(channels);i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static int task_root_property_read(
	ipcbus_writer*w,const ipcbus_kread*read,void*data,unsigned id
){
	(void)data;
	switch(id){
		case TASK_ROOT_PROP_COUNT:return task_root_write_count(w,read);
		case TASK_ROOT_PROP_GENERATION:return task_root_write_generation(w);
		case TASK_ROOT_PROP_CAPABILITIES:task_root_write_capabilities(w);return 0;
		default:return EINVAL;
	}
}

static int task_root_snapshot(pid_namespace*ns,pid_t**out,size_t*count){
	pid_t*rows=NULL;
	size_t initial=0,written=0,total=0;
	if(unlikely(!out||!count))RET(EINVAL);
	*out=NULL,*count=0;
	for(unsigned attempt=0;attempt<4;attempt++){
		CHKRET(task_pid_ns_snapshot(ns,NULL,0,&written,&initial));
		if(initial>SIZE_MAX/sizeof(*rows))RET(EOVERFLOW);
		if(initial){
			rows=kvmalloc(initial*sizeof(*rows));
			if(!rows)RET(ENOMEM);
		}
		CHKRET(task_pid_ns_snapshot(ns,rows,initial,&written,&total));
		if(total<=initial)break;
		kvfree(rows),rows=NULL;
	}
	if(!rows&&total)RET(ENOMEM);
	for(size_t i=1;i<total;i++){
		pid_t value=rows[i];
		size_t at=i;
		while(at&&rows[at-1]>value){
			rows[at]=rows[at-1];
			at--;
		}
		rows[at]=value;
	}
	*out=rows,*count=total;
	return 0;
}

static int task_root_list_page(ipcbus_kcall*call,void*data){
	(void)data;
	ipcbus_view request=ipcbus_kcall_request(call);
	uint64_t generation=__atomic_load_n(&task_root_generation,__ATOMIC_ACQUIRE);
	pid_t after=0;
	size_t limit=TASK_PAGE_MAX;
	if(request.at&&!ipcbus_view_is_null(request)){
		if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
		for(size_t i=0;i<ipcbus_view_count(request);i++){
			const char*key=ipcbus_view_key_at(request,i,NULL);
			if(!key||(strcmp(key,"cursor")&&strcmp(key,"limit")))return -EINVAL;
		}
		ipcbus_view v=ipcbus_view_get(request,"limit");
		if(v.at&&!ipcbus_view_is_null(v)){
			int64_t value;
			if(!ipcbus_view_int(v,&value)||value<1||value>TASK_PAGE_MAX)return -EINVAL;
			limit=(size_t)value;
		}
		v=ipcbus_view_get(request,"cursor");
		if(v.at&&!ipcbus_view_is_null(v)){
			int64_t want;
			if(ipcbus_view_type(v)!=IPCBUS_TYPE_MAP)return -EINVAL;
			if(!ipcbus_view_int(ipcbus_view_get(v,"generation"),&want)||
				(uint64_t)want!=generation)return -EAGAIN;
			const char*id=ipcbus_view_string(ipcbus_view_get(v,"id"),NULL);
			if(!id)return -EINVAL;
			char*end=NULL;
			long value=strtol(id,&end,10);
			if(!end||*end||value<=0)return -EINVAL;
			after=(pid_t)value;
		}
	}
	task_views_sync();
	ipcbus_kread read={0};
	ipcbus_kcall_sender(call,&read.pid,&read.tgid,NULL);
	ipcbus_kcall_creds(call,&read.uid,&read.gid);
	read.kernel=!read.pid;
	pid_namespace*ns=NULL;
	int r=task_read_namespace(&read,&ns);
	if(r)return -r;
	pid_t*pids=NULL;
	size_t count=0;
	r=task_root_snapshot(ns,&pids,&count);
	if(r){task_namespace_put(ns);return -r;}
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"entries");ipcbus_write_array_begin(&w);
	size_t start=0,written=0;
	pid_t last=0;
	while(start<count&&pids[start]<=after)start++;
	size_t i=start;
	for(;i<count&&written<limit;i++){
		task*t=task_find_ns_get(ns,(uint32_t)pids[i],false);
		if(!t||task_gone(t)){task_put(t);continue;}
		char name[16],path[IPCBUS_PATH_MAX];
		snprintf(name,sizeof(name),"%d",(int)t->pid);
		if(!kobject_bus_path(path,sizeof(path),TASK_PATH,name)){
			ipcbus_write_map_begin(&w);
			ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
			ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,t->instance);
			ipcbus_write_map_end(&w);
			written++;
			last=pids[i];
		}
		task_put(t);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"next");
	if(i<count&&written){
		char id[16];
		snprintf(id,sizeof(id),"%d",(int)last);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
		ipcbus_write_key(&w,"id");ipcbus_write_string(&w,id);
		ipcbus_write_map_end(&w);
	}else ipcbus_write_null(&w);
	ipcbus_write_map_end(&w);
	kvfree(pids);
	task_namespace_put(ns);
	r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int task_root_self(ipcbus_kcall*call,void*data){
	(void)data;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(request.at&&!ipcbus_view_is_null(request)){
		if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||ipcbus_view_count(request))
			return -EINVAL;
	}
	task*t=task_get(task_current());
	if(!t)return -ESRCH;
	task_views_sync();
	char name[16],path[IPCBUS_PATH_MAX];
	snprintf(name,sizeof(name),"%d",(int)t->pid);
	int r=kobject_bus_path(path,sizeof(path),TASK_PATH,name);
	uint64_t start=t->start_ns,instance=t->instance;
	task_put(t);
	if(r)return -r;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,start);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_map_end(&w);
	r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static const kobject_bus_property task_root_properties[]={
#define RPROP(_name,_type,_id) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.mode=0444,.lazy=true,.get_cred=task_root_property_read}
	RPROP("Count",INTEGER,TASK_ROOT_PROP_COUNT),
	RPROP("Generation",INTEGER,TASK_ROOT_PROP_GENERATION),
	RPROP("Capabilities",MAP,TASK_ROOT_PROP_CAPABILITIES),
};

/* Resolve a PID in the caller's namespace and return its global task object. */
static int task_root_lookup(ipcbus_kcall*call,void*data){
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_kread read={0};
	pid_namespace*ns=NULL;
	task*t=NULL;
	int64_t value;
	char name[16],path[IPCBUS_PATH_MAX];
	int r;
	(void)data;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||
		ipcbus_view_count(request)!=1||
		strcmp(ipcbus_view_key_at(request,0,NULL),"pid")||
		!ipcbus_view_int(ipcbus_view_get(request,"pid"),&value)||
		value<=0||value>INT32_MAX)return -EINVAL;
	ipcbus_kcall_sender(call,&read.pid,&read.tgid,NULL);
	ipcbus_kcall_creds(call,&read.uid,&read.gid);
	read.kernel=!read.pid;
	r=task_read_namespace(&read,&ns);
	if(r)return -r;
	t=task_find_ns_get(ns,(uint32_t)value,false);
	task_namespace_put(ns);
	if(!t||task_gone(t)){task_put(t);return -ESRCH;}
	task_views_sync();
	snprintf(name,sizeof(name),"%d",(int)t->pid);
	r=kobject_bus_path(path,sizeof(path),TASK_PATH,name);
	uint64_t start=t->start_ns,instance=t->instance;
	task_put(t);
	if(r)return -r;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,start);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,instance);
	ipcbus_write_map_end(&w);
	r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static const kobject_bus_method task_root_methods[]={
	{.name="ListPage",.call=task_root_list_page,.mode=0555,.group=0},
	{.name="Self",.call=task_root_self,.mode=0555,.group=0},
	{.name="Lookup",.call=task_root_lookup,.mode=0555,.group=0},
};
static const kobject_bus_desc task_root_desc={
	.properties=task_root_properties,.nproperties=ARRAY_SIZE(task_root_properties),
	.methods=task_root_methods,.nmethods=ARRAY_SIZE(task_root_methods),
};

static task_view*find_view_locked(pid_t pid,uint64_t start_ns){
	for(task_view*v=task_views;v;v=v->next)
		if(v->pid==pid&&v->start_ns==start_ns)return v;
	return NULL;
}

/* To be refreshed by this sync once it lets the lock go, unless another does. */
static void task_view_queue_locked(task_view*view,uint64_t generation,task_view**refresh){
	if(view->refreshing){
		view->stale=true;
		return;
	}
	view->published_generation=generation;
	view->refreshing=true;
	view->refresh_next=*refresh;
	*refresh=view;
}

static int task_view_register_locked(task*t,task_view**refresh){
	task_view*view=malloc(sizeof(*view));
	char name[16],path[IPCBUS_PATH_MAX];
	if(!view)return ENOMEM;
	memzero(view,sizeof(*view));
	view->pid=t->pid;
	view->start_ns=t->start_ns;
	view->instance=t->instance;
	snprintf(name,sizeof(name),"%d",(int)view->pid);
	int r=kobject_bus_path(path,sizeof(path),TASK_PATH,name);
	if(!r)r=kobject_bus_register(path,&task_desc,view,&view->bus);
	if(r){free(view);return r;}
	view->next=task_views;
	task_views=view;
	view->fresh=true;
	task_view_queue_locked(view,task_generation(t),refresh);
	return 0;
}

static void task_view_update_locked(task_view*view,task*t,task_view**refresh){
	uint64_t generation=task_generation(t);
	if(view->published_generation!=generation)task_view_queue_locked(view,generation,refresh);
}

static void task_view_refresh(task_view*view){
	for(unsigned id=0;id<ARRAY_SIZE(task_properties);id++)
		if(view->fresh||kobject_bus_listening(view->bus,id))
			(void)kobject_bus_update(view->bus,id);
	view->fresh=false;
}

/*
 * A view whose task has gone is forgotten, for the caller to unregister once
 * it lets the lock go. Its name is never made again: nothing publishes a task
 * once it has started to exit. One being refreshed is left to its refresher.
 */
static task_view*task_views_reap_locked(void){
	task_view*dead=NULL;
	for(task_view**pp=&task_views;*pp;){
		task_view*view=*pp;
		task*t=task_find_start(view->pid,view->start_ns);
		bool gone=!t;
		if(t){gone=task_gone(t);task_put(t);}
		if(!gone||view->refreshing){pp=&view->next;continue;}
		*pp=view->next;
		view->next=dead;
		dead=view;
	}
	return dead;
}

static void task_views_unregister(task_view*dead){
	while(dead){
		task_view*view=dead;
		dead=view->next;
		kobject_bus_unregister(view->bus);
		free(view);
	}
}

/*
 * Refreshing and unregistering a view wait where a handoff may freeze this
 * task, so both run without the lock: a task waiting for it cannot freeze.
 */
static void task_views_sync(void){
	task_view*dead,*refresh=NULL;
	pid_t*pids=NULL;
	size_t count=0;
	int r=0;
	if(!task_objects_ready)return;
	mutex_lock_uninterruptible(&task_views_lock);
	dead=task_views_reap_locked();
	if(!(r=task_root_snapshot(pid_ns_initial(),&pids,&count)))
	for(size_t i=0;i<count;i++){
		task*t=task_find_get(pids[i]);
		if(!t||t->is_idle){task_put(t);continue;}
		if(task_gone(t)){task_put(t);continue;}
		task_view*view=find_view_locked(t->pid,t->start_ns);
		if(!view)(void)task_view_register_locked(t,&refresh);
		else task_view_update_locked(view,t,&refresh);
		task_put(t);
	}
	mutex_unlock(&task_views_lock);
	kvfree(pids);
	task_views_unregister(dead);
	if(!refresh)return;
	for(task_view*view=refresh;view;view=view->refresh_next)task_view_refresh(view);
	bool again=false;
	mutex_lock_uninterruptible(&task_views_lock);
	for(task_view*view=refresh;view;view=view->refresh_next){
		again|=view->stale;
		view->refreshing=view->stale=false;
	}
	/* Those whose tasks went meanwhile were left to this sync. */
	dead=task_views_reap_locked();
	mutex_unlock(&task_views_lock);
	task_views_unregister(dead);
	if(again)(void)queue_delayed_work(system_wq,&task_views_work,0);
}

static void task_views_workfn(work_struct*work){
	(void)work;
	task_views_sync();
	if(task_root){
		(void)kobject_bus_update(task_root,TASK_ROOT_PROP_COUNT);
		(void)kobject_bus_update(task_root,TASK_ROOT_PROP_GENERATION);
	}
}

static void task_event_send(task_event_kind kind,task*t){
	if(!task_events)return;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,__atomic_add_fetch(&task_root_generation,1,__ATOMIC_ACQ_REL));
	ipcbus_write_key(&w,"monotonic_ns");ipcbus_write_int(&w,system_sample_ns());
	ipcbus_write_key(&w,"kind");
	ipcbus_write_string(&w,kind==TASK_EVENT_CREATE?"fork":kind==TASK_EVENT_EXEC?"exec":
		kind==TASK_EVENT_EXIT?"exit":"change");
	ipcbus_write_key(&w,"pid");ipcbus_write_int(&w,t->pid);
	ipcbus_write_key(&w,"tgid");ipcbus_write_int(&w,t->tgid);
	ipcbus_write_key(&w,"start_ns");ipcbus_write_int(&w,t->start_ns);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,t->instance);
	ipcbus_write_map_end(&w);
	const void*data;
	size_t len;
	if(!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kchannel_send(task_events,data,len);
	ipcbus_writer_fini(&w);
}

static void task_observer(task_event_kind kind,task*t){
	if(!task_objects_ready)return;
	if(kind!=TASK_EVENT_CHANGE){
		__atomic_add_fetch(&task_root_generation,1,__ATOMIC_ACQ_REL);
		task_event_send(kind,t);
	}else if(!mutex_trylock(&task_views_lock)){
		task_view*view=find_view_locked(t->pid,t->start_ns);
		bool listening=false;
		for(unsigned id=0;view&&id<ARRAY_SIZE(task_properties);id++)
			if(kobject_bus_listening(view->bus,id)){
				listening=true;
				break;
			}
		mutex_unlock(&task_views_lock);
		/* Lazy properties read the task directly. Only subscribers need work. */
		if(!listening)return;
	}
	(void)queue_delayed_work(system_wq,&task_views_work,0);
}
REGISTER_TASK_OBSERVER(task_observer);

static void task_objects_init(void){
	int r=kobject_bus_register(TASK_PATH,&task_root_desc,NULL,&task_root);
	if(!r)r=ipcbus_kchannel_create_mode(TASK_PATH,"Events",0400,&task_events);
	if(r){
		log_error("task objects: %s",strerror(r));
		kobject_bus_unregister(task_root);
		task_root=NULL;
		return;
	}
	task_objects_ready=true;
	for(unsigned id=0;id<ARRAY_SIZE(task_root_properties);id++)
		(void)kobject_bus_update(task_root,id);
	task_views_sync();
}
REGISTER_TASK_INIT(task_objects_init);

#ifdef CONFIG_FULL_SELFTEST
static bool task_view_watch_generation(ipcbus_kconn*conn,uint64_t generation){
	struct ipcbus_recv_ent event;
	size_t count;
	for(unsigned i=0;i<3;i++){
		int64_t value;
		if(ipcbus_kconn_recv(conn,NULL,0,&event,1,250,&count)||!count)break;
		bool found=event.type==IPCBUS_MSG_CHANGED&&
			ipcbus_view_int(ipcbus_kconn_value(conn,&event),&value)&&
			(uint64_t)value==generation;
		if(event.off!=IPCBUS_OFF_NONE)
			(void)ipcbus_kconn_recv(conn,&event.handle,1,NULL,0,0,&count);
		if(found)return true;
	}
	return false;
}

static int task_view_idle_selftest(void){
	task*self=task_current();
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*watch=NULL;
	task_view*view;
	char path[64];
	uint64_t published;
	int r=0;
	(void)flush_delayed_work(&task_views_work);
	mutex_lock_uninterruptible(&task_views_lock);
	view=find_view_locked(self->pid,self->start_ns);
	published=view?view->published_generation:0;
	mutex_unlock(&task_views_lock);
	if(!view)return ENODEV;
	task_note_change(self);
	(void)flush_delayed_work(&task_views_work);
	mutex_lock_uninterruptible(&task_views_lock);
	view=find_view_locked(self->pid,self->start_ns);
	bool skipped=view&&view->published_generation==published;
	mutex_unlock(&task_views_lock);
	if(!skipped){
		log_error("FAIL: task view omits refresh with no property subscribers");
		r=EIO;
	}
	snprintf(path,sizeof(path),TASK_PATH"/%d",(int)self->pid);
	int error=ipcbus_kconn_create(65536,&conn);
	if(!error)error=ipcbus_kconn_watch(conn,path,"Generation",1,&watch);
	if(!error&&!task_view_watch_generation(conn,task_generation(self))){
		log_error("FAIL: late task view subscriber receives the current generation");
		error=EIO;
	}
	if(!error){
		task_note_change(self);
		if(!task_view_watch_generation(conn,task_generation(self))){
			log_error("FAIL: task view subscriber receives the next change");
			error=EIO;
		}
	}
	if(watch)ipcbus_ksub_destroy(watch);
	if(conn)ipcbus_kconn_destroy(conn);
	return r?r:error;
}

REGISTER_DRIVER_SELFTEST(task_view_idle,"task-view-idle","Task view idle self test",
	task_view_idle_selftest,SELFTEST_EXPLICIT);
#endif
