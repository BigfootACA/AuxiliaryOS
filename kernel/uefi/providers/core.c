/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"provider-private.h"
#include"../execution/execution-private.h"
#include<kernel/fs/mount-generation.h>

typedef struct efi_provider_instance{
	list node;
	const efi_provider_ops*ops;
	void*state;
}efi_provider_instance;

static efi_provider_instance*find_provider(efi_domain*domain,efi_provider_type type){
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(instance->ops->type==type)return instance;
	}
	return NULL;
}

static void mounts_changed(void){
	efi_domain*domains[4];
	uint64_t cursor=0,next=0;
	do{
		size_t count=efi_domain_list_get(domains,ARRAY_SIZE(domains),cursor,&next);
		for(size_t i=0;i<count;i++){
			mutex_lock_uninterruptible(&domains[i]->lock);
			bool enabled=domains[i]->tables&&domains[i]->state==EFI_DOMAIN_LIVE;
			mutex_unlock(&domains[i]->lock);
			if(enabled){
				(void)efi_providers_refresh(domains[i]);
				(void)efi_dispatcher_ensure(domains[i]);
			}
			efi_domain_unref(domains[i]);
		}
		cursor=next;
	}while(cursor);
}

REGISTER_MOUNT_OBSERVER(mounts_changed);

void*efi_provider_state(efi_domain*domain,efi_provider_type type){
	efi_provider_instance*instance=find_provider(domain,type);
	return instance?instance->state:NULL;
}

int efi_providers_refresh(efi_domain*domain){
	int r=0;
	if(!domain)return EINVAL;
	mutex_lock_uninterruptible(&domain->provider_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		r=ECANCELED;
		goto done;
	}
	FOREACH_INITDATA(INITDATA_EFI_PROVIDER,item){
		const efi_provider_ops*ops=item.data->value;
		efi_provider_instance*instance=find_provider(domain,ops->type);
		if(!instance){
			if(!(instance=zalloc(sizeof(*instance)))){
				r=ENOMEM;
				break;
			}
			instance->ops=ops;
			if((r=ops->create(domain,&instance->state))){
				free(instance);
				break;
			}
			list_obj_add(&domain->providers,&instance->node);
		}
		if(ops->refresh&&(r=ops->refresh(domain,instance->state)))break;
	}
done:
	mutex_unlock(&domain->provider_lock);
	return r;
}

efi_status efi_provider_invoke(efi_domain*domain,uint64_t type,uint64_t method,const uint64_t*args){
	efi_status status=EFI_UNSUPPORTED;
	if(!domain||!args||type>=EFI_PROVIDER_COUNT||method>UINT_MAX)return status;
	mutex_lock_uninterruptible(&domain->provider_lock);
	efi_provider_instance*instance=find_provider(domain,(efi_provider_type)type);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else if(instance&&instance->ops->invoke)status=instance->ops->invoke(domain,instance->state,(unsigned)method,args);
	mutex_unlock(&domain->provider_lock);
	return status;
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
	mutex_lock_uninterruptible(&domain->provider_lock);
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(!instance->ops->image_source)continue;
		status=instance->ops->image_source(domain,instance->state,path,size,read,data,length,device,matched);
		if(status!=EFI_NOT_FOUND)break;
	}
	mutex_unlock(&domain->provider_lock);
	return status;
}

efi_status efi_provider_file_path(efi_domain*domain,struct file*f,void**path,size_t*size,uintn_t*device,size_t*matched){
	efi_status status=EFI_NOT_FOUND;
	mutex_lock_uninterruptible(&domain->provider_lock);
	for(list*l=list_first(domain->providers);l;l=list_next(l)){
		container_val(instance,l,efi_provider_instance,node);
		if(!instance->ops->file_path)continue;
		status=instance->ops->file_path(domain,instance->state,f,path,size,device,matched);
		if(status!=EFI_NOT_FOUND)break;
	}
	mutex_unlock(&domain->provider_lock);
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
