/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "tombstone"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdarg.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>
#include<kernel/task/signal.h>
#include<kernel/task/tombstone.h>

#define TOMBSTONE_DIRECTORY "/var/log/tombstone"
#define TOMBSTONE_DIRECTORY_MODE 0711
#define TOMBSTONE_FILE_MODE 0600
#define TOMBSTONE_MAX_FILES 256
#define TOMBSTONE_STACK_BYTES 2048
#define TOMBSTONE_TEXT_SIZE 32768
#define TOMBSTONE_PATH_ATTEMPTS 8
#define TOMBSTONE_WRITE_STALLS 3
#define TOMBSTONE_TEST_LIMIT_MAX 32

typedef struct tombstone_buffer{
	char*data;
	size_t length;
	size_t capacity;
}tombstone_buffer;

typedef struct tombstone_entry{
	bool used;
	uint64_t sequence;
	uid_t uid;
	char name[FILE_NAME_MAX];
}tombstone_entry;

static bool tombstone_ready;
static bool tombstone_error_logged;
static uint64_t tombstone_sequence;
static mutex tombstone_lock=mutex_initiator("tombstone");
static tombstone_entry tombstone_entries[TOMBSTONE_MAX_FILES];
/* Opened once so a task's mount namespace cannot redirect a privileged dump. */
static file*tombstone_directory;
#if defined(CONFIG_SELFTEST)
static uint32_t tombstone_test_limit;
static bool tombstone_reentry_test;
static bool tombstone_reentry_once=true;

REGISTER_CMDLINE(tombstone_test_limit){
	.key="tombstone_test_limit=",
	.type=cmd_cb_unsigned,
	.target.uint32=&tombstone_test_limit,
	.val_len=sizeof(tombstone_test_limit),
	.min.uint32=2,.max.uint32=TOMBSTONE_TEST_LIMIT_MAX,
};

REGISTER_CMDLINE(tombstone_reentry_test){
	.key="tombstone_reentry_test",
	.type=cmd_cb_bool,
	.target.boolean=&tombstone_reentry_test,
	.val_len=sizeof(tombstone_reentry_test),
};
#endif

static size_t tombstone_file_limit(void){
#if defined(CONFIG_SELFTEST)
	if(tombstone_test_limit)return tombstone_test_limit;
#endif
	return TOMBSTONE_MAX_FILES;
}

static void tombstone_append(tombstone_buffer*b,const char*format,...){
	va_list args;
	int length;
	if(unlikely(!b||!b->data||b->length>=b->capacity))return;
	va_start(args,format);
	length=vsnprintf(b->data+b->length,b->capacity-b->length,format,args);
	va_end(args);
	if(length<0)return;
	if((size_t)length>=b->capacity-b->length)
		b->length=b->capacity-1;
	else b->length+=(size_t)length;
}

static const char*tombstone_signal_name(int sig){
	switch(sig){
		case SIGILL:return "SIGILL";
		case SIGTRAP:return "SIGTRAP";
		case SIGABRT:return "SIGABRT";
		case SIGBUS:return "SIGBUS";
		case SIGFPE:return "SIGFPE";
		case SIGSEGV:return "SIGSEGV";
		case SIGSYS:return "SIGSYS";
		default:return "signal";
	}
}

static bool tombstone_signal_captured(int sig,int code,bool self){
	bool fault=code>SI_USER&&code<SI_KERNEL;
	switch(sig){
		case SIGILL:
		case SIGBUS:
		case SIGFPE:
		case SIGSEGV:
			return fault;
		case SIGTRAP:
		case SIGSYS:
			return fault||code==SI_KERNEL||(self&&code==SI_USER);
		case SIGABRT:
			return code==SI_KERNEL||(self&&code==SI_USER);
		default:return false;
	}
}

