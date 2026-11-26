/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * CPU objects and their run pages: one kernel worker per vCPU turns the
 * page's request sequence into bounded provider runs and publishes the
 * answer back through the same page.
 *
 * The page is user-writable, so every request is snapshotted and checked
 * against the worker's own state before use, and every answer is written
 * before the sequence that publishes it.
 */

#define TAG "virt-vcpu"
#include"bus-private.h"
#include<kernel/virt/device.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include <kernel/task/cgroup.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

#define CPU_SLICE_US 10000U
#define CPU_DISPATCH_LIMIT 256U
#define CPU_WAIT_MS 10ULL

_Static_assert(sizeof(aux_virt_run_page)==AUX_VIRT_RUN_SIZE,"run page size");
_Static_assert(offsetof(aux_virt_run_page,request_seq)==16,"request sequence");
_Static_assert(offsetof(aux_virt_run_page,complete_seq)==24,"complete sequence");
_Static_assert(offsetof(aux_virt_run_page,cancel_seq)==32,"cancel sequence");
_Static_assert(offsetof(aux_virt_run_page,cancel_ack)==40,"cancel ack");

/* A client-written sequence far ahead is not a range of real requests:
 * answer at most the published sequence once. */
uint64_t virt_bus_cpu_gap_seq(uint64_t last_seq,uint64_t request_seq){
	return request_seq>=last_seq?request_seq:0;
}

/* Only the immediate next request can be outstanding at teardown. */
uint64_t virt_bus_cpu_answer_seq(uint64_t last_seq,uint64_t request_seq){
	if(last_seq==UINT64_MAX)return request_seq;
	return MIN(request_seq,last_seq+1);
}
_Static_assert(offsetof(aux_virt_run_page,state)==48,"state");
_Static_assert(offsetof(aux_virt_run_page,operation)==64,"operation");
_Static_assert(offsetof(aux_virt_run_page,budget_us)==72,"budget");
_Static_assert(offsetof(aux_virt_run_page,completion_data)==80,"completion data");
_Static_assert(offsetof(aux_virt_run_page,expected_epoch)==88,"expected epoch");
_Static_assert(offsetof(aux_virt_run_page,reason)==128,"reason");
_Static_assert(offsetof(aux_virt_run_page,address)==136,"address");
_Static_assert(offsetof(aux_virt_run_page,data)==144,"data");
_Static_assert(offsetof(aux_virt_run_page,write)==152,"write");
_Static_assert(offsetof(aux_virt_run_page,syndrome)==160,"syndrome");
_Static_assert(offsetof(aux_virt_run_page,epoch)==192,"epoch");
_Static_assert(offsetof(aux_virt_run_page,runs)==200,"runs");
_Static_assert(offsetof(aux_virt_run_page,execution_ns)==208,"execution time");

typedef struct cpu_request{
	uint32_t operation,flags,budget,width,write;
	uint64_t completion_data,expected_epoch,address,data;
}cpu_request;

static const char*cpu_state_name(uint32_t state){
	switch(state){
	case AUX_VIRT_RUN_STATE_IDLE:return "idle";
	case AUX_VIRT_RUN_STATE_RUNNING:return "running";
	case AUX_VIRT_RUN_STATE_EXIT:return "exit";
	case AUX_VIRT_RUN_STATE_STOPPED:return "stopped";
	}
	return "stopped";
}

static uint64_t monotonic_ns(void){
	timespec now;
	if(kernel_clock_gettime(CLOCK_MONOTONIC,&now))return 0;
	return (uint64_t)now.tv_sec*1000000000ULL+(uint64_t)now.tv_nsec;
}

static void update_counters(virt_bus_vm*vm){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!vm->props[VM_PROP_COUNTERS])return;
	ipcbus_writer_init(&w,NULL,0);
	virt_bus_counters(&w,vm);
	if(!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kproperty_set(vm->props[VM_PROP_COUNTERS],data,len);
	ipcbus_writer_fini(&w);
}

static int write_cpu_counters(ipcbus_writer*w,virt_bus_cpu*cpu){
	int r=ipcbus_write_map_begin(w);
	if(!r){ipcbus_write_key(w,"runs");ipcbus_write_int(w,(int64_t)cpu->runs);}
	if(!r){ipcbus_write_key(w,"execution-ns");ipcbus_write_int(w,(int64_t)cpu->execution_ns);}
	if(!r)r=ipcbus_write_map_end(w);
	return r;
}

static void update_cpu_counters(virt_bus_cpu*cpu){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!cpu->props[VIRT_BUS_CPU_PROP_COUNTERS])return;
	ipcbus_writer_init(&w,NULL,0);
	if(!write_cpu_counters(&w,cpu)&&!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kproperty_set(cpu->props[VIRT_BUS_CPU_PROP_COUNTERS],data,len);
	ipcbus_writer_fini(&w);
}

static void set_cpu_state(virt_bus_cpu*cpu,uint32_t state){
	__atomic_store_n(&cpu->page->state,state,__ATOMIC_RELAXED);
	(void)virt_bus_set_property_string(cpu->props[VIRT_BUS_CPU_PROP_STATE],
		cpu_state_name(state));
}

