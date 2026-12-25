/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"provider-private.h"

bool efi_provider_test_fail_stubs;
#include"call-private.h"
#include"discovery.h"
#include"../execution/execution-private.h"
#include"../domain/memory-arena.h"

typedef enum efi_provider_prepare_state{
	EFI_PROVIDER_UNPREPARED,
	EFI_PROVIDER_PREPARING,
	EFI_PROVIDER_PREPARED,
}efi_provider_prepare_state;

typedef enum efi_provider_activity{
	EFI_PROVIDER_ACTIVITY_EXTERNAL,
	EFI_PROVIDER_ACTIVITY_BACKGROUND,
}efi_provider_activity;

static void provider_destroy(efi_domain*domain,efi_provider_instance*instance){
	if(instance->state&&instance->ops->destroy)
		instance->ops->destroy(domain,instance->state);
	free(instance);
}

static void provider_call_finished_locked(
	efi_domain*domain,efi_provider_instance*instance,list**destroyed
){
	wait_queue_wake_all(&instance->calls_wait);
	if(!instance->retired||instance->calls)return;
	if(!destroyed)return;
	list_obj_strip(&domain->provider_retired,&instance->retired_node);
	instance->retired=false;
	if(destroyed)list_obj_add(destroyed,&instance->retired_node);
}

void efi_provider_destroy_list(efi_domain*domain,list*destroyed){
	while(destroyed){
		list*l=list_first(destroyed);
		container_val(instance,l,efi_provider_instance,retired_node);
		list_obj_strip(&destroyed,&instance->retired_node);
		provider_destroy(domain,instance);
	}
}

void efi_provider_call_finished_locked(
	efi_domain*domain,efi_provider_instance*instance,list**destroyed
){
	provider_call_finished_locked(domain,instance,destroyed);
}

void efi_provider_call_finished(efi_domain*domain,efi_provider_instance*instance){
	list*destroyed=NULL;
	if(!domain||!instance)return;
	mutex_lock_uninterruptible(&domain->provider_lock);
	provider_call_finished_locked(domain,instance,&destroyed);
	mutex_unlock(&domain->provider_lock);
	efi_provider_destroy_list(domain,destroyed);
}

static efi_provider_instance*find_provider(efi_domain*domain,efi_provider_type type){
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(instance->ops->type==type)return instance;
	}
	return NULL;
}

void*efi_provider_state(efi_domain*domain,efi_provider_type type){
	mutex_lock_uninterruptible(&domain->provider_lock);
	efi_provider_instance*instance=find_provider(domain,type);
	void*state=instance&&instance->ready?instance->state:NULL;
	mutex_unlock(&domain->provider_lock);
	return state;
}

