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
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/vma.h>
#include<kernel/task/task.h>
#include<kernel/task/signal.h>
#include<kernel/task/sync.h>
#include<kernel/task/tombstone.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<dropbox.h>

#ifdef CONFIG_SELFTEST
#define TOMBSTONE_DIRECTORY "/var/log/tombstone"
#else
#define TOMBSTONE_DIRECTORY "/data/auxiliaryos/tombstone"
#endif
#define TOMBSTONE_DIRECTORY_MODE 0711
#define TOMBSTONE_FILE_MODE 0400
#define TOMBSTONE_MAX_FILES 256
#define TOMBSTONE_MAX_FILES_PER_UID 32
#define TOMBSTONE_MAX_PER_UID_PER_MINUTE 8
#define ANR_TRACE_MAX_FILES 64
#define ANR_TRACE_MAX_FILES_PER_UID 8
#define ANR_TRACE_MAX_PER_UID_PER_MINUTE 4
#define TOMBSTONE_STACK_BYTES 2048
#define TOMBSTONE_TEXT_SIZE 32768
#define TOMBSTONE_QUEUE_DEPTH 4
#define TOMBSTONE_ANR_QUEUE_DEPTH 4
#define TOMBSTONE_PATH_ATTEMPTS 8
#define TOMBSTONE_WRITE_STALLS 3
#define TOMBSTONE_TEST_LIMIT_MAX 32
#define TOMBSTONE_TMPFS_MAGIC 0x01021994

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

typedef struct tombstone_job{
	work_struct work;
	bool used,stack_valid,trace,rate_admitted;
	cpu_context ctx;
	pid_t pid,tgid;
	uid_t uid;
	gid_t gid;
	uint64_t instance;
	char name[64];
	int sig,code;
	uintn_t address;
	char data[TOMBSTONE_TEXT_SIZE];
	uint8_t stack[TOMBSTONE_STACK_BYTES];
}tombstone_job;

static bool tombstone_ready;
static bool tombstone_error_logged;
static uint64_t tombstone_sequence;
static tombstone_entry tombstone_entries[TOMBSTONE_MAX_FILES];
static tombstone_entry anr_trace_entries[ANR_TRACE_MAX_FILES];
static tombstone_job tombstone_jobs[TOMBSTONE_QUEUE_DEPTH];
static tombstone_job anr_trace_jobs[TOMBSTONE_ANR_QUEUE_DEPTH];
static spinlock tombstone_rate_lock=spinlock_initiator;
/* Opened once so a task's mount namespace cannot redirect a privileged dump. */
static file*tombstone_directory;
static workqueue*tombstone_wq;
static ipcbus_kchannel*tombstone_events;
static ipcbus_kchannel*tombstone_ready_events;
static ipcbus_kmethod*tombstone_storage_method;
static ipcbus_kmethod*tombstone_storage_release_method;
static ipcbus_kwatch*tombstone_owner_watch;
static mutex tombstone_state_lock=mutex_initiator("tombstone-state");
/* Background capture and storage attach share this ordered storage lock. */
static mutex tombstone_storage_lock=mutex_initiator("tombstone-storage");
static uint64_t tombstone_owner_bus;
static uint64_t tombstone_generation;
#if defined(CONFIG_SELFTEST)
static uint32_t tombstone_test_limit;
static uint32_t tombstone_test_rate_limit;
static uint32_t tombstone_test_ready_delay_ms;
static bool tombstone_reentry_test;
static bool tombstone_reentry_once=true;
static bool tombstone_test_allow_tmpfs;

REGISTER_CMDLINE(tombstone_test_limit){
	.key="tombstone_test_limit=",
	.type=cmd_cb_unsigned,
	.target.uint32=&tombstone_test_limit,
	.val_len=sizeof(tombstone_test_limit),
	.min.uint32=2,.max.uint32=TOMBSTONE_TEST_LIMIT_MAX,
};

REGISTER_CMDLINE(tombstone_test_rate_limit){
	.key="tombstone_test_rate_limit=",
	.type=cmd_cb_unsigned,
	.target.uint32=&tombstone_test_rate_limit,
	.val_len=sizeof(tombstone_test_rate_limit),
	.min.uint32=2,.max.uint32=32,
};

REGISTER_CMDLINE(tombstone_ready_delay_ms){
	.key="tombstone_ready_delay_ms=",
	.type=cmd_cb_unsigned,
	.target.uint32=&tombstone_test_ready_delay_ms,
	.val_len=sizeof(tombstone_test_ready_delay_ms),
	.min.uint32=1,.max.uint32=5000,
};

REGISTER_CMDLINE(tombstone_reentry_test){
	.key="tombstone_reentry_test",
	.type=cmd_cb_bool,
	.target.boolean=&tombstone_reentry_test,
	.val_len=sizeof(tombstone_reentry_test),
};

