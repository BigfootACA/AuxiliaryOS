/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"provider-private.h"
#include"../execution/execution-private.h"
#include<kernel/fs/mount-generation.h>
#include<kernel/storage/block-registry.h>

typedef struct efi_provider_instance{
	list node;
	const efi_provider_ops*ops;
	void*state;
	mutex call_lock;
	size_t calls;
	bool dirty;
}efi_provider_instance;

typedef enum efi_provider_prepare_state{
	EFI_PROVIDER_UNPREPARED,
	EFI_PROVIDER_PREPARING,
	EFI_PROVIDER_PREPARED,
}efi_provider_prepare_state;

typedef enum efi_provider_callback{
	EFI_PROVIDER_CALL_INVOKE,
	EFI_PROVIDER_CALL_IMAGE_SOURCE,
	EFI_PROVIDER_CALL_FILE_PATH,
	EFI_PROVIDER_CALL_DEVICE,
}efi_provider_callback;

static int refresh_kind(efi_domain*domain,efi_provider_refresh_kind kind);

static efi_provider_instance*find_provider(efi_domain*domain,efi_provider_type type){
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(instance->ops->type==type)return instance;
	}
	return NULL;
}

static void inventory_changed(void){
	efi_domain*domains[4];
	uint64_t cursor=0,next=0;
	do{
		size_t count=efi_domain_list_get(domains,ARRAY_SIZE(domains),cursor,&next);
		for(size_t i=0;i<count;i++){
			mutex_lock_uninterruptible(&domains[i]->lock);
			bool enabled=domains[i]->tables&&domains[i]->state==EFI_DOMAIN_LIVE;
			mutex_unlock(&domains[i]->lock);
			if(enabled){
				(void)refresh_kind(domains[i],EFI_PROVIDER_REFRESH_METADATA);
				(void)efi_dispatcher_ensure(domains[i]);
			}
			efi_domain_unref(domains[i]);
		}
		cursor=next;
	}while(cursor);
}

static void blocks_changed(uint64_t generation){
	(void)generation;
	inventory_changed();
}

REGISTER_MOUNT_OBSERVER(inventory_changed);
REGISTER_BLOCK_OBSERVER(efi_providers,blocks_changed);

void*efi_provider_state(efi_domain*domain,efi_provider_type type){
	efi_provider_instance*instance=find_provider(domain,type);
	return instance?instance->state:NULL;
}

static int prepare_provider(
	efi_domain*domain,const efi_provider_ops*const*providers,efi_provider_prepare_state*states,
	efi_provider_type type,efi_provider_refresh_kind kind
){
	const efi_provider_ops*ops=providers[type];
	if(states[type]==EFI_PROVIDER_PREPARED)return 0;
	if(states[type]==EFI_PROVIDER_PREPARING)return ELOOP;
	if(!ops)return ENODEV;
	states[type]=EFI_PROVIDER_PREPARING;
	bool pending=false;
	for(efi_provider_type dependency=0;dependency<EFI_PROVIDER_COUNT;dependency++){
		if(!(ops->dependencies&(1U<<dependency)))continue;
		int r=prepare_provider(domain,providers,states,dependency,kind);
		if(r)return r;
		efi_provider_instance*instance=find_provider(domain,dependency);
		if(instance->calls||instance->dirty)pending=true;
	}
	efi_provider_instance*instance=find_provider(domain,type);
	if(!instance){
		if(!(instance=zalloc(sizeof(*instance))))return ENOMEM;
		instance->ops=ops;
		mutex_init(&instance->call_lock,"efi-provider-call");
		int r=ops->create(domain,&instance->state);
		if(r){
			free(instance);
			return r;
		}
		list_obj_add(&domain->providers,&instance->node);
	}
	if(instance->calls||pending)instance->dirty=true;
	else if(ops->refresh){
		instance->dirty=false;
		instance->calls++;
		mutex_lock_uninterruptible(&domain->lock);
		domain->provider_calls++;
		mutex_unlock(&domain->lock);
		mutex_unlock(&domain->provider_lock);
		mutex_lock_uninterruptible(&instance->call_lock);
		int r=ops->refresh(domain,instance->state,kind);
		mutex_unlock(&instance->call_lock);
		mutex_lock_uninterruptible(&domain->provider_lock);
		instance->calls--;
		mutex_lock_uninterruptible(&domain->lock);
		domain->provider_calls--;
		mutex_unlock(&domain->lock);
		if(r){
			instance->dirty=true;
			return r;
		}
	}
	states[type]=EFI_PROVIDER_PREPARED;
	return 0;
}