static int prepare_provider(
	efi_domain*domain,const efi_provider_ops*const*providers,efi_provider_prepare_state*states,
	efi_provider_type type,efi_provider_refresh_kind kind,bool*deferred,list**destroyed
){
	const efi_provider_ops*ops=providers[type];
	if(states[type]==EFI_PROVIDER_PREPARED)return 0;
	if(states[type]==EFI_PROVIDER_PREPARING)return ELOOP;
	if(!ops)return ENODEV;
	states[type]=EFI_PROVIDER_PREPARING;
	bool pending=false;
	for(efi_provider_type dependency=0;dependency<EFI_PROVIDER_COUNT;dependency++){
		if(!(ops->dependencies&(UINT64_C(1)<<dependency)))continue;
		int r=prepare_provider(domain,providers,states,dependency,kind,deferred,destroyed);
		if(r){
			states[type]=EFI_PROVIDER_UNPREPARED;
			return r;
		}
		efi_provider_instance*instance=find_provider(domain,dependency);
		if(instance->calls||instance->dirty)pending=true;
	}
	efi_provider_instance*instance=find_provider(domain,type);
	if(!instance){
		if(!(instance=zalloc(sizeof(*instance)))){
			states[type]=EFI_PROVIDER_UNPREPARED;
			return ENOMEM;
		}
		instance->ops=ops;
		mutex_init(&instance->call_lock,"efi-provider-call");
		instance->calls_wait=(wait_queue)wait_queue_initiator("efi-provider-calls");
		instance->calls=1;
		list_obj_add(&domain->providers,&instance->node);
		mutex_unlock(&domain->provider_lock);
		int r=ops->create(domain,&instance->state);
		mutex_lock_uninterruptible(&domain->provider_lock);
		instance->calls--;
		bool retired=instance->retired;
		provider_call_finished_locked(domain,instance,destroyed);
		if(instance->dirty)*deferred=true;
		if(r){
			if(!retired){
				list_obj_strip(&domain->providers,&instance->node);
				free(instance);
			}
			states[type]=EFI_PROVIDER_UNPREPARED;
			return r;
		}
		if(retired){
			states[type]=EFI_PROVIDER_UNPREPARED;
			return ECANCELED;
		}
		instance->ready=true;
	}
	if(instance->calls||pending){
		instance->dirty=true;
		*deferred=true;
	}
	else if(ops->refresh){
		instance->dirty=false;
		instance->calls++;
		mutex_unlock(&domain->provider_lock);
		if(!instance->ops->concurrent_calls)mutex_lock_uninterruptible(&instance->call_lock);
		int r=ops->refresh(domain,instance->state,kind);
		if(!instance->ops->concurrent_calls)mutex_unlock(&instance->call_lock);
		mutex_lock_uninterruptible(&domain->provider_lock);
		instance->calls--;
		bool retired=instance->retired;
		provider_call_finished_locked(domain,instance,destroyed);
		if(instance->dirty)*deferred=true;
		if(retired){
			states[type]=EFI_PROVIDER_UNPREPARED;
			return ECANCELED;
		}
		if(r){
			instance->dirty=true;
			states[type]=EFI_PROVIDER_UNPREPARED;
			return r;
		}
	}else instance->dirty=false;
	states[type]=EFI_PROVIDER_PREPARED;
	return 0;
}

static bool activity_get(efi_domain*domain,efi_provider_activity activity){
	mutex_lock_uninterruptible(&domain->lock);
	bool live=efi_event_live(domain);
	if(live){
		if(activity==EFI_PROVIDER_ACTIVITY_BACKGROUND)domain->provider_background_calls++;
		else domain->provider_calls++;
	}
	mutex_unlock(&domain->lock);
	return live;
}

static void finish_dying(efi_domain*domain){
	task*current=task_current();
	mutex_lock_uninterruptible(&domain->lock);
	bool finish=domain->state==EFI_DOMAIN_DYING&&!domain->provider_calls&&domain->dispatcher_task!=current;
	mutex_unlock(&domain->lock);
	if(finish)(void)efi_domain_destroy(domain);
}

static void activity_put(efi_domain*domain,efi_provider_activity activity){
	mutex_lock_uninterruptible(&domain->lock);
	if(activity==EFI_PROVIDER_ACTIVITY_BACKGROUND)domain->provider_background_calls--;
	else domain->provider_calls--;
	mutex_unlock(&domain->lock);
	if(activity==EFI_PROVIDER_ACTIVITY_EXTERNAL)finish_dying(domain);
}

/*
 * All that the Runtime of an unprivileged image has. A provider is only for
 * this list if it stays within the image's memory, or asks what the Runtime
 * may do before each thing it does to anything else.
 */
static bool private_provider(const efi_domain*domain,efi_provider_type type){
	switch(type){
		/* These go by ids, and those of another user namespace say nothing here. */
		case EFI_PROVIDER_BLOCK:
		case EFI_PROVIDER_FILESYSTEM:return !domain->private_foreign;
		case EFI_PROVIDER_CONSOLE:
		case EFI_PROVIDER_HASH:
		case EFI_PROVIDER_HASH2:
		case EFI_PROVIDER_DECOMPRESS:
		case EFI_PROVIDER_MEMORY_ATTRIBUTE:
		case EFI_PROVIDER_SECURITY:
		case EFI_PROVIDER_METRONOME:
		case EFI_PROVIDER_TIMESTAMP:
		case EFI_PROVIDER_UNICODE_COLLATION:
		case EFI_PROVIDER_DEVICE_PATH_UTILITIES:
		case EFI_PROVIDER_DEVICE_PATH_TO_TEXT:
		case EFI_PROVIDER_DEVICE_PATH_FROM_TEXT:return true;
		default:return false;
	}
}