static void tombstone_registers(tombstone_buffer*b,const cpu_context*ctx){
	tombstone_append(b,"registers:\n");
	#if defined(HAVE_cpu_context_aarch64)
	if(ctx->arch==ARCH_ARM64){
		const cpu_context_aarch64*cpu=&ctx->arm64;
		for(unsigned index=0;index<31;index++){
			if(!(index%4))tombstone_append(b,"  ");
			tombstone_append(b,"x%02u: 0x%016llx%s",index,
				(unsigned long long)cpu->gregs[index],
				index%4==3?"\n":" ");
		}
		tombstone_append(b,"\n");
		tombstone_append(b,"  sp: 0x%016llx fp: 0x%016llx lr: 0x%016llx\n",
			(unsigned long long)cpu->sp,(unsigned long long)cpu->fp,
			(unsigned long long)cpu->lr);
		tombstone_append(b,"  pc: 0x%016llx spsr: 0x%016llx\n",
			(unsigned long long)cpu->elr,(unsigned long long)cpu->spsr);
		tombstone_append(b,"  esr: 0x%016llx far: 0x%016llx\n",
			(unsigned long long)cpu->esr,(unsigned long long)cpu->far);
		tombstone_append(b,"  fpsr: 0x%08x fpcr: 0x%08x\n",
			(unsigned)cpu->fpsr,(unsigned)cpu->fpcr);
		return;
	}
	#endif
	#if defined(HAVE_cpu_context_arm)
	if(ctx->arch==ARCH_ARM){
		const cpu_context_arm*cpu=&ctx->arm;
		for(unsigned index=0;index<13;index++)
			tombstone_append(b,"  r%02u: 0x%08x%s",index,
				(unsigned)cpu->gregs[index],index%4==3?"\n":" ");
		tombstone_append(b,"\n");
		tombstone_append(b,"  sp: 0x%08x fp: 0x%08x lr: 0x%08x\n",
			(unsigned)cpu->sp,(unsigned)cpu->fp,(unsigned)cpu->lr);
		tombstone_append(b,"  pc: 0x%08x cpsr: 0x%08x far: 0x%08x\n",
			(unsigned)cpu->pc,(unsigned)cpu->cpsr,(unsigned)cpu->far);
		tombstone_append(b,"  fsr: 0x%08x vector: 0x%08x\n",
			(unsigned)cpu->fsr,(unsigned)cpu->vector);
		return;
	}
	#endif
	#if defined(HAVE_cpu_context_x86_64)
	if(ctx->arch==ARCH_X86_64){
		const cpu_context_x86_64*cpu=&ctx->x86_64;
		tombstone_append(b,"  rax: 0x%016llx rbx: 0x%016llx rcx: 0x%016llx\n",
			(unsigned long long)cpu->rax,(unsigned long long)cpu->rbx,
			(unsigned long long)cpu->rcx);
		tombstone_append(b,"  rdx: 0x%016llx rsi: 0x%016llx rdi: 0x%016llx\n",
			(unsigned long long)cpu->rdx,(unsigned long long)cpu->rsi,
			(unsigned long long)cpu->rdi);
		tombstone_append(b,"  rbp: 0x%016llx rsp: 0x%016llx r8:  0x%016llx\n",
			(unsigned long long)cpu->rbp,(unsigned long long)cpu->rsp,
			(unsigned long long)cpu->r8);
		tombstone_append(b,"  r9:  0x%016llx r10: 0x%016llx r11: 0x%016llx\n",
			(unsigned long long)cpu->r9,(unsigned long long)cpu->r10,
			(unsigned long long)cpu->r11);
		tombstone_append(b,"  r12: 0x%016llx r13: 0x%016llx r14: 0x%016llx\n",
			(unsigned long long)cpu->r12,(unsigned long long)cpu->r13,
			(unsigned long long)cpu->r14);
		tombstone_append(b,"  r15: 0x%016llx flags: 0x%016llx\n",
			(unsigned long long)cpu->r15,(unsigned long long)cpu->rflags);
		tombstone_append(b,"  pc: 0x%016llx cr2: 0x%016llx error: 0x%llx\n",
			(unsigned long long)cpu->rip,(unsigned long long)cpu->cr2,
			(unsigned long long)cpu->error);
		return;
	}
	#endif
	#if defined(HAVE_cpu_context_riscv)
	if(ctx->arch==ARCH_RISCV32||ctx->arch==ARCH_RISCV64){
		const cpu_context_riscv*cpu=&ctx->riscv;
		for(unsigned index=0;index<32;index++)
			tombstone_append(b,"  x%02u: 0x%llx%s",index,
				(unsigned long long)cpu->gregs[index],
				index%4==3?"\n":" ");
		tombstone_append(b,"  sp: 0x%llx pc: 0x%llx\n",
			(unsigned long long)cpu->sp,(unsigned long long)cpu->pc);
		tombstone_append(b,"  sstatus: 0x%llx sepc: 0x%llx\n",
			(unsigned long long)cpu->sstatus,(unsigned long long)cpu->sepc);
		tombstone_append(b,"  scause: 0x%llx stval: 0x%llx\n",
			(unsigned long long)cpu->scause,(unsigned long long)cpu->stval);
		return;
	}
	#endif
	tombstone_append(b,"  unavailable\n");
}

