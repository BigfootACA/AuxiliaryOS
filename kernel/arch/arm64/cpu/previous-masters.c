/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "previous-masters"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kref.h>
#include<kernel/core/log.h>
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include"previous-masters.h"

#define DFR0_FIELD(_id,_shift) (((_id)>>(_shift))&0xfU)
#define DFR0_PMSVER_SHIFT 32U
#define DFR0_TRACE_BUFFER_SHIFT 44U
/* TRBIDR_EL1.P and PMBIDR_EL1.P: a higher exception level has the buffer, and traps the rest. */
#define BUFFER_ID_P BIT(4)
#define BUFFER_LIMIT_E BIT(0)
#define CPU_ANSWER_MS 1000U

typedef struct trace_check{
	struct kref ref;
	completion done;
	previous_sysreg_read read;
	bool active;
}trace_check;

bool previous_cpu_traces(previous_sysreg_read read){
	uint64_t features=read(PREVIOUS_DEBUG_FEATURES);
	if(DFR0_FIELD(features,DFR0_TRACE_BUFFER_SHIFT)&&!(read(PREVIOUS_TRACE_ID)&BUFFER_ID_P)&&
		(read(PREVIOUS_TRACE_LIMIT)&BUFFER_LIMIT_E))return true;
	return DFR0_FIELD(features,DFR0_PMSVER_SHIFT)&&!(read(PREVIOUS_PROFILE_ID)&BUFFER_ID_P)&&
		(read(PREVIOUS_PROFILE_LIMIT)&BUFFER_LIMIT_E);
}

static void trace_check_release(struct kref*ref){
	free(container_of(ref,trace_check,ref));
}

static int trace_check_task(void*arg){
	trace_check*check=arg;
	check->active=previous_cpu_traces(check->read);
	complete(&check->done);
	kref_put(&check->ref,trace_check_release);
	return 0;
}

/* Asked on the CPU itself. One that does not answer in time may answer later, and then frees the question. */
static int cpu_ask(size_t index,previous_sysreg_read read,bool*active){
	trace_check*check=zalloc(sizeof(*check));
	task*worker;
	int r;
	if(!check)return ENOMEM;
	kref_init(&check->ref);
	completion_init(&check->done,"previous-masters");
	check->read=read;
	if(!(worker=task_create_kernel_ex("previous-masters",trace_check_task,check,TASK_PRIORITY_DEFAULT,true))){
		r=ENOMEM;
		goto out;
	}
	kref_get(&check->ref);
	if((r=task_bind_cpu(worker,(int)index))||(r=task_start(worker))){
		task_free(worker);
		kref_put(&check->ref,trace_check_release);
		goto out;
	}
	if(!(r=wait_for_completion_uninterruptible_timeout(&check->done,CPU_ANSWER_MS)))*active=check->active;
out:
	kref_put(&check->ref,trace_check_release);
	return r;
}

const char*previous_cpus_check(previous_sysreg_read read){
	for(size_t i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		cpu_status status=c?__atomic_load_n(&c->status,__ATOMIC_ACQUIRE):CPU_STOPPED;
		bool active=true;
		int r;
		/* A CPU that is off traces nothing, and comes up with both buffers off. */
		if(status==CPU_STOPPED)continue;
		if(status!=CPU_RUNNING){
			log_warn("CPU %"FMT_S" is neither off nor running",i);
			return "a CPU's trace buffer cannot be checked";
		}
		if((r=cpu_ask(i,read,&active))){
			log_warn("CPU %"FMT_S" trace buffers not checked: %s",i,strerror(r));
			return "a CPU's trace buffer cannot be checked";
		}
		if(active){
			log_warn("CPU %"FMT_S" still has a trace buffer on",i);
			return "a CPU still writes a trace buffer";
		}
	}
	return NULL;
}

const char*previous_remotes_check(fdt tree,previous_remote_look look){
	int depth=0;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		const char*name=fdt_get_name(tree,node,NULL);
		previous_remote remote;
		if(!name||!fdt_is_enabled(tree,node))continue;
		remote=look(tree,node);
		if(remote==PREVIOUS_REMOTE_STOPPED)continue;
		if(remote==PREVIOUS_REMOTE_RUNNING){
			log_warn("%s may still run what the old system started",name);
			return "a remote processor may still run for the old system";
		}
		/* The generic name of the binding: one nothing here can ask. */
		if(!strncmp(name,"remoteproc",strlen("remoteproc"))){
			log_warn("%s has no driver",name);
			return "a remote processor has no driver";
		}
	}
	return NULL;
}

static uint64_t hardware_read(previous_sysreg reg){
	uint64_t value=0;
	switch(reg){
		case PREVIOUS_DEBUG_FEATURES:__asm__ volatile("mrs %0,id_aa64dfr0_el1":"=r"(value));break;
		case PREVIOUS_TRACE_ID:__asm__ volatile("mrs %0,S3_0_C9_C11_7":"=r"(value));break;
		case PREVIOUS_TRACE_LIMIT:__asm__ volatile("mrs %0,S3_0_C9_C11_0":"=r"(value));break;
		case PREVIOUS_PROFILE_ID:__asm__ volatile("mrs %0,S3_0_C9_C10_7":"=r"(value));break;
		case PREVIOUS_PROFILE_LIMIT:__asm__ volatile("mrs %0,S3_0_C9_C10_0":"=r"(value));break;
	}
	return value;
}

static previous_remote hardware_look(fdt tree,int node){
	device*dev=device_find_by_node(tree,node);
	remoteproc*rproc=dev?remoteproc_get_by_device(dev):NULL;
	previous_remote remote=PREVIOUS_REMOTE_NONE;
	if(!rproc)return remote;
	remote=remoteproc_previous_running(rproc)?PREVIOUS_REMOTE_RUNNING:PREVIOUS_REMOTE_STOPPED;
	remoteproc_put(rproc);
	return remote;
}

const char*previous_masters_running(void){
	const char*why;
	if(!fdt_address||fdt_check_header(fdt_address))return "no device tree lists the remote processors";
	if((why=previous_cpus_check(hardware_read)))return why;
	return previous_remotes_check(fdt_address,hardware_look);
}
