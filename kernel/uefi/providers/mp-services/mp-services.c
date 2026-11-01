/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-mp"
#include"../provider-private.h"
#include"../provider-handoff.h"
#include"../call-private.h"
#include"mp-services-private.h"
#include"../../execution/execution-private.h"
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

typedef struct efi_mp_state efi_mp_state;
typedef struct efi_mp_request efi_mp_request;

typedef struct efi_mp_processor{
	efi_processor_information info;
	efi_execution*image;
	task*worker;
	efi_mp_request*request;
	efi_mp_state*state;
	unsigned cpu_index;
	bool enabled;
	bool healthy;
	bool busy;
	bool running;
}efi_mp_processor;

struct efi_mp_state{
	efi_domain*domain;
	spinlock lock;
	wait_queue wait;
	efi_mp_processor*processors;
	size_t count;
	size_t enabled;
	size_t bsp;
	uintn_t backing;
	uintn_t stubs;
	uintn_t handle;
	bool published;
	bool stopping;
};

struct efi_mp_request{
	efi_mp_state*state;
	efi_image_record*record;
	efi_domain_event*event;
	wait_queue timer_wait;
	completion timer_done;
	task*timer_task;
	uintn_t procedure;
	uintn_t argument;
	uintn_t event_handle;
	uintn_t finished_address;
	uintn_t failed_address;
	uintn_t failed_pool;
	uint64_t deadline;
	bool*failed;
	bool*completed;
	bool*responsible;
	size_t pending;
	size_t live;
	size_t count;
	unsigned refs;
	bool single_thread;
	bool nonblocking;
	bool blocking;
	bool timed_out;
	bool aborted;
	bool aborting;
	bool failed_any;
	bool done;
	bool finalized;
	bool starting;
	bool timer_stop;
};

static void mp_stop_workers(efi_mp_state*state);
static void mp_finish_request(efi_mp_request*request);
static void mp_request_finalize(efi_mp_request*request);
static void mp_abort_request(efi_mp_request*request);
static void mp_dispatch_one(efi_mp_state*state,efi_mp_request*request,size_t index);

#if defined(HAVE_cpu_context_aarch64)
static bool mp_ap_execution(const efi_execution*image){
	return image&&image->kind==EFI_EXECUTION_AP;
}
#endif

static efi_mp_processor*mp_processor_for_number(efi_mp_state*state,uintn_t number){
	return number<state->count?&state->processors[number]:NULL;
}

static bool mp_user_range(efi_domain*domain,uintn_t address,size_t size,uint32_t permissions){
	return efi_provider_user_range(domain->mm,address,size,permissions);
}

static uint32_t mp_status(const efi_mp_state*state,const efi_mp_processor*processor){
	uint32_t status=0;
	if(processor==&state->processors[state->bsp])status|=PROCESSOR_AS_BSP_BIT;
	if(processor->enabled)status|=PROCESSOR_ENABLED_BIT;
	if(processor->healthy)status|=PROCESSOR_HEALTH_STATUS_BIT;
	return status;
}