REGISTER_CMDLINE(tombstone_test_allow_tmpfs){
	.key="tombstone_test_allow_tmpfs",
	.type=cmd_cb_bool,
	.target.boolean=&tombstone_test_allow_tmpfs,
	.val_len=sizeof(tombstone_test_allow_tmpfs),
};
#endif

static size_t tombstone_file_limit(void){
#if defined(CONFIG_SELFTEST)
	if(tombstone_test_limit)return tombstone_test_limit;
#endif
	return TOMBSTONE_MAX_FILES;
}

static size_t anr_trace_file_limit(void){
#if defined(CONFIG_SELFTEST)
	if(tombstone_test_limit)return tombstone_test_limit;
#endif
	return ANR_TRACE_MAX_FILES;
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
	tombstone_buffer*b,const uint8_t*bytes,uintn_t stack_pointer,bool valid
){
	uintn_t start=stack_pointer&~(uintn_t)15;
	tombstone_append(b,"stack:\n");
	if(!valid){
		tombstone_append(b,"  <unreadable>\n");
		return;
	}
	for(size_t offset=0;offset<TOMBSTONE_STACK_BYTES;offset+=16){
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
	file*directory,
	char*path,size_t path_size,const tombstone_job*job,
	char*created_name,size_t created_name_size,uint64_t*created_sequence
){
	file*fo=NULL;
	char name[FILE_NAME_MAX],pending[FILE_NAME_MAX];
	uint64_t winner;
	uint64_t sequence=__atomic_add_fetch(
		&tombstone_sequence,1,__ATOMIC_RELAXED
	);
	for(unsigned attempt=0;attempt<TOMBSTONE_PATH_ATTEMPTS;attempt++){
		int result,written;
		written=snprintf(name,sizeof(name),"%s%d-%u-%llu-%016llx.txt",
			job->trace?"anr-":"tombstone-",
			(int)job->pid,(unsigned)job->uid,
			(unsigned long long)job->instance,
			(unsigned long long)(sequence+attempt));
		if(written<0||(size_t)written>=sizeof(name))return NULL;
		written=snprintf(pending,sizeof(pending),".%s%d-%llu-%016llx.pending",
			job->trace?"anr-":"tombstone-",
			(int)job->pid,(unsigned long long)job->instance,
			(unsigned long long)(sequence+attempt));
		if(written<0||(size_t)written>=sizeof(pending))return NULL;
		result=file_create_owner(directory,&fo,pending,
			FILE_RW|FILE_EXCL,TOMBSTONE_FILE_MODE,0,0);
		if(!result){
			winner=sequence+attempt;
			written=snprintf(path,path_size,"%s",name);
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
		if(result!=EEXIST){
			log_warn("cannot create tombstone staging file: %s",
				strerror(result));
			break;
		}
	}
	return NULL;
}

static bool tombstone_entry_valid(file*directory,const tombstone_entry*entry){
	file*fo=NULL;
	file_perm perm;
	bool valid=false;
	if(file_open_mode(directory,&fo,entry->name,FILE_PATH,0))
		return false;
	if(fo->type==FILE_NORMAL&&!file_get_perm(fo,&perm)){
		valid=perm.uid==0&&perm.gid==0&&
			(perm.mode&07777)==TOMBSTONE_FILE_MODE;
		file_perm_fini(&perm);
	}
	file_unref(fo);
	return valid;
}

typedef struct tombstone_rate{
	uid_t uid;
	unsigned count;
	uint64_t since_ms;
}tombstone_rate;

static bool tombstone_admit(uid_t uid,unsigned limit,bool anr){
	static tombstone_rate fatal_rates[TOMBSTONE_MAX_FILES];
	static tombstone_rate anr_rates[ANR_TRACE_MAX_FILES];
	tombstone_rate*rates=anr?anr_rates:fatal_rates;
	size_t rate_count=anr?ARRAY_SIZE(anr_rates):ARRAY_SIZE(fatal_rates);
	tombstone_rate*free_entry=NULL;
	uint64_t now=timer_read_milliseconds();
	uintn_t flags=spinlock_lock_irqsave(&tombstone_rate_lock);
	for(size_t index=0;index<rate_count;index++){
		tombstone_rate*rate=&rates[index];
		if(!rate->count||now-rate->since_ms>=60000){
			if(!free_entry)free_entry=rate;
		}else if(rate->uid==uid){
			if(rate->count>=limit){
				spinlock_unlock_irqrestore(&tombstone_rate_lock,flags);
				return false;
			}
			rate->count++;
			spinlock_unlock_irqrestore(&tombstone_rate_lock,flags);
			return true;
		}
	}
	if(!free_entry){
		spinlock_unlock_irqrestore(&tombstone_rate_lock,flags);
		return false;
	}
	*free_entry=(tombstone_rate){.uid=uid,.count=1,.since_ms=now};
	spinlock_unlock_irqrestore(&tombstone_rate_lock,flags);
	return true;
}

static int tombstone_ring_prepare(
	file*directory,tombstone_entry*entries,size_t entry_count,
	size_t limit,size_t uid_limit,unsigned rate_limit,bool anr,
	bool rate_admitted,
	uid_t uid,size_t*slot
){
	size_t count = 0, oldest_same = SIZE_MAX, oldest_global = SIZE_MAX;
	size_t free_slot=SIZE_MAX;
	size_t uid_count=0;
	uint64_t oldest_same_sequence=UINT64_MAX,oldest_global_sequence=UINT64_MAX;
	unsigned test_rate=rate_limit;
#if defined(CONFIG_SELFTEST)
	if(tombstone_test_rate_limit)test_rate=tombstone_test_rate_limit;
#endif
	if(!rate_admitted&&!tombstone_admit(uid,test_rate,anr))return EAGAIN;
	for(size_t index=0;index<entry_count;index++){
		tombstone_entry*entry=&entries[index];
		if(!entry->used){
			if(free_slot==SIZE_MAX)free_slot=index;
			continue;
		}
		if(!tombstone_entry_valid(directory,entry)){
			entry->used=false;
			if(free_slot==SIZE_MAX)free_slot=index;
			continue;
		}
		count++;
		if(entry->sequence<oldest_global_sequence){
			oldest_global_sequence=entry->sequence;
			oldest_global=index;
		}
		if(entry->uid==uid){
			uid_count++;
			if(entry->sequence<oldest_same_sequence){
				oldest_same_sequence=entry->sequence;
				oldest_same=index;
			}
		}
	}
	if(uid_count>=uid_limit||count>=limit){
		size_t victim = uid_count>=uid_limit?
			oldest_same:oldest_global;
		if(victim==SIZE_MAX)return ENOSPC;
		// the victim keeps its slot and file until the new report is published
		free_slot=victim;
	}
	if(free_slot==SIZE_MAX)return ENOSPC;
	*slot=free_slot;
	return 0;
}

static void tombstone_ring_record(
	tombstone_entry*entries,size_t slot,const char*name,
	uint64_t sequence,uid_t uid
){
	tombstone_entry*entry=&entries[slot];
	entry->used=true;
	entry->sequence=sequence;
	entry->uid=uid;
	strlcpy(entry->name,name,sizeof(entry->name));
}

typedef struct tombstone_rebuild_item{
	uid_t uid;
	uint64_t sequence;
	bool anr;
	char name[FILE_NAME_MAX];
}tombstone_rebuild_item;

static bool tombstone_parse_name(const char*name,uid_t*uid,uint64_t*sequence){
	const char*part;
	char*end;
	unsigned long pid_value,uid_value;
	unsigned long long instance,sequence_value;
	if(!strncmp(name,"tombstone-",10))part=name+10;
	else if(!strncmp(name,"anr-",4))part=name+4;
	else return false;
	if(*part<'1'||*part>'9')return false;
	errno=0;pid_value=strtoul(part,&end,10);
	if(errno||end==part||*end!='-'||pid_value>INT32_MAX)return false;
	part=end+1;
	if(*part<'0'||*part>'9')return false;
	errno=0;uid_value=strtoul(part,&end,10);
	if(errno||end==part||*end!='-'||uid_value>UINT32_MAX)return false;
	part=end+1;
	if(*part<'0'||*part>'9')return false;
	errno=0;instance=strtoull(part,&end,10);
	if(errno||end==part||*end!='-')return false;
	part=end+1;
	if(!((*part>='0'&&*part<='9')||(*part>='a'&&*part<='f')||
		(*part>='A'&&*part<='F')))return false;
	errno=0;sequence_value=strtoull(part,&end,16);
	if(errno||end==part||strcmp(end,".txt")||sequence_value==UINT64_MAX)
		return false;
	(void)instance;
	*uid=(uid_t)uid_value;
	*sequence=(uint64_t)sequence_value;
	return true;
}

static bool tombstone_rebuild_remove(file*directory,const char*name,
	bool*sync_needed){
	int result=file_remove_name_kernel(directory,name);
	if(result==0||result==ENOENT){
		*sync_needed=true;
		return true;
	}
	log_warn("cannot remove stale tombstone %s: %s",name,strerror(result));
	return false;
}

static void tombstone_rebuild_ring_locked(file*directory){
	char name[FILE_NAME_MAX];
	tombstone_rebuild_item*items=NULL;
	size_t count=0,capacity=0;
	bool sync_needed=false;
	memset(tombstone_entries,0,sizeof(tombstone_entries));
	memset(anr_trace_entries,0,sizeof(anr_trace_entries));
	for(size_t index=0;;index++){
		file*fo=NULL;
		file_perm perm;
		uid_t uid;
		uint64_t sequence;
		if(file_readdir(directory,index,name,sizeof(name)))break;
		if((!strncmp(name,".tombstone-",11)||!strncmp(name,".anr-",5))&&strlen(name)>8&&
		   !strcmp(name+strlen(name)-8,".pending")){
			tombstone_rebuild_remove(directory,name,&sync_needed);
			continue;
		}
		if(!tombstone_parse_name(name,&uid,&sequence))continue;
		if(file_open_mode(directory,&fo,name,FILE_PATH,0)||
		   fo->type!=FILE_NORMAL||file_get_perm(fo,&perm)||perm.uid||perm.gid||
		   (perm.mode&07777)!=TOMBSTONE_FILE_MODE){
			if(fo)file_unref(fo);
			tombstone_rebuild_remove(directory,name,&sync_needed);
			continue;
		}
		file_perm_fini(&perm);
		file_unref(fo);
		if(count==capacity){
			size_t next=capacity?capacity*2:64;
			tombstone_rebuild_item*grown=realloc(items,next*sizeof(*items));
			if(!grown){
				log_warn("cannot rebuild tombstone ring: out of memory");
				free(items);return;
			}
			items=grown;capacity=next;
		}
		items[count].uid=uid;
		items[count].sequence=sequence;
		items[count].anr=!strncmp(name,"anr-",4);
		strlcpy(items[count].name,name,sizeof(items[count].name));
		count++;
		if(sequence>=tombstone_sequence)tombstone_sequence=sequence+1;
	}
	for(size_t index=1;index<count;index++){
		tombstone_rebuild_item item=items[index];
		size_t at=index;
		while(at&&items[at-1].sequence>item.sequence){
			items[at]=items[at-1];
			at--;
		}
		items[at]=item;
	}
	for(size_t item_index=0;item_index<count;item_index++){
		tombstone_rebuild_item*item=&items[item_index];
		tombstone_entry*entries=item->anr?anr_trace_entries:tombstone_entries;
		size_t entry_count=item->anr?ARRAY_SIZE(anr_trace_entries):
			ARRAY_SIZE(tombstone_entries);
		size_t file_limit=item->anr?anr_trace_file_limit():tombstone_file_limit();
		size_t uid_limit=item->anr?ANR_TRACE_MAX_FILES_PER_UID:
			TOMBSTONE_MAX_FILES_PER_UID;
		size_t oldest_same=SIZE_MAX,oldest_global=SIZE_MAX,free_slot=SIZE_MAX;
		size_t same_count=0,used=0;
		for(size_t slot=0;slot<entry_count;slot++){
			tombstone_entry*entry=&entries[slot];
			if(!entry->used){if(free_slot==SIZE_MAX)free_slot=slot;continue;}
			used++;
			if(oldest_global==SIZE_MAX||entry->sequence<
				 entries[oldest_global].sequence)oldest_global=slot;
			if(entry->uid==item->uid){
				same_count++;
			if(oldest_same==SIZE_MAX||entry->sequence<
				entries[oldest_same].sequence)oldest_same=slot;
			}
		}
		if(same_count>=uid_limit){
			if(oldest_same==SIZE_MAX||!tombstone_rebuild_remove(directory,
				entries[oldest_same].name,&sync_needed))continue;
			entries[oldest_same].used=false;
			used--;free_slot=oldest_same;
		}
		if(used>=file_limit){
			oldest_global=SIZE_MAX;
			for(size_t slot=0;slot<entry_count;slot++)
				if(entries[slot].used&&
				   (oldest_global==SIZE_MAX||entries[slot].sequence<
					entries[oldest_global].sequence))oldest_global=slot;
			if(oldest_global==SIZE_MAX||!tombstone_rebuild_remove(directory,
				entries[oldest_global].name,&sync_needed))continue;
			entries[oldest_global].used=false;
			used--;free_slot=oldest_global;
		}
		for(size_t slot=0;slot<entry_count;slot++)
			if(entries[slot].used&&
			   entries[slot].sequence==item->sequence){
				tombstone_rebuild_remove(directory,item->name,&sync_needed);
				free_slot=SIZE_MAX;break;
			}
		if(free_slot==SIZE_MAX)continue;
		tombstone_ring_record(entries,free_slot,item->name,
			item->sequence,item->uid);
	}
	free(items);
	if(sync_needed&&file_sync(directory))
		log_warn("cannot sync rebuilt tombstone directory");
}

#if defined(CONFIG_SELFTEST)
static void tombstone_rebuild_ring(file*directory)
{
	if(mutex_lock_uninterruptible(&tombstone_storage_lock))return;
	tombstone_rebuild_ring_locked(directory);
	mutex_unlock(&tombstone_storage_lock);
}
#endif

static void tombstone_publish_event(file*fo,const tombstone_job*job,
	const char*name,uint64_t sequence){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	file*files[]={fo};
	if(!tombstone_events||file_set_pos(fo,0))return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"type");ipcbus_write_string(&writer,
		job->trace?"anr":"tombstone");
	ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,job->uid);
	ipcbus_write_key(&writer,"sequence");ipcbus_write_int(&writer,sequence);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,name);
	ipcbus_write_key(&writer,"credential");ipcbus_write_string(&writer,"kernel");
	ipcbus_write_key(&writer,"file");ipcbus_write_fd(&writer,0);
	ipcbus_write_map_end(&writer);
	if(!ipcbus_writer_finish(&writer,&data,&length))
		if(ipcbus_kchannel_send_files(tombstone_events,0,data,length,files,1))
			log_warn("cannot publish tombstone event");
	ipcbus_writer_fini(&writer);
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