static int refresh_kind(efi_domain*domain,efi_provider_refresh_kind kind,efi_provider_activity activity){
	const efi_provider_ops*providers[EFI_PROVIDER_COUNT]={0};
	efi_provider_prepare_state states[EFI_PROVIDER_COUNT]={0};
	int r=0;
	bool deferred=false;
	list*destroyed=NULL;
	if(!domain)return EINVAL;
	efi_domain_ref(domain);
	if(!activity_get(domain,activity)){
		efi_domain_unref(domain);
		return ECANCELED;
	}
	mutex_lock_uninterruptible(&domain->provider_lock);
	if(!efi_event_live(domain))r=ECANCELED;
	else{
		FOREACH_INITDATA(INITDATA_EFI_PROVIDER,item){
			const efi_provider_ops*ops=item.data->value;
			if(ops&&domain->handoff==EFI_HANDOFF_VM&&!ops->vm_safe)continue;
			if(ops&&domain->private&&!private_provider(domain,ops->type))continue;
			if(!ops||ops->type>=EFI_PROVIDER_COUNT||providers[ops->type]){
				r=EINVAL;
				break;
			}
			providers[ops->type]=ops;
		}
		if(!r)for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT;type++)if(providers[type]){
			int error=prepare_provider(domain,providers,states,type,kind,&deferred,&destroyed);
			if(error==EAGAIN||error==EBUSY){
				if(!r)r=error;
				continue;
			}
			if(error){
				r=error;
				break;
			}
		}
	}
	mutex_unlock(&domain->provider_lock);
	efi_provider_destroy_list(domain,destroyed);
	activity_put(domain,activity);
	if(deferred&&activity==EFI_PROVIDER_ACTIVITY_EXTERNAL)efi_provider_discovery_schedule(domain);
	efi_domain_unref(domain);
	if(!r&&deferred&&activity==EFI_PROVIDER_ACTIVITY_BACKGROUND)r=EAGAIN;
	return r;
}

int efi_providers_refresh(efi_domain*domain){
	int r=refresh_kind(domain,EFI_PROVIDER_REFRESH_DISCOVER,EFI_PROVIDER_ACTIVITY_EXTERNAL);
	if(!domain)return r;
	mutex_lock_uninterruptible(&domain->lock);
	bool enabled=domain->tables&&domain->state==EFI_DOMAIN_LIVE;
	mutex_unlock(&domain->lock);
	if(enabled){
		bool pending=r==EAGAIN||r==EBUSY;
		int start=efi_provider_discovery_start(domain);
		if(!start&&pending)efi_provider_discovery_schedule(domain);
		/* Unrelated busy media must not prevent Apps from using already prepared providers. */
		if(!r||pending)r=start;
	}
	return r;
}

int efi_providers_refresh_background(efi_domain*domain){
	return refresh_kind(domain,EFI_PROVIDER_REFRESH_DISCOVER,EFI_PROVIDER_ACTIVITY_BACKGROUND);
}

efi_provider_instance*efi_provider_call_get(efi_domain*domain,efi_provider_type type,efi_provider_callback callback){
	efi_provider_instance*instance;
	bool background=efi_provider_discovery_current(domain);
	mutex_lock_uninterruptible(&domain->provider_lock);
	instance=find_provider(domain,type);
	bool supported=false;
	if(instance&&instance->ready)switch(callback){
		case EFI_PROVIDER_CALL_INVOKE:supported=instance->ops->invoke!=NULL;break;
		case EFI_PROVIDER_CALL_CONTEXT:supported=instance->ops->begin||instance->ops->invoke;break;
		case EFI_PROVIDER_CALL_IMAGE_SOURCE:supported=instance->ops->image_source!=NULL;break;
		case EFI_PROVIDER_CALL_FILE_PATH:supported=instance->ops->file_path!=NULL;break;
		case EFI_PROVIDER_CALL_DEVICE:supported=instance->ops->device!=NULL;break;
		case EFI_PROVIDER_CALL_HANDLE_DISK:supported=instance->ops->handle_disk!=NULL;break;
		case EFI_PROVIDER_CALL_IMAGE_REMOVE:supported=instance->ops->image_remove!=NULL;break;
		case EFI_PROVIDER_CALL_FOREGROUND:supported=instance->ops->foreground!=NULL;break;
	}
	mutex_lock_uninterruptible(&domain->lock);
	if(instance&&supported&&(!instance->handoff_reserved||instance->ops->handoff_calls)&&efi_event_live(domain)){
		if(background)domain->provider_background_calls++;
		else domain->provider_calls++;
		instance->calls++;
		efi_domain_ref(domain);
	}else instance=NULL;
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	if(instance&&!instance->ops->concurrent_calls)mutex_lock_uninterruptible(&instance->call_lock);
	return instance;
}

