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

typedef struct remote_list{
	const fdt32_t*entries;
	uint32_t count;
}remote_list;

static const char*list_open(fdt tree,remote_list*list){
	static const char*const why="the list of remote processors cannot be used";
	const size_t header=PREVIOUS_REMOTES_HEADER_CELLS*sizeof(fdt32_t),entry=PREVIOUS_REMOTES_ENTRY_CELLS*sizeof(fdt32_t);
	int size=0,chosen=fdt_path_offset(tree,"/chosen");
	const fdt32_t*cells=chosen<0?NULL:fdt_getprop(tree,chosen,PREVIOUS_REMOTES_PROP,&size);
	uint32_t version,count;
	*list=(remote_list){0};
	if(!cells){
		log_warn("the system before did not list its remote processors");
		return "there is no list of remote processors";
	}
	if(size<0||(size_t)size<header||((size_t)size-header)%entry){
		log_warn("list of remote processors has a size of %d bytes",size);
		return why;
	}
	version=fdt32_ld(cells),count=fdt32_ld(cells+1);
	if(version!=PREVIOUS_REMOTES_VERSION){
		log_warn("list of remote processors has version %u, count %u",version,count);
		return why;
	}
	if(count>PREVIOUS_REMOTES_MAX||(size_t)size<header+count*entry){
		log_warn("list of remote processors has %u entries in %d bytes",count,size);
		return why;
	}
	/* Room is made for it before it is known, and stays. */
	for(size_t i=(header+count*entry)/sizeof(*cells);i<(size_t)size/sizeof(*cells);i++)if(cells[i]){
		log_warn("list of remote processors has more than its %u entries",count);
		return why;
	}
	*list=(remote_list){.entries=cells+PREVIOUS_REMOTES_HEADER_CELLS,.count=count};
	return NULL;
}

static bool list_has(const remote_list*list,uint32_t count,uint32_t phandle){
	for(uint32_t i=0;i<count;i++)
		if(fdt32_ld(list->entries+i*PREVIOUS_REMOTES_ENTRY_CELLS)==phandle)return true;
	return false;
}

static const char*remote_runs(const char*name){
	log_warn("%s may still run what the old system started",name);
	return "a remote processor may still run for the old system";
}

static const char*list_check(fdt tree,const remote_list*list,previous_remote_look look){
	for(uint32_t i=0;i<list->count;i++){
		const fdt32_t*entry=list->entries+i*PREVIOUS_REMOTES_ENTRY_CELLS;
		uint32_t phandle=fdt32_ld(entry),state=fdt32_ld(entry+1),flags=fdt32_ld(entry+2);
		int node=fdt_node_offset_by_phandle(tree,phandle);
		const char*name=node<0?NULL:fdt_get_name(tree,node,NULL);
		previous_remote remote;
		if(!name||list_has(list,i,phandle)||state>PREVIOUS_REMOTE_LISTED_RUNNING||(flags&~PREVIOUS_REMOTE_CONTAINED)){
			log_warn("remote processor %#x (%s) is listed wrongly: state %u, flags %#x",phandle,name?:"no node",state,flags);
			return "the list of remote processors cannot be used";
		}
		if((remote=look(tree,node))==PREVIOUS_REMOTE_RUNNING)return remote_runs(name);
		if(remote==PREVIOUS_REMOTE_STOPPED)continue;
		/* Offline there only says that system did not start it: a boot loader may have. */
		if(flags!=PREVIOUS_REMOTE_CONTAINED){
			log_warn("%s has no driver and may write other memory: state %u, flags %#x",name,state,flags);
			return "a remote processor without a driver may write other memory";
		}
		log_info("%s has no driver, and only memory of its own: state %u",name,state);
	}
	return NULL;
}

const char*previous_remotes_check(fdt tree,previous_remote_look look){
	int depth=0;
	remote_list list;
	const char*why;
	if((why=list_open(tree,&list))||(why=list_check(tree,&list,look)))return why;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		const char*name=fdt_get_name(tree,node,NULL);
		previous_remote remote;
		if(!name||!fdt_is_enabled(tree,node))continue;
		remote=look(tree,node);
		if(remote==PREVIOUS_REMOTE_STOPPED)continue;
		if(remote==PREVIOUS_REMOTE_RUNNING)return remote_runs(name);
		/* The generic name of the binding: one nothing here can ask. */
		if(!strncmp(name,"remoteproc",strlen("remoteproc"))&&!list_has(&list,list.count,fdt_get_phandle(tree,node))){
			log_warn("%s has no driver and is not listed",name);
			return "a remote processor has no driver and is not listed";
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