#if defined(CONFIG_SELFTEST)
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
		if(permissions.uid||permissions.gid){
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
#endif

static void tombstone_publish_ready_state(bool ready){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	if(!tombstone_ready_events)return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"ready");ipcbus_write_bool(&writer,ready);
	ipcbus_write_key(&writer,"credential");ipcbus_write_string(&writer,"kernel");
	ipcbus_write_map_end(&writer);
	if(!ipcbus_writer_finish(&writer,&data,&length)&&
	   ipcbus_kchannel_send(tombstone_ready_events,data,length))
		log_warn("cannot publish tombstone storage readiness");
	ipcbus_writer_fini(&writer);
}

static void tombstone_publish_ready(void){
	tombstone_publish_ready_state(true);
}

static void tombstone_owner_gone(uint64_t bus,void*priv)
{
	file*old=NULL;
	ipcbus_kwatch*watch=NULL;
	bool released=false;
	(void)priv;
	if(mutex_lock_uninterruptible(&tombstone_state_lock))return;
	if(tombstone_owner_bus==bus){
		released=true;
		tombstone_owner_bus=0;
		tombstone_generation++;
		old=tombstone_directory;
		tombstone_directory=NULL;
		__atomic_store_n(&tombstone_ready,false,__ATOMIC_RELEASE);
		watch=tombstone_owner_watch;
		tombstone_owner_watch=NULL;
	}
	mutex_unlock(&tombstone_state_lock);
	if(old&&mutex_lock_uninterruptible(&tombstone_storage_lock)){
		file_unref(old);
		old=NULL;
	}
	if(old)mutex_unlock(&tombstone_storage_lock);
	if(old)file_unref(old);
	if(watch)ipcbus_kwatch_cancel(watch);
	if(released)tombstone_publish_ready_state(false);
}