/* Publish one answer: fields first, then the sequence that releases them. */
static void answer(virt_bus_cpu*cpu,uint64_t seq,uint32_t reason,uint32_t error){
	aux_virt_run_page*page=cpu->page;
	__atomic_store_n(&page->reason,reason,__ATOMIC_RELAXED);
	__atomic_store_n(&page->error,error,__ATOMIC_RELAXED);
	__atomic_store_n(&page->epoch,cpu->epoch,__ATOMIC_RELAXED);
	__atomic_store_n(&page->runs,cpu->runs,__ATOMIC_RELAXED);
	__atomic_store_n(&page->execution_ns,cpu->execution_ns,__ATOMIC_RELAXED);
	__atomic_store_n(&page->complete_seq,seq,__ATOMIC_RELEASE);
	update_cpu_counters(cpu);
	(void)eventfd_signal(cpu->complete,1);
	wait_queue_wake_all(&cpu->wait);
}

static void answer_error(virt_bus_cpu*cpu,uint64_t seq,int error){
	answer(cpu,seq,AUX_VIRT_RUN_REASON_ERROR,(uint32_t)error);
}

static bool read_request(virt_bus_cpu*cpu,cpu_request*out){
	aux_virt_run_page*page=cpu->page;
	out->operation=__atomic_load_n(&page->operation,__ATOMIC_RELAXED);
	out->flags=__atomic_load_n(&page->request_flags,__ATOMIC_RELAXED);
	out->budget=__atomic_load_n(&page->budget_us,__ATOMIC_RELAXED);
	out->completion_data=__atomic_load_n(&page->completion_data,__ATOMIC_RELAXED);
	out->expected_epoch=__atomic_load_n(&page->expected_epoch,__ATOMIC_RELAXED);
	out->width=__atomic_load_n(&page->width,__ATOMIC_RELAXED);
	out->address=__atomic_load_n(&page->address,__ATOMIC_RELAXED);
	out->data=__atomic_load_n(&page->data,__ATOMIC_RELAXED);
	out->write=__atomic_load_n(&page->write,__ATOMIC_RELAXED);
	/* A caller that writes a reserved field is not speaking this ABI. */
	if(__atomic_load_n(&page->reserved0,__ATOMIC_RELAXED)||
		__atomic_load_n(&page->reserved1,__ATOMIC_RELAXED))return false;
	for(unsigned i=0;i<4;i++)
		if(__atomic_load_n(&page->reserved2[i],__ATOMIC_RELAXED))return false;
	for(unsigned i=0;i<5;i++)
		if(__atomic_load_n(&page->reserved3[i],__ATOMIC_RELAXED))return false;
	if(out->flags&~AUX_VIRT_RUN_CONTINUOUS)return false;
	if(out->write>1)return false;
	return true;
}

static int validate_budget(virt_bus_cpu*cpu,const cpu_request*req){
	unsigned maximum=cpu->vm->engine.max_budget_us;
	if(cpu->vm->engine.run_model==VIRT_RUN_BOUNDED)
		return req->budget&&(!maximum||req->budget<=maximum)?0:EINVAL;
	return req->budget?EINVAL:0;
}

static uint32_t exit_reason(virt_exit_reason reason){
	switch(reason){
	case VIRT_EXIT_MMIO:case VIRT_EXIT_MMIO_DATA:return AUX_VIRT_RUN_REASON_MMIO;
	case VIRT_EXIT_INTERRUPT:return AUX_VIRT_RUN_REASON_INTERRUPT;
	case VIRT_EXIT_CANCELLED:return AUX_VIRT_RUN_REASON_CANCELLED;
	case VIRT_EXIT_SHUTDOWN:return AUX_VIRT_RUN_REASON_SHUTDOWN;
	case VIRT_EXIT_FAULT:return AUX_VIRT_RUN_REASON_FAULT;
	case VIRT_EXIT_TIMESLICE:case VIRT_EXIT_WFI:case VIRT_EXIT_WFE:
	case VIRT_EXIT_INTERNAL:case VIRT_EXIT_ERET:case VIRT_EXIT_NONE:
		return AUX_VIRT_RUN_REASON_NONE;
	default:return AUX_VIRT_RUN_REASON_ERROR;
	}
}

static bool internal_exit(virt_exit_reason reason){
	return reason==VIRT_EXIT_TIMESLICE||reason==VIRT_EXIT_INTERRUPT||
		reason==VIRT_EXIT_WFI||reason==VIRT_EXIT_WFE||
		reason==VIRT_EXIT_INTERNAL||reason==VIRT_EXIT_ERET;
}

static void publish_mmio(virt_bus_cpu*cpu,const virt_exit*exit){
	aux_virt_run_page*page=cpu->page;
	cpu->pending=true;
	cpu->pending_epoch=cpu->epoch;
	cpu->pending_address=exit->mmio.address;
	cpu->pending_data=exit->mmio.data;
	cpu->pending_size=exit->mmio.size;
	cpu->pending_write=exit->mmio.write;
	__atomic_store_n(&page->address,exit->mmio.address,__ATOMIC_RELAXED);
	__atomic_store_n(&page->data,exit->mmio.data,__ATOMIC_RELAXED);
	__atomic_store_n(&page->width,exit->mmio.size,__ATOMIC_RELAXED);
	__atomic_store_n(&page->write,exit->mmio.write?1U:0U,__ATOMIC_RELAXED);
	__atomic_add_fetch(&cpu->vm->mmio_exits,1,__ATOMIC_RELAXED);
	__atomic_add_fetch(&cpu->vm->active_accesses,1,__ATOMIC_RELAXED);
	update_counters(cpu->vm);
	set_cpu_state(cpu,AUX_VIRT_RUN_STATE_EXIT);
}