static uintn_t tombstone_stack_pointer(const cpu_context*ctx){
	#if defined(HAVE_cpu_context_aarch64)
	if(ctx->arch==ARCH_ARM64)return ctx->arm64.sp;
	#endif
	#if defined(HAVE_cpu_context_arm)
	if(ctx->arch==ARCH_ARM)return ctx->arm.sp;
	#endif
	#if defined(HAVE_cpu_context_x86_64)
	if(ctx->arch==ARCH_X86_64)return ctx->x86_64.rsp;
	#endif
	#if defined(HAVE_cpu_context_riscv)
	if(ctx->arch==ARCH_RISCV32||ctx->arch==ARCH_RISCV64)return ctx->riscv.sp;
	#endif
	return 0;
}

static void tombstone_stack(
	tombstone_buffer*b,mm_struct*mm,uintn_t stack_pointer
){
	uint8_t bytes[TOMBSTONE_STACK_BYTES];
	uintn_t start=stack_pointer&~(uintn_t)15;
	int result;
	tombstone_append(b,"stack:\n");
	if(start<VIRT_USER_START||start>=VIRT_USER_END){
		tombstone_append(b,"  <invalid stack pointer>\n");
		return;
	}
	if(start>VIRT_USER_END-sizeof(bytes)){
		tombstone_append(b,"  <invalid stack pointer>\n");
		return;
	}
	/* No-fault reads bypass exec delegation: capture must not populate pages. */
	result=mm_copy_from_user_nofault(mm,bytes,start,sizeof(bytes));
	if(result){
		tombstone_append(b,"  <unreadable>\n");
		return;
	}
	for(size_t offset=0;offset<sizeof(bytes);offset+=16){
		uintn_t address=start+offset;
		tombstone_append(b,"  %016llx: ",(unsigned long long)address);
		for(size_t index=0;index<16;index++)
			tombstone_append(b,"%02x ",bytes[offset+index]);
		tombstone_append(b,"|");
		for(size_t index=0;index<16;index++)
			tombstone_append(b,"%c",
				bytes[offset+index]>=0x20&&bytes[offset+index]<0x7f?
				bytes[offset+index]:'.');
		tombstone_append(b,"|\n");
	}
}

static file*tombstone_create(
	char*path,size_t path_size,const task*t,
	char*created_name,size_t created_name_size,uint64_t*created_sequence
){
	file*fo=NULL;
	char name[FILE_NAME_MAX];
	uint64_t winner;
	uint64_t sequence=__atomic_add_fetch(
		&tombstone_sequence,1,__ATOMIC_RELAXED
	);
	for(unsigned attempt=0;attempt<TOMBSTONE_PATH_ATTEMPTS;attempt++){
		int result,written;
		written=snprintf(name,sizeof(name),"tombstone-%d-%llu-%016llx.txt",
			(int)t->pid,
			(unsigned long long)t->instance,
			(unsigned long long)(sequence+attempt));
		if(written<0||(size_t)written>=sizeof(name))return NULL;
		result=file_create_owner(tombstone_directory,&fo,name,
			FILE_RW|FILE_EXCL,TOMBSTONE_FILE_MODE,t->euid,t->egid);
		if(!result){
			winner=sequence+attempt;
			written=snprintf(path,path_size,"%s/%s",TOMBSTONE_DIRECTORY,name);
			if(written<0||(size_t)written>=path_size){
				file_unref(fo);
				return NULL;
			}
			if(created_name_size<=strlen(name)){
				file_unref(fo);
				return NULL;
			}
			memcpy(created_name,name,strlen(name)+1);
			*created_sequence=winner;
			return fo;
		}
		fo=NULL;
		if(result!=EEXIST)break;
	}
	return NULL;
}