static int tombstone_storage_release_call(ipcbus_kcall*call,void*priv)
{
	uid_t uid;
	uint64_t bus;
	file*old=NULL;
	ipcbus_kwatch*watch=NULL;
	(void)priv;
	ipcbus_kcall_creds(call,&uid,NULL);
	bus=ipcbus_kcall_bus(call);
	if(uid||!bus)return -EPERM;
	if(mutex_lock_uninterruptible(&tombstone_state_lock))return -EINTR;
	if(tombstone_owner_bus!=bus){
		mutex_unlock(&tombstone_state_lock);
		return -EPERM;
	}
	tombstone_owner_bus=0;
	tombstone_generation++;
	old=tombstone_directory;
	tombstone_directory=NULL;
	__atomic_store_n(&tombstone_ready,false,__ATOMIC_RELEASE);
	watch=tombstone_owner_watch;
	tombstone_owner_watch=NULL;
	mutex_unlock(&tombstone_state_lock);
	if(old&&mutex_lock_uninterruptible(&tombstone_storage_lock)){
		file_unref(old);
		old=NULL;
	}
	if(old)mutex_unlock(&tombstone_storage_lock);
	if(old)file_unref(old);
	if(watch)ipcbus_kwatch_cancel(watch);
	tombstone_publish_ready_state(false);
	return 0;
}