static void clear_pending(virt_bus_cpu*cpu){
	if(!cpu->pending)return;
	cpu->pending=false;
	uint64_t active=__atomic_load_n(&cpu->vm->active_accesses,__ATOMIC_RELAXED);
	if(active)__atomic_sub_fetch(&cpu->vm->active_accesses,1,__ATOMIC_RELAXED);
	update_counters(cpu->vm);
}

static bool cancel_pending(virt_bus_cpu*cpu){
	uint64_t cancel=__atomic_load_n(&cpu->page->cancel_seq,__ATOMIC_ACQUIRE);
	return cancel!=cpu->cancel_ack||__atomic_load_n(&cpu->stop,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&cpu->cancelled,__ATOMIC_ACQUIRE);
}

/*
 * Run the provider until a meaningful exit. A continuous request keeps
 * entering with a fresh short slice, so timer ticks do not cost a round
 * trip, while cancellation and stop are checked between slices.
 */
static int execute(virt_bus_cpu*cpu,const cpu_request*req,virt_exit*exit){
	bool continuous=req->flags&AUX_VIRT_RUN_CONTINUOUS;
	unsigned dispatches=0;
	int r;
	for(;;){
		if (++dispatches >= CPU_DISPATCH_LIMIT) {
			dispatches = 0;
			task_yield();
			update_counters(cpu->vm);
		}
		unsigned budget=req->budget;
		if(continuous&&cpu->vm->engine.run_model==VIRT_RUN_BOUNDED){
			budget=CPU_SLICE_US;
			if(cpu->vm->engine.max_budget_us&&budget>cpu->vm->engine.max_budget_us)
				budget=cpu->vm->engine.max_budget_us;
		}
		if(cancel_pending(cpu)){
			exit->reason=VIRT_EXIT_CANCELLED;
			return 0;
		}
		uint64_t started=monotonic_ns();
		r=virt_vcpu_run_flags(cpu->vcpu,budget,0,exit);
		if (!r)
			r = virt_vcpu_frontend_exit(cpu->vcpu, exit);
		uint64_t ended=monotonic_ns();
		if(r)return r;
		if(ended>started)cpu->execution_ns+=ended-started;
		cpu->runs++;
		__atomic_add_fetch(&cpu->vm->runs,1,__ATOMIC_RELAXED);
		if(exit->reason==VIRT_EXIT_MMIO||exit->reason==VIRT_EXIT_MMIO_DATA){
			virt_mmio_access access={
				.address=exit->mmio.address,
				.data=exit->mmio.data,
				.width=exit->mmio.size,
				.write=exit->mmio.write,
			};
			/* An in-kernel model answers without a round trip. */
			if(!virt_bus_device_dispatch(cpu->vm,&access)){
				uint64_t data=access.write?0:access.data;
				if((r=virt_vcpu_complete_mmio(cpu->vcpu,data,false)))return r;
				if(!continuous)return 0;
				continue;
			}
			/* A bound write is pure notification: signal and complete. */
			if(!virt_bus_ioevent_dispatch(cpu->vm,&access)){
				if((r=virt_vcpu_complete_mmio(cpu->vcpu,0,false)))return r;
				if(!continuous)return 0;
				continue;
			}
		}
		if(!continuous||!internal_exit(exit->reason))return 0;
	}
}

static void map_exit(virt_bus_cpu*cpu,const virt_exit*exit){
	aux_virt_run_page*page=cpu->page;
	uint32_t reason=exit_reason(exit->reason);
	uint32_t zero=0;
	__atomic_store_n(&page->reason,reason,__ATOMIC_RELAXED);
	if(reason==AUX_VIRT_RUN_REASON_MMIO){
		publish_mmio(cpu,exit);
		return;
	}
	__atomic_store_n(&page->syndrome,zero,__ATOMIC_RELAXED);
	__atomic_store_n(&page->fault_address,zero,__ATOMIC_RELAXED);
	__atomic_store_n(&page->fault_ipa,zero,__ATOMIC_RELAXED);
	__atomic_store_n(&page->pc,zero,__ATOMIC_RELAXED);
	if(reason==AUX_VIRT_RUN_REASON_FAULT){
		__atomic_store_n(&page->syndrome,exit->arm64.esr,__ATOMIC_RELAXED);
		__atomic_store_n(&page->fault_address,exit->arm64.far,__ATOMIC_RELAXED);
		__atomic_store_n(&page->fault_ipa,exit->arm64.hpfar,__ATOMIC_RELAXED);
		__atomic_store_n(&page->pc,exit->arm64.vector,__ATOMIC_RELAXED);
	}
	if(exit->reason==VIRT_EXIT_SHUTDOWN)
		__atomic_store_n(&page->data,AUX_VIRT_RUN_SHUTDOWN_OFF,__ATOMIC_RELAXED);
}