static bool tombstone_entry_valid(const tombstone_entry*entry){
	file*fo=NULL;
	file_perm perm;
	bool valid=false;
	if(file_open_mode(tombstone_directory,&fo,entry->name,FILE_PATH,0))
		return false;
	if(fo->type==FILE_NORMAL&&!file_get_perm(fo,&perm)){
		valid=perm.uid==entry->uid&&
			(perm.mode&07777)==TOMBSTONE_FILE_MODE;
		file_perm_fini(&perm);
	}
	file_unref(fo);
	return valid;
}

static int tombstone_ring_prepare(size_t*slot){
	size_t count=0,oldest=SIZE_MAX,free_slot=SIZE_MAX;
	uint64_t oldest_sequence=UINT64_MAX;
	size_t limit=tombstone_file_limit();
	for(size_t index=0;index<ARRAY_SIZE(tombstone_entries);index++){
		tombstone_entry*entry=&tombstone_entries[index];
		if(!entry->used){
			if(free_slot==SIZE_MAX)free_slot=index;
			continue;
		}
		if(!tombstone_entry_valid(entry)){
			entry->used=false;
			if(free_slot==SIZE_MAX)free_slot=index;
			continue;
		}
		count++;
		if(entry->sequence<oldest_sequence){
			oldest_sequence=entry->sequence;
			oldest=index;
		}
	}
	if(count>=limit){
		if(oldest==SIZE_MAX)return ENOSPC;
		int result=file_remove_name_kernel(
			tombstone_directory,tombstone_entries[oldest].name
		);
		if(result!=0&&result!=ENOENT)return result;
		tombstone_entries[oldest].used=false;
		free_slot=oldest;
	}
	if(free_slot==SIZE_MAX)return ENOSPC;
	*slot=free_slot;
	return 0;
}

static void tombstone_ring_record(
	size_t slot,const char*name,uint64_t sequence,uid_t uid
){
	tombstone_entry*entry=&tombstone_entries[slot];
	entry->used=true;
	entry->sequence=sequence;
	entry->uid=uid;
	strlcpy(entry->name,name,sizeof(entry->name));
}

static bool tombstone_write_all(file*fo,const char*data,size_t length){
	size_t offset=0;
	unsigned stalls=0;
	while(offset<length){
		size_t written=0;
		int result=file_write(fo,data+offset,length-offset,&written);
		if(result)return false;
		if(!written){
			if(++stalls>=TOMBSTONE_WRITE_STALLS)return false;
			continue;
		}
		stalls=0;
		offset+=written;
	}
	return true;
}

static file*tombstone_open_directory(
	const char*path,mode_t mode,bool enforce
){
	file*dir=NULL;
	file_perm permissions;
	int result=file_open_mode(NULL,&dir,path,
		FILE_READ|FILE_CREATE|FILE_DIR,mode);
	if(result){
		log_warn("cannot open %s: %s",path,strerror(result));
		return NULL;
	}
	if(dir->type!=FILE_FOLDER){
		log_warn("%s is not a directory",path);
		file_unref(dir);
		return NULL;
	}
	if(enforce){
		if(file_get_perm(dir,&permissions)){
			log_warn("cannot inspect %s permissions",path);
			file_unref(dir);
			return NULL;
		}
		if(permissions.uid){
			log_warn("%s is not owned by root",path);
			file_perm_fini(&permissions);
			file_unref(dir);
			return NULL;
		}
		file_perm_fini(&permissions);
		if((result=file_chmod(dir,mode))){
			log_warn("cannot set %s mode: %s",path,strerror(result));
			file_unref(dir);
			return NULL;
		}
	}
	return dir;
}