static int tombstone_storage_ready_call(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	file*directory=ipcbus_kcall_file(call,ipcbus_view_get(request,"directory"));
	file*old=NULL;
	file_perm permissions;
	struct statfs stats;
	uid_t uid;
	uint64_t bus;
	uint64_t generation;
	ipcbus_kwatch*watch=NULL;
	bool same,attached=false,valid=false;
	(void)priv;
	ipcbus_kcall_creds(call,&uid,NULL);
	bus=ipcbus_kcall_bus(call);
	if(uid||!bus||!directory||directory->type!=FILE_FOLDER){
		if(directory)file_unref(directory);
		return -EPERM;
	}
	if(file_get_perm(directory,&permissions)){
		file_unref(directory);
		return -EACCES;
	}
	if(permissions.uid||permissions.gid||
		(permissions.mode&07777)!=TOMBSTONE_DIRECTORY_MODE||
		file_statfs(directory,&stats)){
		file_perm_fini(&permissions);
		file_unref(directory);
		return -EACCES;
	}
	file_perm_fini(&permissions);
	if(stats.f_type!=0xef53
#if defined(CONFIG_SELFTEST)
		&&!(stats.f_type==TOMBSTONE_TMPFS_MAGIC&&tombstone_test_allow_tmpfs)
#endif
	){
		file_unref(directory);
		return -EACCES;
	}
	if(mutex_lock_uninterruptible(&tombstone_state_lock)){
		file_unref(directory);
		return -EINTR;
	}
	same=tombstone_directory&&directory->fs==tombstone_directory->fs&&
		directory->ino==tombstone_directory->ino;
#if defined(CONFIG_SELFTEST)
	if(tombstone_directory&&!tombstone_owner_bus&&!same&&
		tombstone_test_allow_tmpfs){
		old=tombstone_directory;
		tombstone_directory=NULL;
		tombstone_generation++;
		__atomic_store_n(&tombstone_ready,false,__ATOMIC_RELEASE);
	}
#endif
	if(tombstone_directory){
		if(!same||(tombstone_owner_bus&&tombstone_owner_bus!=bus)){
			mutex_unlock(&tombstone_state_lock);
			if(old)file_unref(old);
			file_unref(directory);
			return -EBUSY;
		}
		if(!tombstone_owner_bus){
			tombstone_owner_bus=bus;
			tombstone_generation++;
			if(ipcbus_kcall_watch_bus(call,tombstone_owner_gone,NULL,&watch)){
				tombstone_owner_bus=0;
				mutex_unlock(&tombstone_state_lock);
				if(old)file_unref(old);
				file_unref(directory);
				return -ECONNRESET;
			}
			tombstone_owner_watch=watch;
		}
		generation=tombstone_generation;
		attached=true;
	}else{
		tombstone_directory=file_ref(directory);
		tombstone_owner_bus=bus;
		tombstone_generation++;
		generation=tombstone_generation;
		if(ipcbus_kcall_watch_bus(call,tombstone_owner_gone,NULL,&watch)){
			old=tombstone_directory;
			tombstone_owner_bus=0;
			tombstone_directory=NULL;
			tombstone_generation++;
			mutex_unlock(&tombstone_state_lock);
			if(old)file_unref(old);
			file_unref(directory);
			return -ECONNRESET;
		}
		tombstone_owner_watch=watch;
	}
	mutex_unlock(&tombstone_state_lock);
	if(old){
		if(mutex_lock_uninterruptible(&tombstone_storage_lock)){
			file_unref(old);
			old=NULL;
		}else{
			file_unref(old);
			mutex_unlock(&tombstone_storage_lock);
		}
	}
	if(mutex_lock_uninterruptible(&tombstone_storage_lock)){
		file_unref(directory);
		return -EINTR;
	}
	if(!attached)tombstone_rebuild_ring_locked(directory);
	mutex_unlock(&tombstone_storage_lock);
	if(!mutex_lock_uninterruptible(&tombstone_state_lock)){
		valid=tombstone_directory&&tombstone_owner_bus==bus&&
			tombstone_generation==generation&&
			tombstone_directory->fs==directory->fs&&
			tombstone_directory->ino==directory->ino;
		if(valid)__atomic_store_n(&tombstone_ready,true,__ATOMIC_RELEASE);
		mutex_unlock(&tombstone_state_lock);
	}
	file_unref(directory);
	if(!valid)return -ECONNRESET;
	tombstone_publish_ready();
	/* Let the Dropbox regression inject a fault before this call replies. */
#if defined(CONFIG_SELFTEST)
	if(tombstone_test_ready_delay_ms)
		task_msleep(tombstone_test_ready_delay_ms);
#endif
	return 0;
}