/* Perform one snapshot request; the page is never the authority. */
static bool perform(virt_bus_cpu*cpu,uint64_t seq){
	cpu_request req;
	virt_exit exit;
	uint32_t reason;
	int r;
	/* A retiring worker still answers, so a client that publishes after
	 * the fence never waits for a reply that cannot come. */
	if(__atomic_load_n(&cpu->stop,__ATOMIC_ACQUIRE)){
		answer_error(cpu,seq,ECANCELED);
		return true;
	}
	if(!read_request(cpu,&req)){
		cpu->failed=true;
		set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
		answer_error(cpu,seq,EINVAL);
		return false;
	}
	if(req.operation!=AUX_VIRT_RUN_RUN&&req.operation!=AUX_VIRT_RUN_COMPLETE_MMIO&&
		req.operation!=AUX_VIRT_RUN_ABORT_MMIO){
		answer_error(cpu,seq,EINVAL);
		return true;
	}
	if((r=validate_budget(cpu,&req))){
		answer_error(cpu,seq,r);
		return true;
	}
	if(req.operation!=AUX_VIRT_RUN_RUN){
		/* A completion names the pending access, not one of its own. */
		if(!cpu->pending||req.expected_epoch!=cpu->pending_epoch||
			req.width!=cpu->pending_size){
			answer_error(cpu,seq,EINVAL);
			return true;
		}
		r=virt_vcpu_complete_mmio(cpu->vcpu,req.completion_data,
			req.operation==AUX_VIRT_RUN_ABORT_MMIO);
		if(r){
			answer_error(cpu,seq,r);
			return true;
		}
		clear_pending(cpu);
	}else{
		if(req.expected_epoch!=cpu->epoch){
			answer_error(cpu,seq,ESTALE);
			return true;
		}
		if(cpu->pending){
			answer_error(cpu,seq,EBUSY);
			return true;
		}
	}
	if(cpu->cancelled||__atomic_load_n(&cpu->stop,__ATOMIC_ACQUIRE)){
		answer_error(cpu,seq,ECANCELED);
		return true;
	}
	if(!cpu->vm->booted){
		answer_error(cpu,seq,EBUSY);
		return true;
	}
	set_cpu_state(cpu,AUX_VIRT_RUN_STATE_RUNNING);
	r=execute(cpu,&req,&exit);
	if(r){
		set_cpu_state(cpu,AUX_VIRT_RUN_STATE_EXIT);
		answer_error(cpu,seq,r);
		return true;
	}
	reason=exit_reason(exit.reason);
	map_exit(cpu,&exit);
	if(reason==AUX_VIRT_RUN_REASON_MMIO){
		answer(cpu,seq,reason,0);
		return true;
	}
	if(reason==AUX_VIRT_RUN_REASON_CANCELLED){
		uint64_t cancel=__atomic_load_n(&cpu->page->cancel_seq,__ATOMIC_ACQUIRE);
		cpu->cancel_ack=cancel;
		__atomic_store_n(&cpu->page->cancel_ack,cancel,__ATOMIC_RELEASE);
		cpu->cancelled=true;
		set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
		answer(cpu,seq,reason,0);
		return !__atomic_load_n(&cpu->stop,__ATOMIC_ACQUIRE);
	}
	if(reason==AUX_VIRT_RUN_REASON_SHUTDOWN||reason==AUX_VIRT_RUN_REASON_FAULT){
		set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
		answer(cpu,seq,reason,0);
		return false;
	}
	set_cpu_state(cpu,AUX_VIRT_RUN_STATE_EXIT);
	answer(cpu,seq,reason,0);
	return true;
}

/* A cancellation that arrived while the worker was idle or inside run. */
static void serve_cancel(virt_bus_cpu*cpu,uint64_t seq){
	uint64_t cancel=__atomic_load_n(&cpu->page->cancel_seq,__ATOMIC_ACQUIRE);
	cpu->cancelled=true;
	virt_vcpu_stop(cpu->vcpu);
	clear_pending(cpu);
	set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
	cpu->cancel_ack=cancel;
	__atomic_store_n(&cpu->page->cancel_ack,cancel,__ATOMIC_RELEASE);
	if(seq)answer(cpu,seq,AUX_VIRT_RUN_REASON_CANCELLED,0);
}

static void cpu_answer_outstanding(virt_bus_cpu*cpu);

static int cpu_worker(void*data){
	virt_bus_cpu*cpu=data;
	while(!__atomic_load_n(&cpu->destroying,__ATOMIC_ACQUIRE)){
		aux_virt_run_page*page=cpu->page;
		uint64_t cancel=__atomic_load_n(&page->cancel_seq,__ATOMIC_ACQUIRE);
		uint64_t seq=__atomic_load_n(&page->request_seq,__ATOMIC_ACQUIRE);
		if(cancel!=cpu->cancel_ack){
			bool outstanding=seq==cpu->last_seq+1;
			serve_cancel(cpu,outstanding?seq:0);
			if(outstanding)cpu->last_seq=seq;
			continue;
		}
		if(seq==cpu->last_seq){
			(void)wait_queue_wait_timeout(&cpu->wait,CPU_WAIT_MS);
			continue;
		}
		/* A sequence that wrapped is refused for good: the page cannot
		 * name a request past the end of its counter. */
		if(cpu->last_seq==UINT64_MAX){
			cpu->failed=true;
			cpu->overflow=true;
			set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
			answer_error(cpu,seq,EOVERFLOW);
			break;
		}
		if(seq!=cpu->last_seq+1){
			/* A skipped sequence is not a range of real requests:
			 * the client writes request_seq, so trusting
			 * the gap would make the worker answer up to UINT64_MAX
			 * times. */
			if(__atomic_load_n(&cpu->stop,__ATOMIC_ACQUIRE)){
				uint64_t reply=virt_bus_cpu_gap_seq(cpu->last_seq,seq);
				if(!reply){
					(void)wait_queue_wait_timeout(&cpu->wait,CPU_WAIT_MS);
					continue;
				}
				set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
				cpu->last_seq=reply;
				answer_error(cpu,reply,ECANCELED);
				continue;
			}
			cpu->failed=true;
			set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
			/* Answering a sequence nobody asked for would be a reply
			 * to a request that never existed. */
			break;
		}
		cpu->last_seq=seq;
		if(!perform(cpu,seq))break;
	}
	set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
	__atomic_store_n(&cpu->exited,true,__ATOMIC_RELEASE);
	complete_all(&cpu->done);
	return 0;
}