void efi_provider_call_drop(efi_domain*domain,efi_provider_instance*instance,bool background){
	list*destroyed=NULL;
	if(!instance->ops->concurrent_calls)mutex_unlock(&instance->call_lock);
	mutex_lock_uninterruptible(&domain->provider_lock);
	bool refresh=instance->dirty;
	instance->calls--;
	provider_call_finished_locked(domain,instance,&destroyed);
	mutex_lock_uninterruptible(&domain->lock);
	if(background)domain->provider_background_calls--;
	else domain->provider_calls--;
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	efi_provider_destroy_list(domain,destroyed);
	if(refresh)efi_provider_discovery_schedule(domain);
	if(!background)finish_dying(domain);
	efi_domain_unref(domain);
}

static void provider_call_unlocked_drop(efi_domain*domain,efi_provider_instance*instance,bool background){
	list*destroyed=NULL;
	mutex_lock_uninterruptible(&domain->provider_lock);
	bool refresh=instance->dirty;
	instance->calls--;
	provider_call_finished_locked(domain,instance,&destroyed);
	mutex_lock_uninterruptible(&domain->lock);
	if(background)domain->provider_background_calls--;
	else domain->provider_calls--;
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	efi_provider_destroy_list(domain,destroyed);
	if(refresh)efi_provider_discovery_schedule(domain);
	if(!background)finish_dying(domain);
	efi_domain_unref(domain);
}

void efi_provider_call_put(efi_domain*domain,efi_provider_instance*instance){
	efi_provider_call_drop(domain,instance,efi_provider_discovery_current(domain));
}

static bool provider_stub_decode(efi_domain*domain,uintn_t function,efi_provider_type*type,unsigned*method){
	uintn_t page=round_down(function,PAGE_SIZE),offset=function-page;
	if(!efi_guest_address_valid(domain->mm,function)||function%EFI_PROVIDER_STUB_SIZE||
		offset>PAGE_SIZE-5*sizeof(uint32_t))return false;
	efi_arena_view view;
	bool owned=false;
	mutex_lock_uninterruptible(&domain->lock);
	if(efi_arena_find_locked(domain,page,&view)){
		efi_page_record*record=efi_arena_record(&view,(page-mm_pinned_phys(view.memory))/PAGE_SIZE);
		owned=record&&record->source==EFI_ALLOCATION_OWNED&&record->type==efi_bs_code&&
			(record->prot&VM_EXEC);
	}
	mutex_unlock(&domain->lock);
	if(!owned)return false;
	uint32_t code[5];
	if(mm_copy_from_user(domain->mm,code,function,sizeof(code)))return false;
	const uint32_t instruction_mask=0xFFE0001FU;
	if((code[0]&instruction_mask)!=0xD2800008U||
		(code[1]&instruction_mask)!=0xD2800009U||
		(code[2]&instruction_mask)!=0xD280000AU||
		code[3]!=efi_service_trap_instruction(domain)||code[4]!=0xD65F03C0U)return false;
	uintn_t value_type=(code[1]>>5)&0xFFFFU;
	uintn_t value_method=(code[2]>>5)&0xFFFFU;
	if(value_type>=EFI_PROVIDER_COUNT||value_method>UINT_MAX)return false;
	*type=(efi_provider_type)value_type;
	*method=(unsigned)value_method;
	return true;
}