static void tombstone_work(work_struct*work);

void tombstone_init(void){
	if(!(tombstone_wq=alloc_ordered_workqueue("tombstone",0)))goto fail;
	for(size_t index=0;index<ARRAY_SIZE(tombstone_jobs);index++)
		INIT_WORK(&tombstone_jobs[index].work,tombstone_work);
	for(size_t index=0;index<ARRAY_SIZE(anr_trace_jobs);index++)
		INIT_WORK(&anr_trace_jobs[index].work,tombstone_work);
	(void)ipcbus_kchannel_create_mode(DROPBOX_KERNEL_PATH,DROPBOX_EVENT_CHANNEL,0440,
		&tombstone_events);
	(void)ipcbus_kchannel_create_mode(DROPBOX_KERNEL_PATH,DROPBOX_READY_CHANNEL,0440,
		&tombstone_ready_events);
	(void)ipcbus_kmethod_create_group(DROPBOX_KERNEL_PATH,DROPBOX_STORAGE_METHOD,0,0,0600,
		tombstone_storage_ready_call,NULL,&tombstone_storage_method);
	(void)ipcbus_kmethod_create_group(DROPBOX_KERNEL_PATH,
		DROPBOX_STORAGE_RELEASE_METHOD,0,0,0600,
		tombstone_storage_release_call,NULL,&tombstone_storage_release_method);
#if defined(CONFIG_SELFTEST)
	tombstone_directory=tombstone_open_directory(TOMBSTONE_DIRECTORY,
		TOMBSTONE_DIRECTORY_MODE,true);
	if(tombstone_directory)tombstone_rebuild_ring(tombstone_directory);
	__atomic_store_n(&tombstone_ready,tombstone_directory!=NULL,__ATOMIC_RELEASE);
#endif
	return;
	fail:
	log_warn("tombstone capture disabled");
}