void tombstone_init(void){
	file*directory;
	if(!(directory=tombstone_open_directory("/var",0755,false)))goto fail;
	file_unref(directory);
	if(!(directory=tombstone_open_directory("/var/log",0755,false)))goto fail;
	file_unref(directory);
	if(!(directory=tombstone_open_directory(TOMBSTONE_DIRECTORY,
		TOMBSTONE_DIRECTORY_MODE,true)))goto fail;
	tombstone_directory=directory;
	__atomic_store_n(&tombstone_ready,true,__ATOMIC_RELEASE);
	return;
	fail:
	log_warn("tombstone capture disabled");
}

static void tombstone_capture_impl(
	cpu_context*ctx,int sig,int code,uintn_t address
){
	tombstone_buffer buffer={0};
	task*t=task_current();
	file*fo=NULL;
	char path[FILE_PATH_MAX],name[FILE_NAME_MAX];
	uint64_t sequence;
	size_t slot;
	int result;
	buffer.data=malloc(TOMBSTONE_TEXT_SIZE);
	if(unlikely(!buffer.data))return;
	buffer.capacity=TOMBSTONE_TEXT_SIZE;
	tombstone_append(&buffer,"AuxiliaryOS tombstone\n");
	tombstone_append(&buffer,"pid: %d\n",(int)t->tgid);
	tombstone_append(&buffer,"tid: %d\n",(int)t->pid);
	tombstone_append(&buffer,"name: %s\n",t->name?:"(unnamed)");
	tombstone_append(&buffer,"uid: %u\n",(unsigned)t->euid);
	tombstone_append(&buffer,"gid: %u\n",(unsigned)t->egid);
	tombstone_append(&buffer,"signal: %d (%s)\n",sig,
		tombstone_signal_name(sig));
	tombstone_append(&buffer,"code: %d\n",code);
	if(code>SI_USER&&code<SI_KERNEL)
		tombstone_append(&buffer,"address: 0x%llx\n",
			(unsigned long long)address);
	tombstone_registers(&buffer,ctx);
	tombstone_stack(&buffer,t->mm,tombstone_stack_pointer(ctx));
	if((result=tombstone_ring_prepare(&slot))!=0){
		if(!__atomic_exchange_n(&tombstone_error_logged,true,__ATOMIC_RELAXED))
			log_warn("cannot rotate tombstone: %s",strerror(result));
		goto out;
	}
	fo=tombstone_create(path,sizeof(path),t,name,sizeof(name),&sequence);
	if(!fo){
		if(!__atomic_exchange_n(&tombstone_error_logged,true,__ATOMIC_RELAXED))
			log_warn("cannot create tombstone");
		goto out;
	}
	if(!tombstone_write_all(fo,buffer.data,buffer.length)){
		log_warn("cannot write %s",path);
		(void)file_remove_kernel(fo);
	}else{
		tombstone_ring_record(slot,name,sequence,t->euid);
		log_info("tombstone for task %d written to %s",(int)t->pid,path);
	}
	out:
	if(fo)file_unref(fo);
	free(buffer.data);
}

void tombstone_capture(
	cpu_context*ctx,int sig,int code,uintn_t address,bool self
){
	task*t=task_current();
	if(unlikely(!ctx||!t||!t->mm||t->scope!=TASK_USER))return;
	if(__atomic_load_n(&t->mm->nondumpable,__ATOMIC_ACQUIRE)||
		t->aux_role!=AUX_ROLE_NONE)return;
	if(!tombstone_signal_captured(sig,code,self))return;
	if(!__atomic_load_n(&tombstone_ready,__ATOMIC_ACQUIRE))return;
	if(__atomic_exchange_n(&t->tombstone_capturing,true,__ATOMIC_ACQ_REL))
		return;
	if(mutex_lock_uninterruptible(&tombstone_lock)){
		__atomic_store_n(&t->tombstone_capturing,false,__ATOMIC_RELEASE);
		return;
	}
#if defined(CONFIG_SELFTEST)
	if(tombstone_reentry_test&&__atomic_exchange_n(
		&tombstone_reentry_once,false,__ATOMIC_RELAXED
	))tombstone_capture(ctx,sig,code,address,self);
#endif
	tombstone_capture_impl(ctx,sig,code,address);
	mutex_unlock(&tombstone_lock);
	__atomic_store_n(&t->tombstone_capturing,false,__ATOMIC_RELEASE);
}