static void cpu_kick(void*data){
	virt_bus_cpu*cpu=data;
	uint64_t cancel=__atomic_load_n(&cpu->page->cancel_seq,__ATOMIC_ACQUIRE);
	if(cancel!=cpu->cancel_ack)virt_vcpu_stop(cpu->vcpu);
	wait_queue_wake_all(&cpu->wait);
}

static void cpu_free(virt_bus_cpu*cpu){
	if(!cpu)return;
	if(cpu->worker){
		/* Fence first: no new run may start, then cancel and wait for
		 * whatever the worker already runs before anything is freed. */
		__atomic_store_n(&cpu->stop,true,__ATOMIC_RELEASE);
		__atomic_store_n(&cpu->destroying,true,__ATOMIC_RELEASE);
		__atomic_store_n(&cpu->cancelled,true,__ATOMIC_RELEASE);
		if(cpu->submit&&cpu->kick.attached){
			eventfd_unsubscribe(cpu->submit,&cpu->kick);
			cpu->kick.attached=false;
		}
		virt_vcpu_stop(cpu->vcpu);
		wait_queue_wake_all(&cpu->wait);
		while(task_join(cpu->worker,NULL))task_yield();
		cpu_answer_outstanding(cpu);
	}
	for(unsigned i=0;i<VIRT_BUS_CPU_PROP_COUNT;i++)
		ipcbus_kproperty_destroy(cpu->props[i]);
	if(cpu->run_map)shmem_kunmap(cpu->run_map);
	if(cpu->run)file_unref(cpu->run);
	if(cpu->submit)file_unref(cpu->submit);
	if(cpu->complete)file_unref(cpu->complete);
	if(cpu->vcpu)virt_vcpu_unref(cpu->vcpu);
	free(cpu);
}

static int write_cpu_capabilities(ipcbus_writer*w){
	int r=ipcbus_write_array_begin(w);
	if(!r)r=ipcbus_write_string(w,"run-page");
	if(!r)r=ipcbus_write_string(w,"mmio-completion");
	if(!r)r=ipcbus_write_string(w,"cancel");
	if(!r)r=ipcbus_write_array_end(w);
	return r;
}

static int cpu_publish_properties(virt_bus_cpu*cpu,uid_t uid,gid_t gid){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if((r=virt_bus_create_int_property(cpu->path,"ID",0,uid,gid,(int64_t)cpu->id,
		&cpu->props[VIRT_BUS_CPU_PROP_ID])))return r;
	if((r=virt_bus_create_string_property(cpu->path,"State",0,uid,gid,"idle",
		&cpu->props[VIRT_BUS_CPU_PROP_STATE])))return r;
	if((r=virt_bus_create_map_property(cpu->path,"Capabilities",0,uid,gid,
		write_cpu_capabilities,&cpu->props[VIRT_BUS_CPU_PROP_CAPABILITIES])))return r;
	ipcbus_writer_init(&w,NULL,0);
	if(!(r=write_cpu_counters(&w,cpu)))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_create_mode(cpu->path,"Counters",IPCBUS_PROP_READONLY,
		0,data,len,NULL,NULL,&cpu->props[VIRT_BUS_CPU_PROP_COUNTERS]);
	ipcbus_writer_fini(&w);
	if(r)return r;
	for(unsigned i=0;i<VIRT_BUS_CPU_PROP_COUNT;i++)
		if((r=ipcbus_kproperty_set_perm(cpu->props[i],uid,gid,0500,NULL,0)))return r;
	return 0;
}

/*
 * Everything a CPU needs, built without announcing it: properties are
 * unpublished until CreateCPU commits and replies, so a failed reply can
 * take the whole object down again.
 */