static int refresh_kind(efi_domain*domain,efi_provider_refresh_kind kind){
	const efi_provider_ops*providers[EFI_PROVIDER_COUNT]={0};
	efi_provider_prepare_state states[EFI_PROVIDER_COUNT]={0};
	int r=0;
	if(!domain)return EINVAL;
	efi_domain_ref(domain);
	mutex_lock_uninterruptible(&domain->provider_lock);
	if(!efi_event_live(domain))r=ECANCELED;
	else{
		FOREACH_INITDATA(INITDATA_EFI_PROVIDER,item){
			const efi_provider_ops*ops=item.data->value;
			if(!ops||ops->type>=EFI_PROVIDER_COUNT||providers[ops->type]){
				r=EINVAL;
				break;
			}
			providers[ops->type]=ops;
		}
		for(efi_provider_type type=0;!r&&type<EFI_PROVIDER_COUNT;type++)if(providers[type])
			r=prepare_provider(domain,providers,states,type,kind);
	}
	mutex_unlock(&domain->provider_lock);
	efi_domain_unref(domain);
	return r;
}

int efi_providers_refresh(efi_domain*domain){
	return refresh_kind(domain,EFI_PROVIDER_REFRESH_DISCOVER);
}

static efi_provider_instance*provider_call_get(efi_domain*domain,efi_provider_type type,efi_provider_callback callback){
	efi_provider_instance*instance;
	mutex_lock_uninterruptible(&domain->provider_lock);
	instance=find_provider(domain,type);
	bool supported=false;
	if(instance)switch(callback){
		case EFI_PROVIDER_CALL_INVOKE:supported=instance->ops->invoke!=NULL;break;
		case EFI_PROVIDER_CALL_IMAGE_SOURCE:supported=instance->ops->image_source!=NULL;break;
		case EFI_PROVIDER_CALL_FILE_PATH:supported=instance->ops->file_path!=NULL;break;
		case EFI_PROVIDER_CALL_DEVICE:supported=instance->ops->device!=NULL;break;
	}
	mutex_lock_uninterruptible(&domain->lock);
	if(instance&&supported&&efi_event_live(domain)){
		domain->provider_calls++;
		instance->calls++;
		efi_domain_ref(domain);
	}else instance=NULL;
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	if(instance)mutex_lock_uninterruptible(&instance->call_lock);
	return instance;
}

static void provider_call_put(efi_domain*domain,efi_provider_instance*instance){
	mutex_unlock(&instance->call_lock);
	mutex_lock_uninterruptible(&domain->provider_lock);
	bool refresh=instance->dirty;
	instance->calls--;
	mutex_lock_uninterruptible(&domain->lock);
	domain->provider_calls--;
	mutex_unlock(&domain->lock);
	mutex_unlock(&domain->provider_lock);
	if(refresh&&efi_event_live(domain))(void)efi_providers_refresh(domain);
	efi_domain_unref(domain);
}

efi_status efi_provider_invoke(efi_domain*domain,uint64_t type,uint64_t method,const uint64_t*args){
	efi_status status=EFI_UNSUPPORTED;
	if(!domain||!args||type>=EFI_PROVIDER_COUNT||method>UINT_MAX)return status;
	efi_provider_instance*instance=provider_call_get(domain,(efi_provider_type)type,EFI_PROVIDER_CALL_INVOKE);
	if(!instance)return efi_event_live(domain)?EFI_UNSUPPORTED:EFI_ABORTED;
	if(instance->ops->invoke)status=instance->ops->invoke(domain,instance->state,(unsigned)method,args);
	provider_call_put(domain,instance);
	return status;
}