static efi_status mp_get_number(efi_mp_state*state,const uint64_t*args){
	if(!args[1]||!args[2])return EFI_INVALID_PARAMETER;
	if(!mp_user_range(state->domain,args[1],sizeof(uintn_t),VM_WRITE)||
		!mp_user_range(state->domain,args[2],sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	uintn_t count=state->count,enabled=state->enabled;
	if(mm_copy_to_user(state->domain->mm,args[1],&count,sizeof(count)))return EFI_INVALID_PARAMETER;
	if(mm_copy_to_user(state->domain->mm,args[2],&enabled,sizeof(enabled)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status mp_get_info(efi_mp_state*state,const uint64_t*args){
	uintn_t number=args[1]&~(uintn_t)CPU_V2_EXTENDED_TOPOLOGY;
	if(!args[2]||!mp_user_range(state->domain,args[2],sizeof(efi_processor_information),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	efi_mp_processor*processor=mp_processor_for_number(state,number);
	if(!processor)return EFI_NOT_FOUND;
	efi_processor_information info=processor->info;
	info.status_flag=mp_status(state,processor);
	return mm_copy_to_user(state->domain->mm,args[2],&info,sizeof(info))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static size_t mp_failed_count(const efi_mp_request*request){
	size_t count=0;
	for(size_t i=0;i<request->count;i++)if(request->failed[i])count++;
	return count;
}

static void mp_write_failed(efi_mp_request*request){
	if(!request->failed_address)return;
	uintn_t list=0,failed=mp_failed_count(request);
	if(failed){
		uintn_t bytes=(failed+1)*sizeof(uintn_t);
		if(efi_domain_allocate_pool(request->state->domain,efi_bs_data,bytes,&list)!=EFI_SUCCESS)list=0;
	}
	uintn_t cursor=0,terminator=END_OF_CPU_LIST;
	if(list){
		for(size_t i=0;i<request->count;i++){
			if(!request->failed[i])continue;
			(void)mm_copy_to_user(
				request->state->domain->mm,list+cursor*sizeof(uintn_t),&i,sizeof(i)
			);
			cursor++;
		}
		(void)mm_copy_to_user(
			request->state->domain->mm,list+cursor*sizeof(uintn_t),&terminator,sizeof(terminator)
		);
	}
	request->failed_pool=list;
	(void)mm_copy_to_user(request->state->domain->mm,request->failed_address,&list,sizeof(list));
}

static void mp_write_finished(efi_mp_request*request,bool finished){
	if(!request->finished_address)return;
	uint8_t value=finished?1:0;
	(void)mm_copy_to_user(
		request->state->domain->mm,request->finished_address,&value,sizeof(value)
	);
}

static void mp_release_request(efi_mp_request*request){
	if(!request)return;
	if(request->event)efi_event_release(request->state->domain,request->event);
	efi_image_call_put(request->record);
	free(request->failed);
	free(request->completed);
	free(request->responsible);
	free(request);
}

static void mp_request_unref(efi_mp_request*request){
	if(!request)return;
	spinlock_lock(&request->state->lock);
	bool last=!--request->refs;
	spinlock_unlock(&request->state->lock);
	if(last)mp_release_request(request);
}

/* Runs after the request is finalized: no processor may touch it any more. */
static void mp_finish_request(efi_mp_request*request){
	if(!request)return;
	mp_write_finished(request,!request->timed_out&&!request->failed_any);
	mp_write_failed(request);
	if(request->event)(void)efi_event_signal_pin(request->state->domain,request->event);
	if(request->blocking){
		spinlock_lock(&request->state->lock);
		request->done=true;
		spinlock_unlock(&request->state->lock);
		wait_queue_wake_all(&request->state->wait);
	}
}

static void mp_timer_stop(efi_mp_request*request){
	spinlock_lock(&request->state->lock);
	task*timer=request->timer_task;
	if(timer){
		request->timer_task=NULL;
		request->timer_stop=true;
	}
	spinlock_unlock(&request->state->lock);
	if(!timer)return;
	if(task_current()!=timer){
		wait_queue_wake_all(&request->timer_wait);
		(void)wait_for_completion(&request->timer_done);
	}
	task_put(timer);
}

/* Drop the base reference exactly once. */
static void mp_request_finalize(efi_mp_request*request){
	if(!request)return;
	mp_timer_stop(request);
	mp_finish_request(request);
	mp_request_unref(request);
}

static int mp_timeout_task(void*data){
	efi_mp_request*request=data;
	efi_mp_state*state=request->state;
	bool fire=false;
	spinlock_lock(&state->lock);
	for(;;){
		if(request->timer_stop||request->finalized)break;
		if(!efi_event_live(state->domain)){
			fire=true;
			break;
		}
		if(request->starting){
			(void)wait_queue_wait_guarded(&request->timer_wait,&state->lock);
			continue;
		}
		uint64_t now=timer_read_milliseconds();
		if(now>=request->deadline){
			fire=true;
			break;
		}
		int r=wait_queue_wait_guarded_timeout(&request->timer_wait,&state->lock,request->deadline-now);
		if(r==ETIMEDOUT){
			fire=true;
			break;
		}
	}
	spinlock_unlock(&state->lock);
	if(fire){
		mp_abort_request(request);
		spinlock_lock(&state->lock);
		bool finalize=!request->finalized;
		if(finalize)request->finalized=true;
		spinlock_unlock(&state->lock);
		if(finalize)mp_request_finalize(request);
	}
	complete(&request->timer_done);
	mp_request_unref(request);
	return 0;
}

static int mp_timer_start(efi_mp_request*request,uint64_t deadline){
	request->deadline=deadline;
	spinlock_lock(&request->state->lock);
	request->refs++;
	spinlock_unlock(&request->state->lock);
	task*timer=task_create_kernel_ex(
		"efi-mp-timeout",mp_timeout_task,request,TASK_PRIORITY_DEFAULT,true
	);
	if(!timer){
		int error=errno?:ENOMEM;
		spinlock_lock(&request->state->lock);
		request->refs--;
		spinlock_unlock(&request->state->lock);
		return error;
	}
	request->timer_task=task_get(timer);
	int error=task_start(timer);
	if(error){
		request->timer_task=NULL;
		task_put(timer);
		task_free(timer);
		spinlock_lock(&request->state->lock);
		request->refs--;
		spinlock_unlock(&request->state->lock);
	}
	return error;
}

static size_t mp_next_responsible(efi_mp_request*request){
	for(size_t i=0;i<request->count;i++)
		if(request->responsible[i]&&!request->completed[i]&&!request->failed[i])return i;
	return SIZE_MAX;
}

static void mp_mark_failed_locked(efi_mp_request*request,size_t index){
	if(index>=request->count||request->completed[index]||request->failed[index])return;
	request->failed[index]=true;
	request->failed_any=true;
	if(request->pending)request->pending--;
}

#if defined(HAVE_cpu_context_aarch64)
static void mp_processor_done(efi_mp_processor*processor,bool success){
	efi_mp_state*state=processor->state;
	efi_mp_request*request=NULL;
	bool finalize=false;
	size_t next=SIZE_MAX;
	spinlock_lock(&state->lock);
	request=processor->request;
	if(request){
		size_t index=(size_t)(processor-state->processors);
		if(!request->timed_out&&!request->aborted){
			if(success){
				request->completed[index]=true;
				if(request->pending)request->pending--;
			}
			else mp_mark_failed_locked(request,index);
			if(request->single_thread&&request->pending>0)next=mp_next_responsible(request);
		}
		if(request->live)request->live--;
		processor->request=NULL;
		if(request->pending==0&&request->live==0){
			if(!request->starting&&!request->finalized&&!request->blocking&&
				!request->timed_out&&!request->aborted){
				request->finalized=true;
				finalize=true;
			}else request->done=true;
		}
	}
	processor->busy=false;
	processor->running=false;
	spinlock_unlock(&state->lock);
	wait_queue_wake_all(&state->wait);
	if(next!=SIZE_MAX)mp_dispatch_one(state,request,next);
	mp_request_unref(request);
	if(finalize)mp_request_finalize(request);
}
#endif

#if defined(HAVE_cpu_context_aarch64)
static void mp_ap_complete(efi_execution*image,task*owner,cpu_context*context,void*data,efi_status status){
	(void)image;
	(void)owner;
	(void)context;
	(void)status;
	mp_processor_done(data,true);
}

static const efi_guest_call_ops mp_ap_call_ops={
	.complete=mp_ap_complete,
};
#endif

static int mp_worker_create(efi_mp_state*state,efi_mp_processor*processor){
#if defined(HAVE_cpu_context_aarch64)
	efi_domain*domain=state->domain;
	if(processor->image)return 0;
	int r=efi_execution_tables_create(domain);
	if(r)return r;
	efi_execution*image=zalloc(sizeof(*image));
	if(!image)return ENOMEM;
	exec_image prepared={0};
	image->binding.ops=&efi_execution_ops;
	image->domain=efi_domain_ref(domain);
	image->kind=EFI_EXECUTION_AP;
	image->tpl=TPL_APPLICATION;
	image->mp_state=state;
	image->mp_ap=processor;
	prepared.binding=&image->binding;
	prepared.type=EXEC_EFI;
	prepared.mm=efi_domain_mm_get(domain);
	r=prepared.mm?0:ECANCELED;
	if(!r){
		efi_status status=efi_domain_allocate_owned(
			domain,efi_bs_data,EFI_IMAGE_STACK_PAGES,VM_READ|VM_WRITE,&image->service_stack
		);
		if(status!=EFI_SUCCESS)r=ENOMEM;
	}
	if(r)goto fail_prepared;
	prepared.entry=efi_stub_address(domain,EFI_SVC_AP_WAIT);
	prepared.return_address=prepared.entry;
	prepared.stack=image->service_stack+EFI_IMAGE_STACK_PAGES*PAGE_SIZE;
	task*worker=user_task_create_image("efi-mp-ap",&prepared);
	if(!worker){
		r=errno?:ENOMEM;
		goto fail_prepared;
	}
	if((r=task_bind_cpu(worker,(int)processor->cpu_index))){
		user_task_discard(worker);
		return r;
	}
	(void)task_set_oom_score_adj(worker,OOM_SCORE_ADJ_MIN);
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE)r=ECANCELED;
	else{
		list_obj_add(&domain->images,&image->node);
		image->registered=true;
		processor->image=image;
		processor->worker=task_get(worker);
	}
	mutex_unlock(&domain->lock);
	if(r){
		user_task_discard(worker);
		return r;
	}
	(void)task_detach(worker);
	if((r=task_start(worker)))user_task_discard(worker);
	return r;
fail_prepared:
	exec_image_discard(&prepared);
	return r;
#else
	(void)state;
	(void)processor;
	return ENOTSUP;
#endif
}

void efi_mp_execution_release(efi_execution*image){
	if(!image||!image->mp_state||!image->mp_ap)return;
	efi_mp_state*state=image->mp_state;
	efi_mp_processor*processor=image->mp_ap;
	efi_mp_request*request=NULL;
	bool finalize=false;
	size_t next=SIZE_MAX;
	spinlock_lock(&state->lock);
	request=processor->request;
	if(request){
		size_t index=(size_t)(processor-state->processors);
		request->refs++;
		if(!request->timed_out&&!request->aborted)mp_mark_failed_locked(request,index);
		if(request->live)request->live--;
		processor->request=NULL;
		if(!request->timed_out&&!request->aborted&&request->single_thread&&
			request->pending>0)next=mp_next_responsible(request);
		if(!request->starting&&request->pending==0&&request->live==0&&
			!request->finalized&&!request->blocking&&
			!request->timed_out&&!request->aborted){
			request->finalized=true;
			finalize=true;
		}
	}
	if(processor->image==image){
		processor->image=NULL;
		if(processor->worker){
			task*worker=processor->worker;
			processor->worker=NULL;
			task_put(worker);
		}
	}
	processor->busy=false;
	processor->running=false;
	spinlock_unlock(&state->lock);
	wait_queue_wake_all(&state->wait);
	if(next!=SIZE_MAX)mp_dispatch_one(state,request,next);
	mp_request_unref(request);
	if(finalize)mp_request_finalize(request);
}

static void mp_dispatch_one(efi_mp_state*state,efi_mp_request*request,size_t index){
	if(!request||index>=request->count)return;
	efi_mp_processor*processor=&state->processors[index];
	bool assigned=false,missing=false,finalize=false;
	size_t next=SIZE_MAX;
	if(!processor->image&&mp_worker_create(state,processor))missing=true;
	else{
		spinlock_lock(&state->lock);
		if(processor->enabled&&!processor->request&&processor->image&&
			!request->timed_out&&!request->aborted&&!request->finalized){
			processor->request=request;
			processor->busy=true;
			request->live++;
			request->refs++;
			assigned=true;
		}
		spinlock_unlock(&state->lock);
	}
	if(assigned){
		wait_queue_wake_all(&state->wait);
		return;
	}
	spinlock_lock(&state->lock);
	mp_mark_failed_locked(request,index);
	if(request->single_thread&&request->pending>0)next=mp_next_responsible(request);
	if(!request->starting&&request->pending==0&&request->live==0&&
		!request->finalized&&!request->blocking&&
		!request->timed_out&&!request->aborted){
		request->finalized=true;
		finalize=true;
	}else if(request->pending==0&&request->live==0)request->done=true;
	spinlock_unlock(&state->lock);
	(void)missing;
	wait_queue_wake_all(&state->wait);
	if(next!=SIZE_MAX)mp_dispatch_one(state,request,next);
	else if(finalize)mp_request_finalize(request);
}

static void mp_abort_request(efi_mp_request*request){
	if(!request)return;
	efi_mp_state*state=request->state;
	bool abort=false;
	spinlock_lock(&state->lock);
	if(!request->aborting&&!request->finalized){
		request->aborting=true;
		request->timed_out=true;
		for(size_t i=0;i<request->count;i++)
			if(request->responsible[i])mp_mark_failed_locked(request,i);
		request->pending=0;
		abort=true;
	}
	spinlock_unlock(&state->lock);
	if(!abort)return;
	for(size_t i=0;i<request->count;i++){
		efi_mp_processor*processor=&state->processors[i];
		task*worker=NULL;
		bool running=false;
		spinlock_lock(&state->lock);
		if(processor->request==request&&processor->worker){
			worker=task_get(processor->worker);
			running=processor->running;
			if(running&&processor->image)
				__atomic_store_n(&processor->image->ap_stopping,true,__ATOMIC_RELEASE);
		}
		spinlock_unlock(&state->lock);
		if(worker){
			if(running)(void)signal_send(worker,SIGKILL,SI_KERNEL,0);
			task_put(worker);
		}
	}
	wait_queue_wake_all(&state->wait);
	spinlock_lock(&state->lock);
	while(request->live)(void)wait_queue_wait_guarded(&state->wait,&state->lock);
	spinlock_unlock(&state->lock);
}

bool efi_mp_ap_service(efi_execution*image,task*owner,cpu_context*context){
#if defined(HAVE_cpu_context_aarch64)
	uintn_t expected=efi_stub_address(image->domain,EFI_SVC_AP_WAIT)+2*sizeof(uint32_t);
	if(!mp_ap_execution(image)||image->callback_depth||image->call_depth||context->arm64.elr!=expected){
		context->arm64.x0=EFI_INVALID_PARAMETER;
		return true;
	}
	efi_mp_state*state=image->mp_state;
	efi_mp_processor*processor=image->mp_ap;
	if(!state||!processor){
		context->arm64.x0=EFI_INVALID_PARAMETER;
		return true;
	}
	efi_mp_request*request=NULL;
	bool stop=false,abandoned=false;
	spinlock_lock(&state->lock);
	for(;;){
		stop=state->stopping||__atomic_load_n(&image->ap_stopping,__ATOMIC_ACQUIRE)||
			!efi_event_live(image->domain);
		if(stop)break;
		if(processor->request&&!processor->running){
			request=processor->request;
			if(request->timed_out||request->aborted||request->finalized){
				abandoned=true;
				break;
			}
			processor->running=true;
			break;
		}
		(void)wait_queue_wait_guarded(&state->wait,&state->lock);
	}
	spinlock_unlock(&state->lock);
	if(stop){
		image->returned=true;
		task_exit(0);
	}
	if(abandoned){
		mp_processor_done(processor,false);
		context->arm64.x0=EFI_SUCCESS;
		return true;
	}
	uintn_t arguments[1]={request->argument};
	efi_status status=efi_guest_upcall_begin_arguments(
		image,owner,context,request->record,request->procedure,arguments,1,&mp_ap_call_ops,processor
	);
	if(status!=EFI_SUCCESS){
		mp_processor_done(processor,false);
		context->arm64.x0=status;
	}
	return true;
#else
	(void)image;
	(void)owner;
	(void)context;
	return false;
#endif
}

static bool mp_caller_is_ap(efi_mp_state*state,size_t*number){
	task*current=task_current();
	bool ap=false;
	spinlock_lock(&state->lock);
	for(size_t i=0;i<state->count;i++)
		if(state->processors[i].worker==current){
			*number=i;
			ap=true;
			break;
		}
	if(!ap)*number=state->bsp;
	spinlock_unlock(&state->lock);
	return ap;
}

static uint64_t mp_milliseconds(uintn_t microseconds){
	if(!microseconds)return 0;
	return microseconds/1000+(microseconds%1000?1:0);
}

static uint64_t mp_deadline(uint64_t milliseconds){
	if(!milliseconds)return 0;
	uint64_t now=timer_read_milliseconds();
	return milliseconds>UINT64_MAX-now?UINT64_MAX:now+milliseconds;
}

static efi_status mp_enable_disable(efi_domain*domain,efi_mp_state*state,const uint64_t*args){
	uintn_t number=args[1];
	efi_mp_processor*processor=mp_processor_for_number(state,number);
	if(!processor)return EFI_NOT_FOUND;
	if(number==state->bsp)return EFI_INVALID_PARAMETER;
	bool enable=args[2]!=0;
	bool healthy=processor->healthy;
	if(args[3]){
		if(!mp_user_range(domain,args[3],sizeof(uint32_t),VM_READ))return EFI_INVALID_PARAMETER;
		uint32_t health;
		if(mm_copy_from_user(domain->mm,&health,args[3],sizeof(health)))return EFI_INVALID_PARAMETER;
		healthy=!!(health&PROCESSOR_HEALTH_STATUS_BIT);
	}
	spinlock_lock(&state->lock);
	if(processor->request||processor->busy){
		spinlock_unlock(&state->lock);
		return EFI_UNSUPPORTED;
	}
	if(processor->enabled!=enable){
		processor->enabled=enable;
		if(enable)state->enabled++;
		else if(state->enabled)state->enabled--;
	}
	processor->healthy=healthy;
	spinlock_unlock(&state->lock);
	wait_queue_wake_all(&state->wait);
	return EFI_SUCCESS;
}

static efi_status mp_invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_mp_state*state=data;
	if(method>=EFI_MP_METHOD_COUNT||!state->backing||args[0]!=state->backing)
		return EFI_INVALID_PARAMETER;
	size_t caller=0;
	bool ap=mp_caller_is_ap(state,&caller);
	if(method==EFI_MP_WHO_AM_I){
		if(!args[1]||!mp_user_range(domain,args[1],sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
		return mm_copy_to_user(domain->mm,args[1],&caller,sizeof(caller))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
	}
	if(ap)return EFI_DEVICE_ERROR;
	switch(method){
		case EFI_MP_GET_NUMBER_OF_PROCESSORS:return mp_get_number(state,args);
		case EFI_MP_GET_PROCESSOR_INFO:return mp_get_info(state,args);
		case EFI_MP_ENABLE_DISABLE_AP:return mp_enable_disable(domain,state,args);
		case EFI_MP_SWITCH_BSP:return EFI_UNSUPPORTED;
		default:return EFI_UNSUPPORTED;
	}
}

static efi_mp_request*mp_request_create(efi_mp_state*state,efi_image_record*record,efi_domain_event*event){
	efi_mp_request*request=zalloc(sizeof(*request));
	if(!request)return NULL;
	request->failed=zalloc(state->count*sizeof(*request->failed));
	request->completed=zalloc(state->count*sizeof(*request->completed));
	request->responsible=zalloc(state->count*sizeof(*request->responsible));
	if(!request->failed||!request->completed||!request->responsible){
		free(request->failed);
		free(request->completed);
		free(request->responsible);
		free(request);
		return NULL;
	}
	request->state=state;
	request->record=record;
	request->event=event;
	request->count=state->count;
	request->timer_wait=(wait_queue)wait_queue_initiator("efi-mp-timeout");
	completion_init(&request->timer_done,"efi-mp-timeout");
	request->refs=1;
	return request;
}

static efi_status mp_startup(efi_provider_call*call,efi_domain*domain,efi_mp_state*state,unsigned method,const uint64_t*args){
	if(!state->backing||args[0]!=state->backing)return EFI_INVALID_PARAMETER;
	size_t caller=0;
	if(mp_caller_is_ap(state,&caller))return EFI_DEVICE_ERROR;
	bool all=method==EFI_MP_STARTUP_ALL_APS;
	if(!args[1]||!efi_guest_address_valid(domain->mm,args[1]))return EFI_INVALID_PARAMETER;
	uintn_t output=args[6];
	if(output&&!mp_user_range(domain,output,all?sizeof(uintn_t):sizeof(uint8_t),VM_WRITE))
		return EFI_INVALID_PARAMETER;
	bool single_thread=all&&args[2]!=0;
	uintn_t event_handle=args[3];
	uintn_t timeout=args[4];
	bool nonblocking=event_handle!=0;
	if(nonblocking&&__atomic_load_n(&domain->ready_to_boot,__ATOMIC_ACQUIRE))return EFI_UNSUPPORTED;
	size_t selected=SIZE_MAX;
	spinlock_lock(&state->lock);
	bool busy=state->stopping;
	size_t eligible=0;
	if(all){
		for(size_t i=0;i<state->count;i++)
			if(i!=state->bsp&&state->processors[i].enabled){
				eligible++;
				if(state->processors[i].request||state->processors[i].busy)busy=true;
			}
	}else{
		uintn_t number=args[2];
		if(number>=state->count){
			spinlock_unlock(&state->lock);
			return EFI_NOT_FOUND;
		}
		efi_mp_processor*processor=&state->processors[number];
		if(number==state->bsp||!processor->enabled){
			spinlock_unlock(&state->lock);
			return EFI_INVALID_PARAMETER;
		}
		if(processor->request||processor->busy)busy=true;
		selected=number;
		eligible=1;
	}
	spinlock_unlock(&state->lock);
	if(busy)return EFI_NOT_READY;
	if(!eligible)return EFI_NOT_STARTED;
	efi_domain_event*event=NULL;
	if(event_handle&&efi_event_pin(domain,event_handle,&event)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	efi_image_record*temporary=efi_provider_call_image_get(call,args[1]);
	efi_image_record*record=efi_image_callback_pin(temporary);
	efi_image_unref(temporary);
	if(!record){
		if(event)efi_event_release(domain,event);
		return EFI_ACCESS_DENIED;
	}
	efi_mp_request*request=mp_request_create(state,record,event);
	if(!request){
		efi_image_call_put(record);
		if(event)efi_event_release(domain,event);
		return EFI_OUT_OF_RESOURCES;
	}
	request->procedure=args[1];
	request->argument=args[5];
	request->event_handle=event_handle;
	request->single_thread=single_thread;
	request->nonblocking=nonblocking;
	request->blocking=!nonblocking;
	request->starting=true;
	request->finished_address=all?0:output;
	request->failed_address=all?output:0;
	uint64_t milliseconds=mp_milliseconds(timeout);
	uint64_t deadline=mp_deadline(milliseconds);
	if(nonblocking){
		if(all){
			uintn_t none=0;
			if(output)(void)mm_copy_to_user(domain->mm,output,&none,sizeof(none));
		}else mp_write_finished(request,false);
	}
	if(all){
		for(size_t i=0;i<state->count;i++){
			request->responsible[i]=i!=state->bsp&&state->processors[i].enabled;
			if(request->responsible[i])request->pending++;
		}
	}else{
		request->responsible[selected]=true;
		request->pending=1;
	}
	for(size_t i=0;i<state->count;i++){
		if(!request->responsible[i])continue;
		int r=mp_worker_create(state,&state->processors[i]);
		if(r){
			bool aborted=!efi_event_live(domain);
			mp_release_request(request);
			return aborted?EFI_ABORTED:EFI_OUT_OF_RESOURCES;
		}
	}
	if(nonblocking&&milliseconds){
		int r=mp_timer_start(request,deadline);
		if(r){
			mp_release_request(request);
			return r==ECANCELED?EFI_ABORTED:EFI_OUT_OF_RESOURCES;
		}
	}
	if(!all||!single_thread){
		for(size_t i=0;i<state->count;i++)
			if(request->responsible[i])mp_dispatch_one(state,request,i);
	}else{
		size_t next=mp_next_responsible(request);
		if(next!=SIZE_MAX)mp_dispatch_one(state,request,next);
	}
	bool finalize=false;
	bool wake_timer=false;
	spinlock_lock(&state->lock);
	request->starting=false;
	if(request->pending==0&&request->live==0&&!request->finalized){
		if(!request->blocking){
			request->finalized=true;
			finalize=true;
		}
	}else if(request->timer_task)wake_timer=true;
	spinlock_unlock(&state->lock);
	if(wake_timer)wait_queue_wake_all(&request->timer_wait);
	if(finalize){
		mp_request_finalize(request);
		return EFI_SUCCESS;
	}
	if(nonblocking)return EFI_SUCCESS;
	bool timed_out=false,aborted=false;
	spinlock_lock(&state->lock);
	while(request->pending){
		if(!efi_event_live(domain)){
			aborted=true;
			break;
		}
		int r=0;
		if(deadline){
			uint64_t now=timer_read_milliseconds();
			if(now>=deadline){
				timed_out=true;
				break;
			}
			r=wait_queue_wait_guarded_timeout(&state->wait,&state->lock,deadline-now);
			if(r==ETIMEDOUT){
				timed_out=true;
				break;
			}
		}else{
			r=wait_queue_wait_guarded(&state->wait,&state->lock);
			if(r==EINTR&&!efi_event_live(domain)){
				aborted=true;
				break;
			}
		}
	}
	spinlock_unlock(&state->lock);
	if(timed_out||aborted){
		mp_abort_request(request);
		spinlock_lock(&state->lock);
		request->finalized=true;
		spinlock_unlock(&state->lock);
		mp_request_finalize(request);
		efi_status status=timed_out?EFI_TIMEOUT:EFI_ABORTED;
		return status;
	}
	spinlock_lock(&state->lock);
	request->finalized=true;
	spinlock_unlock(&state->lock);
	mp_request_finalize(request);
	return EFI_SUCCESS;
}

#if defined(HAVE_cpu_context_aarch64)
static void mp_processor_information(efi_processor_information*info,uint64_t mpidr,uint64_t fallback){
	memzero(info,sizeof(*info));
	uint64_t id=mpidr?mpidr:fallback;
	info->processor_id=id&UINT64_C(0xff00ffffff);
	uint32_t aff0=(uint32_t)(id&0xffU);
	uint32_t aff1=(uint32_t)((id>>8)&0xffU);
	uint32_t aff2=(uint32_t)((id>>16)&0xffU);
	uint32_t aff3=(uint32_t)((id>>32)&0xffU);
	if(id&CPU_V2_EXTENDED_TOPOLOGY){
		info->location.package=aff2;
		info->location.core=aff1;
		info->location.thread=aff0;
		info->extended_information.location2.package=aff3;
		info->extended_information.location2.die=aff2;
		info->extended_information.location2.core=aff1;
		info->extended_information.location2.thread=aff0;
	}else{
		info->location.package=aff1;
		info->location.core=aff0;
		info->location.thread=0;
		info->extended_information.location2.package=aff2;
		info->extended_information.location2.die=aff1;
		info->extended_information.location2.core=aff0;
		info->extended_information.location2.thread=0;
	}
}
#endif

static void mp_destroy(efi_domain*domain,void*data){
	efi_mp_state*state=data;
	if(!state)return;
	mp_stop_workers(state);
	if(state->published)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state->processors);
	free(state);
}

static int mp_create(efi_domain*domain,void**output){
#if defined(HAVE_cpu_context_aarch64)
	efi_mp_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	state->lock=(spinlock)spinlock_initiator;
	state->wait=(wait_queue)wait_queue_initiator("efi-mp");
	efi_status status=EFI_DEVICE_ERROR;
	cpu*current=cpu_get_current();
	size_t count=0;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(processor&&processor->status==CPU_RUNNING)count++;
	}
	if(!count)goto fail;
	state->processors=zalloc(count*sizeof(*state->processors));
	if(!state->processors){status=EFI_OUT_OF_RESOURCES;goto fail;}
	size_t at=0,bsp=0;
	for(size_t i=0;i<ARRAY_SIZE(cpus_virt_map);i++){
		cpu*processor=cpus_virt_map[i];
		if(!processor||processor->status!=CPU_RUNNING)continue;
		efi_mp_processor*entry=&state->processors[at];
		entry->state=state;
		entry->cpu_index=processor->index;
		entry->enabled=true;
		entry->healthy=true;
		mp_processor_information(&entry->info,processor->cpu_id,processor->cpu_id);
		if(processor==current)bsp=at;
		at++;
	}
	state->count=count;
	state->enabled=count;
	state->bsp=bsp;
	status=efi_provider_stubs_create(
		domain,EFI_PROVIDER_MP_SERVICES,EFI_MP_METHOD_COUNT,&state->stubs
	);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(
		domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing
	);
	if(status!=EFI_SUCCESS)goto fail;
	efi_mp_services_protocol protocol={
		.get_number_of_processors=(efi_mp_get_number_of_processors)state->stubs,
		.get_processor_info=(efi_mp_get_processor_info)(state->stubs+EFI_PROVIDER_STUB_SIZE),
		.startup_all_aps=(efi_mp_startup_all_aps)(state->stubs+2*EFI_PROVIDER_STUB_SIZE),
		.startup_this_ap=(efi_mp_startup_this_ap)(state->stubs+3*EFI_PROVIDER_STUB_SIZE),
		.switch_bsp=(efi_mp_switch_bsp)(state->stubs+4*EFI_PROVIDER_STUB_SIZE),
		.enable_disable_ap=(efi_mp_enable_disable_ap)(state->stubs+5*EFI_PROVIDER_STUB_SIZE),
		.who_am_i=(efi_mp_who_am_i)(state->stubs+6*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	uintn_t handle=state->backing;
	efi_protocol_binding binding={gEfiMpServiceProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&handle,&binding,1,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	state->handle=handle;
	state->published=true;
	*output=state;
	return 0;
fail:
	mp_destroy(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
#else
	(void)domain;
	(void)output;
	return ENOTSUP;
#endif
}

static void mp_quiesce(efi_domain*domain,void*data){
	(void)domain;
	mp_stop_workers(data);
}

static void mp_stop_workers(efi_mp_state*state){
	if(!state)return;
	spinlock_lock(&state->lock);
	state->stopping=true;
	spinlock_unlock(&state->lock);
	wait_queue_wake_all(&state->wait);
	for(size_t i=0;i<state->count;i++){
		efi_mp_request*request=NULL;
		task*worker=NULL;
		bool running=false;
		spinlock_lock(&state->lock);
		request=state->processors[i].request;
		if(request)request->refs++;
		if(state->processors[i].image)
			__atomic_store_n(&state->processors[i].image->ap_stopping,true,__ATOMIC_RELEASE);
		if(state->processors[i].worker){
			worker=task_get(state->processors[i].worker);
			running=state->processors[i].running;
		}
		spinlock_unlock(&state->lock);
		if(request){
			mp_abort_request(request);
			bool finalize;
			spinlock_lock(&state->lock);
			finalize=!request->finalized;
			if(finalize)request->finalized=true;
			spinlock_unlock(&state->lock);
			if(finalize)mp_request_finalize(request);
			else mp_timer_stop(request);
			mp_request_unref(request);
		}
		if(worker){
			if(running)(void)signal_send(worker,SIGKILL,SI_KERNEL,0);
			task_put(worker);
		}
	}
	wait_queue_wake_all(&state->wait);
	spinlock_lock(&state->lock);
	for(;;){
		bool present=false;
		for(size_t i=0;i<state->count;i++)
			if(state->processors[i].image){
				present=true;
				break;
			}
		if(!present)break;
		(void)wait_queue_wait_guarded(&state->wait,&state->lock);
	}
	state->stopping=false;
	spinlock_unlock(&state->lock);
	wait_queue_wake_all(&state->wait);
}

typedef struct efi_mp_handoff{
	bool stopped;
}efi_mp_handoff;

static int mp_handoff_prepare(efi_domain*domain,void*data,void**prepared){
	(void)domain;
	efi_mp_state*state=data;
	efi_mp_handoff*snapshot=zalloc(sizeof(*snapshot));
	if(!snapshot)return ENOMEM;
	mp_stop_workers(state);
	snapshot->stopped=true;
	*prepared=snapshot;
	return 0;
}

static int mp_handoff_drain(efi_domain*domain,void*data,void*prepared){
	(void)domain;
	(void)data;
	return prepared?0:EINVAL;
}

static int mp_handoff_rollback(efi_domain*domain,void*data,void*prepared){
	(void)domain;
	efi_mp_state*state=data;
	efi_mp_handoff*snapshot=prepared;
	if(!snapshot)return EINVAL;
	snapshot->stopped=false;
	state->stopping=false;
	wait_queue_wake_all(&state->wait);
	return 0;
}

static int mp_handoff_release(efi_domain*domain,void*data,void*prepared){
	(void)domain;
	(void)data;
	free(prepared);
	return 0;
}

static int mp_handoff_commit(efi_domain*domain,void*data,void*prepared){
	(void)domain;
	(void)data;
	return prepared?0:EINVAL;
}

static const efi_provider_handoff_ops mp_handoff_ops={
	.prepare=mp_handoff_prepare,
	.drain=mp_handoff_drain,
	.rollback=mp_handoff_rollback,
	.release=mp_handoff_release,
	.commit=mp_handoff_commit,
};

static unsigned mp_argument_count(unsigned method){
	static const uint8_t counts[EFI_MP_METHOD_COUNT]={3,3,7,7,3,4,2};
	return method<EFI_MP_METHOD_COUNT?counts[method]:0;
}

static bool mp_needs_context(unsigned method,const uint64_t*args){
	(void)args;
	return method==EFI_MP_STARTUP_ALL_APS||method==EFI_MP_STARTUP_THIS_AP;
}

static efi_status mp_begin(efi_provider_call*call,efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_mp_state*state=data;
	if(method!=EFI_MP_STARTUP_ALL_APS&&method!=EFI_MP_STARTUP_THIS_AP)
		return mp_invoke(domain,state,method,args);
	return mp_startup(call,domain,state,method,args);
}

static const efi_provider_ops mp_services_provider={
	.type=EFI_PROVIDER_MP_SERVICES,
	.create=mp_create,
	.quiesce=mp_quiesce,
	.destroy=mp_destroy,
	.argument_count=mp_argument_count,
	.invoke=mp_invoke,
	.begin=mp_begin,
	.needs_context=mp_needs_context,
	.concurrent_calls=true,
	.handoff=&mp_handoff_ops,
};

REGISTER_EFI_PROVIDER(mp_services_provider);