static virt_bus_cpu*cpu_build(virt_bus_vm*vm,unsigned id){
	virt_bus_cpu*cpu=zalloc(sizeof(*cpu));
	void*page;
	int r;
	if(!cpu)return NULL;
	cpu->vm=vm;
	cpu->id=id;
	snprintf(cpu->path,sizeof(cpu->path),"%s/cpus/c%u",vm->path,id);
	spinlock_init(&cpu->lock);
	cpu->wait=wait_queue_initiator("virt-vcpu");
	completion_init(&cpu->done,"virt-vcpu-done");
	cpu->kick=(eventfd_listener){.notify=cpu_kick,.data=cpu};
	cpu->epoch=vm->epoch;
	if((r=shmem_file_create("virt-run",AUX_VIRT_RUN_SIZE,FILE_READ|FILE_WRITE,
		&cpu->run)))goto fail;
	shmem_allow_sealing(cpu->run);
	if((r=shmem_add_seals(cpu->run,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW)))goto fail;
	if((r=shmem_kmap(cpu->run,0,AUX_VIRT_RUN_SIZE,true,&cpu->run_map,&page)))goto fail;
	cpu->page=page;
	memset(page,0,AUX_VIRT_RUN_SIZE);
	cpu->page->magic=AUX_VIRT_RUN_MAGIC;
	cpu->page->version=AUX_VIRT_RUN_VERSION;
	cpu->page->size=AUX_VIRT_RUN_SIZE;
	cpu->page->state=AUX_VIRT_RUN_STATE_IDLE;
	cpu->page->epoch=cpu->epoch;
	if(!(cpu->submit=eventfd_file_new(0))){r=errno?:ENOMEM;goto fail;}
	if(!(cpu->complete=eventfd_file_new(0))){r=errno?:ENOMEM;goto fail;}
	if(!(cpu->vcpu=virt_vcpu_create(vm->vm,id))){r=errno?:ENOMEM;goto fail;}
	if((r=cpu_publish_properties(cpu,vm->uid,vm->gid)))goto fail;
	if((r=eventfd_subscribe(cpu->submit,&cpu->kick)))goto fail;
	if(!(cpu->worker=task_create_kernel_ex("virt-vcpu",cpu_worker,cpu,
		TASK_PRIORITY_DEFAULT,false))){r=errno?:ENOMEM;goto fail;}
	task *parent = task_current();
	cgroup_forked placed = { 0 };
	bool accounted = parent && parent->mm;
	if (accounted)
		cgroup_task_fork(cpu->worker, parent, &placed);
	r = task_start(cpu->worker);
	if (accounted) {
		if (r) {
			cgroup_task_exit(cpu->worker);
			cgroup_forked_release(&placed);
		} else
			cgroup_task_started(cpu->worker, parent, &placed);
	}
	if (r) {
		task_free(cpu->worker);
		cpu->worker = NULL;
		goto fail;
	}
	return cpu;
fail:
	if(cpu->submit&&cpu->kick.attached)eventfd_unsubscribe(cpu->submit,&cpu->kick);
	cpu_free(cpu);
	errno=r;
	return NULL;
}

static int publish_cpu_count(virt_bus_vm*vm){
	return virt_bus_set_property_int(vm->props[VM_PROP_CPUS],(int64_t)vm->cpu_objects);
}

/* CreateCPU: a run page and two wake counters for one contiguous CPU id. */
int virt_bus_cpu_create_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","id"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_writer w;
	const void*data;
	size_t len;
	int64_t id;
	file*owner=NULL;
	virt_bus_cpu*cpu=NULL;
	int status,r;
	if((status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"id",&id)))return -status;
	if(id<0||id>=(int64_t)vm->cpu_count)return -EINVAL;
	if((r=mutex_lock(&vm->control)))return -r;
	uintn_t lock=spinlock_lock_irqsave(&vm->lock);
	bool busy=vm->destroying||vm->destroyed||!vm->configured||!vm->allocated||vm->booted;
	spinlock_unlock_irqrestore(&vm->lock,lock);
	if(busy){
		mutex_unlock(&vm->control);
		return -EBUSY;
	}
	for(virt_bus_cpu*other=vm->cpus;other;other=other->next)
		if(other->id==(unsigned)id){
			mutex_unlock(&vm->control);
			return -EEXIST;
		}
	if(vm->cpu_objects>=vm->cpu_count){
		mutex_unlock(&vm->control);
		return -ENOSPC;
	}
	if(!(cpu=cpu_build(vm,(unsigned)id))){
		r=errno?:ENOMEM;
		mutex_unlock(&vm->control);
		return -r;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,cpu->path);
	ipcbus_write_key(&w,"run");ipcbus_write_shm(&w,0,0,AUX_VIRT_RUN_SIZE,true);
	ipcbus_write_key(&w,"submit");ipcbus_write_fd(&w,1);
	ipcbus_write_key(&w,"complete");ipcbus_write_fd(&w,2);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r){
		cpu->next=vm->cpus;
		vm->cpus=cpu;
		vm->cpu_objects++;
		(void)publish_cpu_count(vm);
		file*files[3]={cpu->run,cpu->submit,cpu->complete};
		r=ipcbus_kcall_reply_files(call,data,len,files,3);
		if(r){
			vm->cpus=cpu->next;
			vm->cpu_objects--;
			cpu->next=NULL;
			(void)publish_cpu_count(vm);
		}
	}
	ipcbus_writer_fini(&w);
	if(r){
		cpu_free(cpu);
		mutex_unlock(&vm->control);
		return -r;
	}
	virt_bus_vm_event(vm,"state",0,NULL);
	mutex_unlock(&vm->control);
	return 0;
}

/*
 * Boot hands the guest its first entry. A provider that can boot an image
 * starts it here; one that cannot (the native profile until VHE lands)
 * only admits runs, its CPU state being the provider's own business.
 */