efi_provider_instance*efi_provider_stub_call_get(
	efi_domain*domain,uintn_t function,efi_provider_type*type,unsigned*method,bool*background_out
){
	if(!domain||!type||!method||!background_out)return NULL;
	efi_provider_type decoded_type;
	unsigned decoded_method;
	if(!provider_stub_decode(domain,function,&decoded_type,&decoded_method))return NULL;
	bool background=efi_provider_discovery_current(domain);
	mutex_lock_uninterruptible(&domain->provider_lock);
	efi_provider_instance*instance=find_provider(domain,decoded_type);
	bool supported=instance&&instance->ready&&instance->ops->argument_count;
	if(supported){
		unsigned count=instance->ops->argument_count(decoded_method);
		supported=count==EFI_PROVIDER_NO_ARGUMENTS||
			(count&&count<=EFI_PROVIDER_ARGUMENTS_MAX);
		supported=supported&&(instance->ops->begin||instance->ops->invoke);
	}
	mutex_lock_uninterruptible(&domain->lock);
	if(instance&&supported&&(!instance->handoff_reserved||instance->ops->handoff_calls)&&efi_event_live(domain)){
		if(background)domain->provider_background_calls++;
		else domain->provider_calls++;
		instance->calls++;
		efi_domain_ref(domain);
	}else instance=NULL;
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	if(!instance)return NULL;
	*type=decoded_type;
	*method=decoded_method;
	*background_out=background;
	return instance;
}

void efi_provider_stub_call_put(efi_domain*domain,efi_provider_instance*instance,bool background){
	if(instance)provider_call_unlocked_drop(domain,instance,background);
}

int efi_providers_foreground(efi_domain*domain){
	int result=0;
	for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT;type++){
		efi_provider_instance*instance=efi_provider_call_get(domain,type,EFI_PROVIDER_CALL_FOREGROUND);
		if(!instance)continue;
		int r=instance->ops->foreground(domain,instance->state);
		efi_provider_call_put(domain,instance);
		if(r&&!result)result=r;
	}
	return result;
}

void efi_providers_image_remove(efi_domain*domain,efi_image_record*image){
	if(!domain||!image||!efi_event_live(domain))return;
	for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT;type++){
		efi_provider_instance*instance=efi_provider_call_get(domain,type,EFI_PROVIDER_CALL_IMAGE_REMOVE);
		if(!instance)continue;
		instance->ops->image_remove(domain,instance->state,image);
		efi_provider_call_put(domain,instance);
	}
}

void efi_providers_cancel(efi_domain*domain){
	efi_provider_discovery_request_stop(domain);
	mutex_lock_uninterruptible(&domain->provider_lock);
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(instance->ready&&instance->ops->cancel)
			instance->ops->cancel(domain,instance->state);
	}
	mutex_unlock(&domain->provider_lock);
}

void efi_providers_quiesce(efi_domain*domain){
	efi_provider_discovery_stop(domain);
	mutex_lock_uninterruptible(&domain->provider_lock);
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(!instance->ops->quiesce)continue;
		mutex_unlock(&domain->provider_lock);
		if(!instance->ops->concurrent_calls)mutex_lock_uninterruptible(&instance->call_lock);
		instance->ops->quiesce(domain,instance->state);
		if(!instance->ops->concurrent_calls)mutex_unlock(&instance->call_lock);
		mutex_lock_uninterruptible(&domain->provider_lock);
	}
	mutex_unlock(&domain->provider_lock);
}

void efi_providers_clear(efi_domain*domain){
	list*destroyed=NULL;
	if(!domain)return;
	efi_provider_discovery_stop(domain);
	mutex_lock_uninterruptible(&domain->provider_lock);
	while(domain->providers){
		container_val(instance,list_first(domain->providers),efi_provider_instance,node);
		list_obj_strip(&domain->providers,&instance->node);
		instance->ready=false;
		instance->retired=true;
		if(instance->calls)list_obj_add(&domain->provider_retired,&instance->retired_node);
		else list_obj_add(&destroyed,&instance->retired_node);
	}
	mutex_unlock(&domain->provider_lock);
	efi_provider_destroy_list(domain,destroyed);
}

efi_status efi_provider_image_source(
	efi_domain*domain,const void*path,size_t size,bool read,void**data,size_t*length,uintn_t*device,size_t*matched
){
	efi_status status=EFI_NOT_FOUND;
	for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT;type++){
		efi_provider_instance*instance=efi_provider_call_get(domain,type,EFI_PROVIDER_CALL_IMAGE_SOURCE);
		if(!instance)continue;
		if(!instance->ops->image_source){
			efi_provider_call_put(domain,instance);
			continue;
		}
		status=instance->ops->image_source(domain,instance->state,path,size,read,data,length,device,matched);
		efi_provider_call_put(domain,instance);
		if(status!=EFI_NOT_FOUND)break;
	}
	return status;
}