static void tombstone_format_snapshot(
	tombstone_buffer*buffer,const tombstone_job*job,cpu_context*ctx,int sig,int code,uintn_t address,
	const uint8_t*stack_bytes,bool stack_valid
){
	buffer->length=0;
	tombstone_append(buffer,"AuxiliaryOS %s\n",job->trace?"ANR trace":"tombstone");
	tombstone_append(buffer,"pid: %d\n",(int)job->tgid);
	tombstone_append(buffer,"tid: %d\n",(int)job->pid);
	tombstone_append(buffer,"name: %s\n",job->name);
	tombstone_append(buffer,"uid: %u\n",(unsigned)job->uid);
	tombstone_append(buffer,"gid: %u\n",(unsigned)job->gid);
	if(!job->trace){
		tombstone_append(buffer,"signal: %d (%s)\n",sig,
			tombstone_signal_name(sig));
		tombstone_append(buffer,"code: %d\n",code);
		if(code>SI_USER&&code<SI_KERNEL)
			tombstone_append(buffer,"address: 0x%llx\n",
				(unsigned long long)address);
	}
	tombstone_registers(buffer,ctx);
	tombstone_stack(buffer,stack_bytes,tombstone_stack_pointer(ctx),stack_valid);
}

static void tombstone_capture_impl(tombstone_buffer*buffer,const tombstone_job*job){
	file*directory=NULL;
	file*fo=NULL;
	char path[FILE_PATH_MAX],name[FILE_NAME_MAX];
	uint64_t sequence;
	size_t slot;
	tombstone_entry*entries=job->trace?anr_trace_entries:tombstone_entries;
	size_t entry_count=job->trace?ARRAY_SIZE(anr_trace_entries):
		ARRAY_SIZE(tombstone_entries);
	size_t file_limit=job->trace?anr_trace_file_limit():tombstone_file_limit();
	size_t uid_limit=job->trace?ANR_TRACE_MAX_FILES_PER_UID:
		TOMBSTONE_MAX_FILES_PER_UID;
	unsigned rate_limit=job->trace?ANR_TRACE_MAX_PER_UID_PER_MINUTE:
		TOMBSTONE_MAX_PER_UID_PER_MINUTE;
	int result;
	bool storage_locked=false;
	if(mutex_lock_uninterruptible(&tombstone_state_lock))goto out;
	if(tombstone_directory)directory=file_ref(tombstone_directory);
	mutex_unlock(&tombstone_state_lock);
	if(!directory)goto out;
	if(mutex_lock_uninterruptible(&tombstone_storage_lock))goto out;
	storage_locked=true;
	tombstone_rebuild_ring_locked(directory);
	if((result=tombstone_ring_prepare(directory,entries,entry_count,
		file_limit,uid_limit,rate_limit,job->trace,job->rate_admitted,
		job->uid,&slot))!=0){
		if(!__atomic_exchange_n(&tombstone_error_logged,true,__ATOMIC_RELAXED))
			log_warn("cannot rotate tombstone: %s",strerror(result));
		goto out;
	}
	fo=tombstone_create(directory,path,sizeof(path),job,name,sizeof(name),&sequence);
	if(!fo){
		if(!__atomic_exchange_n(&tombstone_error_logged,true,__ATOMIC_RELAXED))
			log_warn("cannot create tombstone");
		goto out;
	}
	tombstone_append(buffer,"sequence: %llu\n",
		(unsigned long long)sequence);
	if(!tombstone_write_all(fo,buffer->data,buffer->length) || file_sync(fo)){
		log_warn("cannot write %s",path);
		(void)file_remove_kernel(fo);
	}else{
			result=file_rename(fo,directory,name);
		if(result){
			log_warn("cannot publish %s",path);
			(void)file_remove_kernel(fo);
			}else if(file_sync(directory)){
			log_warn("cannot sync %s",path);
				(void)file_remove_name_kernel(directory,name);
		}else{
			// only now drop the report this one replaces; a rebuild retries a failure
			if(entries[slot].used){
				result=file_remove_name_kernel(directory,entries[slot].name);
				if(result&&result!=ENOENT)
					log_warn("cannot remove %s: %s",entries[slot].name,strerror(result));
			}
			tombstone_publish_event(fo,job,name,sequence);
			tombstone_ring_record(entries,slot,name,sequence,job->uid);
			log_debug("tombstone for task %d written to %s",(int)job->pid,path);
		}
	}
	out:
	if(fo)file_unref(fo);
	if(storage_locked)mutex_unlock(&tombstone_storage_lock);
	if(directory)file_unref(directory);
}