int virt_bus_boot_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","entry","dtb-address","dtb-size"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t entry,dtb_address,dtb_size;
	file*owner=NULL;
	int status,r;
	if((status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"entry",&entry))||
		(status=virt_bus_request_int(request,"dtb-address",&dtb_address))||
		(status=virt_bus_request_int(request,"dtb-size",&dtb_size)))return -status;
	if(entry<=0||dtb_address<=0||dtb_size<=0)return -EINVAL;
	uint64_t start=(uint64_t)entry,dtb=(uint64_t)dtb_address,size=(uint64_t)dtb_size;
	if((r=mutex_lock(&vm->control)))return -r;
	uintn_t lock=spinlock_lock_irqsave(&vm->lock);
	bool busy=vm->destroying||vm->destroyed||!vm->allocated||vm->booted;
	spinlock_unlock_irqrestore(&vm->lock,lock);
	if(busy){
		mutex_unlock(&vm->control);
		return -EBUSY;
	}
	uint64_t end=vm->ram_base+vm->ram_size;
	if(vm->cpu_objects!=vm->cpu_count){
		mutex_unlock(&vm->control);
		return -EBUSY;
	}
	if(start<vm->ram_base||start>=end||(start&1)){
		mutex_unlock(&vm->control);
		return -EINVAL;
	}
	if(size>vm->platform->dtb_capacity||dtb<vm->ram_base||dtb>=end||
		size>end-dtb||(dtb&7)){
		mutex_unlock(&vm->control);
		return -EINVAL;
	}
	virt_boot boot={.address=vm->ram_base,.entry=start,.dtb_offset=dtb-vm->ram_base,
		.dtb_size=size,.lend=false};
	r=virt_vm_boot(vm->vm,&boot);
	if (r == ENOTSUP && !(vm->engine.capabilities & VIRT_CAP_IMAGE_BOOT)) {
		virt_bus_cpu *cpu;

		for (cpu = vm->cpus; cpu; cpu = cpu->next) {
			r = virt_vcpu_boot(cpu->vcpu, &boot);
			if (r)
				break;
		}
	}
	if(r){
		mutex_unlock(&vm->control);
		return -r;
	}
	vm->epoch=++vm->next_epoch;
	virt_bus_cpus_set_epoch(vm,vm->epoch);
	vm->booted=true;
	virt_bus_vm_publish_state(vm,VIRT_BUS_RUNNING,0);
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"epoch");ipcbus_write_int(&w,(int64_t)vm->epoch);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	mutex_unlock(&vm->control);
	return r?-r:0;
}

static int stop_timeout_valid(int64_t ms){
	return ms>=0&&ms<=86400000;
}

int virt_bus_stop_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","timeout-ms"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t timeout;
	file*owner=NULL;
	int status,r;
	if((status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"timeout-ms",&timeout)))return -status;
	if(!stop_timeout_valid(timeout))return -EINVAL;
	if((r=virt_bus_vm_control_enter(vm)))return -r;
	/* Runs stop being admitted before anything else is torn down, and a
	 * run still in flight must answer before the provider is stopped. */
	vm->booted=false;
	virt_bus_vm_publish_state(vm,VIRT_BUS_STOPPING,0);
	r=virt_bus_cpus_stop(vm,(uint64_t)timeout);
	if(!r)r=virt_vm_stop(vm->vm);
	if(!r)virt_bus_vm_publish_state(vm,VIRT_BUS_STOPPED,0);
	else virt_bus_vm_publish_state(vm,VIRT_BUS_FAILED,r);
	if(!r)r=virt_bus_reply_empty(call);
	mutex_unlock(&vm->control);
	return r?-r:0;
}