efi_status efi_provider_file_path(efi_domain*domain,struct file*f,void**path,size_t*size,uintn_t*device,size_t*matched){
	efi_status status=EFI_NOT_FOUND;
	for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT;type++){
		efi_provider_instance*instance=efi_provider_call_get(domain,type,EFI_PROVIDER_CALL_FILE_PATH);
		if(!instance)continue;
		if(!instance->ops->file_path){
			efi_provider_call_put(domain,instance);
			continue;
		}
		status=instance->ops->file_path(domain,instance->state,f,path,size,device,matched);
		efi_provider_call_put(domain,instance);
		if(status!=EFI_NOT_FOUND)break;
	}
	return status;
}

bool efi_provider_user_range(mm_struct*mm,uintn_t address,size_t size,uint32_t permissions){
	if(!size)return true;
	if(!mm||!address||address<VIRT_USER_START||size>VIRT_USER_END||address>VIRT_USER_END-size)return false;
	uintn_t end=address+size;
	spinlock_lock(&mm->lock);
	for(list*l=list_first(mm->areas);l;l=list_next(l)){
		container_val(area,l,vm_area,node);
		if(area->end<=address)continue;
		if(area->start>address||(area->prot&permissions)!=permissions)break;
		address=MIN(end,area->end);
		if(address==end)break;
	}
	spinlock_unlock(&mm->lock);
	return address==end;
}

efi_status efi_provider_device(
	efi_domain*domain,efi_provider_device_kind kind,uint64_t id,uintn_t*handle,void**path,size_t*size
){
	efi_status status=EFI_NOT_FOUND;
	for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT;type++){
		efi_provider_instance*instance=efi_provider_call_get(domain,type,EFI_PROVIDER_CALL_DEVICE);
		if(!instance)continue;
		if(instance->ops->device)status=instance->ops->device(domain,instance->state,kind,id,handle,path,size);
		efi_provider_call_put(domain,instance);
		if(status!=EFI_NOT_FOUND)break;
	}
	return status;
}

efi_status efi_provider_handle_disk(efi_domain*domain,uintn_t handle,uint64_t*id){
	efi_status status=EFI_NOT_FOUND;
	for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT&&status==EFI_NOT_FOUND;type++){
		efi_provider_instance*instance=efi_provider_call_get(domain,type,EFI_PROVIDER_CALL_HANDLE_DISK);
		if(!instance)continue;
		status=instance->ops->handle_disk(domain,instance->state,handle,id);
		efi_provider_call_put(domain,instance);
	}
	return status;
}

efi_status efi_provider_stubs_create(efi_domain*domain,efi_provider_type type,unsigned methods,uintn_t*address){
	if(type>=EFI_PROVIDER_COUNT||!methods||methods>PAGE_SIZE/EFI_PROVIDER_STUB_SIZE)return EFI_INVALID_PARAMETER;
	if(efi_provider_test_fail_stubs)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_code,1,VM_READ|VM_EXEC,address);
	if(status!=EFI_SUCCESS)return status;
	uint32_t*code=(void*)mm_phys_to_virt(*address);
	for(unsigned i=0;i<methods;i++){
		uint32_t*stub=code+i*EFI_PROVIDER_STUB_SIZE/sizeof(*code);
		stub[0]=0xD2800008U|(EFI_SVC_PROVIDER_METHOD<<5); /* movz x8, service */
		stub[1]=0xD2800009U|(type<<5); /* movz x9, provider */
		stub[2]=0xD280000AU|(i<<5); /* movz x10, method */
		stub[3]=efi_service_trap_instruction(domain);
		stub[4]=0xD65F03C0U; /* ret */
		for(unsigned n=5;n<EFI_PROVIDER_STUB_SIZE/sizeof(*code);n++)stub[n]=0xD503201FU;
	}
	cache_inv_ins(code,PAGE_SIZE);
	return EFI_SUCCESS;
}