static void tombstone_work(work_struct*work){
	tombstone_job*job=container_of_work(work,tombstone_job,work);
	tombstone_buffer buffer={.data=job->data,.capacity=sizeof(job->data)};
	tombstone_format_snapshot(&buffer,job,&job->ctx,job->sig,job->code,job->address,
		job->stack,job->stack_valid);
	tombstone_capture_impl(&buffer,job);
	__atomic_store_n(&job->used,false,__ATOMIC_RELEASE);
}

static tombstone_job*tombstone_queue_capture(
	task*t,cpu_context*ctx,int sig,int code,uintn_t address,bool trace
){
	tombstone_job*job=NULL;
	for(size_t index=0;index<ARRAY_SIZE(tombstone_jobs);index++){
		bool expected=false;
		if(__atomic_compare_exchange_n(&tombstone_jobs[index].used,&expected,true,
		   false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
			job=&tombstone_jobs[index];
			break;
		}
	}
	if(!job)return NULL;
	job->pid=t->pid;
	job->tgid=t->tgid;
	job->uid=t->euid;
	job->gid=t->egid;
	job->instance=t->instance;
	strlcpy(job->name,t->name?:"(unnamed)",sizeof(job->name));
	job->ctx=*ctx;
	job->sig=sig;
	job->code=code;
	job->address=address;
	job->trace=trace;
	job->stack_valid=false;
	{
		uintn_t start=tombstone_stack_pointer(ctx)&~(uintn_t)15;
		if(start>=VIRT_USER_START&&start<VIRT_USER_END&&
		   start<=VIRT_USER_END-sizeof(job->stack))
			job->stack_valid=!mm_copy_from_user_nofault(
				t->mm,job->stack,start,sizeof(job->stack));
	}
	if(queue_work(tombstone_wq,&job->work))return job;
	__atomic_store_n(&job->used,false,__ATOMIC_RELEASE);
	return NULL;
}

static tombstone_job*tombstone_trace_queue_capture(
	task*t,const task_ptrace_snapshot_data*snapshot
){
	tombstone_job*job=NULL;
	for(size_t index=0;index<ARRAY_SIZE(anr_trace_jobs);index++){
		bool expected=false;
		if(__atomic_compare_exchange_n(&anr_trace_jobs[index].used,&expected,true,
		   false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
			job=&anr_trace_jobs[index];
			break;
		}
	}
	if(!job)return NULL;
	job->pid=snapshot->pid;
	job->tgid=snapshot->tgid;
	job->uid=snapshot->uid;
	job->gid=snapshot->gid;
	job->instance=snapshot->instance;
	strlcpy(job->name,snapshot->name,sizeof(job->name));
	job->ctx=snapshot->frame;
	job->sig=0;
	job->code=0;
	job->address=0;
	job->trace=true;
	job->rate_admitted=false;
	job->stack_valid=false;
	{
		uintn_t start=tombstone_stack_pointer(&snapshot->frame)&~(uintn_t)15;
		if(start>=VIRT_USER_START&&start<VIRT_USER_END&&
		   start<=VIRT_USER_END-sizeof(job->stack))
			job->stack_valid=!mm_copy_from_user_nofault(
				snapshot->mm,job->stack,start,sizeof(job->stack));
	}
	if(!tombstone_admit(snapshot->uid,ANR_TRACE_MAX_PER_UID_PER_MINUTE,true)){
		__atomic_store_n(&job->used,false,__ATOMIC_RELEASE);
		return NULL;
	}
	job->rate_admitted=true;
	if(!task_ptrace_snapshot_mm_valid(t,snapshot)){
		__atomic_store_n(&job->used,false,__ATOMIC_RELEASE);
		return NULL;
	}
	if(queue_work(tombstone_wq,&job->work))return job;
	__atomic_store_n(&job->used,false,__ATOMIC_RELEASE);
	return NULL;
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
#if defined(CONFIG_SELFTEST)
	if(tombstone_reentry_test&&__atomic_exchange_n(
		&tombstone_reentry_once,false,__ATOMIC_RELAXED
	))tombstone_capture(ctx,sig,code,address,self);
#endif
	(void)tombstone_queue_capture(t,ctx,sig,code,address,false);
	__atomic_store_n(&t->tombstone_capturing,false,__ATOMIC_RELEASE);
}

int tombstone_trace(task*t){
	task_ptrace_snapshot_data snapshot;
	tombstone_job*job;
	int result;
	bool ready;
	if(!t)return EINVAL;
	if(!__atomic_load_n(&tombstone_ready,__ATOMIC_ACQUIRE))return ENODEV;
	if(mutex_lock_uninterruptible(&tombstone_state_lock))return EBUSY;
	ready=tombstone_directory!=NULL;
	mutex_unlock(&tombstone_state_lock);
	if(!ready)return ENODEV;
	result=task_ptrace_snapshot(t,TASK_PTRACE_FSCREDS,&snapshot);
	if(result)return result;
	job=tombstone_trace_queue_capture(t,&snapshot);
	task_ptrace_snapshot_release(&snapshot);
	return job?0:EAGAIN;
}