int virt_bus_reset_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	file*owner=NULL;
	int status,r;
	if((status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((r=virt_bus_vm_control_enter(vm)))return -r;
	if(vm->booted){
		mutex_unlock(&vm->control);
		return -EBUSY;
	}
	r=virt_vm_reset(vm->vm);
	if(!r){
		vm->epoch=++vm->next_epoch;
		virt_bus_cpus_set_epoch(vm,vm->epoch);
		virt_bus_vm_publish_state(vm,vm->allocated?VIRT_BUS_READY:VIRT_BUS_CONFIGURED,0);
	}
	mutex_unlock(&vm->control);
	if(r)return -r;
	return 0;
}

int virt_bus_reclaim_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	file*owner=NULL;
	int status,r;
	if((status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((r=virt_bus_vm_control_enter(vm)))return -r;
	if(vm->booted){
		mutex_unlock(&vm->control);
		return -EBUSY;
	}
	r=virt_vm_reclaim_memory(vm->vm);
	if(!r)vm->allocated=false;
	mutex_unlock(&vm->control);
	if(r)return -r;
	return 0;
}

/* Clearing a provider's cancellation needs a state round trip: nothing
 * else in the neutral API undoes virt_vcpu_stop(). */
static void cpu_rearm(virt_bus_cpu*cpu){
	virt_engine_info info;
	void*state;
	if(virt_vm_get_info(cpu->vm->vm,&info)||!(info.capabilities&VIRT_CAP_STATE)||
		!info.state_size)return;
	if(!(state=malloc(info.state_size)))return;
	if(!virt_vcpu_get_state(cpu->vcpu,state,info.state_size))
		(void)virt_vcpu_set_state(cpu->vcpu,state,info.state_size);
	free(state);
}

void virt_bus_cpus_set_epoch(virt_bus_vm*vm,uint64_t epoch){
	for(virt_bus_cpu*cpu=vm->cpus;cpu;cpu=cpu->next){
		uintn_t flags=spinlock_lock_irqsave(&cpu->lock);
		cpu->epoch=epoch;
		cpu->stop=false;
		cpu->cancelled=false;
		cpu->pending=false;
		cpu->cancel_ack=__atomic_load_n(&cpu->page->cancel_seq,__ATOMIC_ACQUIRE);
		__atomic_store_n(&cpu->page->cancel_ack,cpu->cancel_ack,__ATOMIC_RELEASE);
		__atomic_store_n(&cpu->page->epoch,epoch,__ATOMIC_RELEASE);
		__atomic_store_n(&cpu->page->state,AUX_VIRT_RUN_STATE_IDLE,__ATOMIC_RELAXED);
		spinlock_unlock_irqrestore(&cpu->lock,flags);
		clear_pending(cpu);
		cpu_rearm(cpu);
		(void)virt_bus_set_property_string(cpu->props[VIRT_BUS_CPU_PROP_STATE],"idle");
	}
}

/* A request taken but not yet answered, from the page's own sequence. */
static bool cpu_outstanding(virt_bus_cpu*cpu){
	return __atomic_load_n(&cpu->page->request_seq,__ATOMIC_ACQUIRE)!=
		__atomic_load_n(&cpu->page->complete_seq,__ATOMIC_ACQUIRE);
}

/*
 * Stop is not a pause: each worker answers its outstanding request as
 * cancelled and then refuses further runs until a reset arms a new epoch.
 * New runs are fenced before the wait, and the caller's timeout bounds it.
 */
int virt_bus_cpus_stop(virt_bus_vm*vm,uint64_t timeout_ms){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	for(virt_bus_cpu*cpu=vm->cpus;cpu;cpu=cpu->next){
		__atomic_store_n(&cpu->stop,true,__ATOMIC_RELEASE);
		__atomic_store_n(&cpu->cancelled,true,__ATOMIC_RELEASE);
		virt_vcpu_stop(cpu->vcpu);
		clear_pending(cpu);
		set_cpu_state(cpu,AUX_VIRT_RUN_STATE_STOPPED);
		wait_queue_wake_all(&cpu->wait);
	}
	for(virt_bus_cpu*cpu=vm->cpus;cpu;cpu=cpu->next){
		while(cpu_outstanding(cpu)){
			if (__atomic_load_n(&cpu->exited, __ATOMIC_ACQUIRE)) {
				cpu_answer_outstanding(cpu);
				if (!cpu_outstanding(cpu))
					break;
			}
			uint64_t now=timer_read_milliseconds();
			uint64_t remaining=now<deadline?deadline-now:0;
			if(!remaining)return ETIMEDOUT;
			/* The worker answers and wakes us; the short bound only
			 * re-reads the page if a wake is ever lost. */
			(void)wait_queue_wait_timeout(&cpu->wait,MIN(remaining,CPU_WAIT_MS));
		}
	}
	return 0;
}

/* The worker is leaving, possibly with a request the client published after
 * its final look: answer that one request, so no client waits forever. */
static void cpu_answer_outstanding(virt_bus_cpu*cpu){
	uint64_t complete,seq,next;
	if(!cpu->page)return;
	seq=__atomic_load_n(&cpu->page->request_seq,__ATOMIC_ACQUIRE);
	complete=__atomic_load_n(&cpu->page->complete_seq,__ATOMIC_ACQUIRE);
	if(complete>=seq)return;
	next=virt_bus_cpu_answer_seq(cpu->last_seq,seq);
	cpu->last_seq=next;
	answer(cpu,next,AUX_VIRT_RUN_REASON_CANCELLED,0);
}

void virt_bus_cpus_destroy(virt_bus_vm*vm){
	virt_bus_cpu*cpu=vm->cpus;
	vm->cpus=NULL;
	while(cpu){
		virt_bus_cpu*next=cpu->next;
		cpu_free(cpu);
		cpu=next;
	}
	vm->cpu_objects=0;
}

/* Self-test support, see the header. */
static virt_bus_cpu*test_cpu(const char*path,unsigned id){
	virt_bus_vm*vm=virt_bus_test_vm(path);
	virt_bus_cpu*found;
	if(!vm)return NULL;
	for(found=vm->cpus;found;found=found->next)
		if(found->id==id)break;
	return found;
}

int virt_bus_test_cpu_last_seq(const char*path,unsigned id,uint64_t seq){
	virt_bus_cpu*cpu=test_cpu(path,id);
	if(!cpu)return ENOENT;
	cpu->last_seq=seq;
	__atomic_store_n(&cpu->page->request_seq,seq,__ATOMIC_RELEASE);
	__atomic_store_n(&cpu->page->complete_seq,seq,__ATOMIC_RELEASE);
	return 0;
}

int virt_bus_test_cpu_pending(const char*path,unsigned id,uint64_t epoch,
	unsigned size){
	virt_bus_cpu*cpu=test_cpu(path,id);
	if(!cpu)return ENOENT;
	cpu->pending=true;
	cpu->pending_epoch=epoch;
	cpu->pending_size=size;
	cpu->pending_address=0;
	cpu->pending_data=0;
	cpu->pending_write=false;
	return 0;
}