void efi_providers_quiesce(efi_domain*domain){
	mutex_lock_uninterruptible(&domain->provider_lock);
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(instance->ops->quiesce)instance->ops->quiesce(domain,instance->state);
	}
	mutex_unlock(&domain->provider_lock);
}

void efi_providers_clear(efi_domain*domain){
	if(!domain)return;
	mutex_lock_uninterruptible(&domain->provider_lock);
	while(domain->providers){
		container_val(instance,list_first(domain->providers),efi_provider_instance,node);
		list_obj_strip(&domain->providers,&instance->node);
		instance->ops->destroy(domain,instance->state);
		free(instance);
	}
	mutex_unlock(&domain->provider_lock);
}

efi_status efi_provider_image_source(
	efi_domain*domain,const void*path,size_t size,bool read,void**data,size_t*length,uintn_t*device,size_t*matched
){
	efi_status status=EFI_NOT_FOUND;
	for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT;type++){
		efi_provider_instance*instance=provider_call_get(domain,type,EFI_PROVIDER_CALL_IMAGE_SOURCE);
		if(!instance)continue;
		if(!instance->ops->image_source){
			provider_call_put(domain,instance);
			continue;
		}
		status=instance->ops->image_source(domain,instance->state,path,size,read,data,length,device,matched);
		provider_call_put(domain,instance);
		if(status!=EFI_NOT_FOUND)break;
	}
	return status;
}

efi_status efi_provider_file_path(efi_domain*domain,struct file*f,void**path,size_t*size,uintn_t*device,size_t*matched){
	efi_status status=EFI_NOT_FOUND;
	for(efi_provider_type type=0;type<EFI_PROVIDER_COUNT;type++){
		efi_provider_instance*instance=provider_call_get(domain,type,EFI_PROVIDER_CALL_FILE_PATH);
		if(!instance)continue;
		if(!instance->ops->file_path){
			provider_call_put(domain,instance);
			continue;
		}
		status=instance->ops->file_path(domain,instance->state,f,path,size,device,matched);
		provider_call_put(domain,instance);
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
		efi_provider_instance*instance=provider_call_get(domain,type,EFI_PROVIDER_CALL_DEVICE);
		if(!instance)continue;
		if(instance->ops->device)status=instance->ops->device(domain,instance->state,kind,id,handle,path,size);
		provider_call_put(domain,instance);
		if(status!=EFI_NOT_FOUND)break;
	}
	return status;
}

efi_status efi_provider_stubs_create(efi_domain*domain,efi_provider_type type,unsigned methods,uintn_t*address){
	if(type>=EFI_PROVIDER_COUNT||!methods||methods>PAGE_SIZE/EFI_PROVIDER_STUB_SIZE)return EFI_INVALID_PARAMETER;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_code,1,VM_READ|VM_EXEC,address);
	if(status!=EFI_SUCCESS)return status;
	uint32_t*code=(void*)mm_phys_to_virt(*address);
	for(unsigned i=0;i<methods;i++){
		uint32_t*stub=code+i*EFI_PROVIDER_STUB_SIZE/sizeof(*code);
		stub[0]=0xD2800008U|(EFI_SVC_PROVIDER_METHOD<<5); /* movz x8, service */
		stub[1]=0xD2800009U|(type<<5); /* movz x9, provider */
		stub[2]=0xD280000AU|(i<<5); /* movz x10, method */
		stub[3]=0xD4000001U|(EFI_SVC_IMMEDIATE<<5);
		stub[4]=0xD65F03C0U; /* ret */
		for(unsigned n=5;n<EFI_PROVIDER_STUB_SIZE/sizeof(*code);n++)stub[n]=0xD503201FU;
	}
	cache_inv_ins(code,PAGE_SIZE);
	return EFI_SUCCESS;
}
