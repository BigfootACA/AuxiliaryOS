/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"

acpi_description_builder*acpi_description_create(const acpi_description_context*context){
	if(!context||(unsigned)context->view>ACPI_RESOURCE_VIEW_GUEST||!context->generation||!context->major)EPRET(EINVAL);
	acpi_description_builder*builder=zalloc(sizeof(*builder));
	if(!builder)return NULL;
	builder->entries=zalloc(ACPI_OBJECT_LIMIT*sizeof(*builder->entries));
	if(!builder->entries){
		free(builder);
		return NULL;
	}
	mutex_init(&builder->lock,"acpi-description");
	builder->context=*context;
	return builder;
}

void acpi_description_destroy(acpi_description_builder*builder){
	if(!builder)return;
	for(unsigned i=0;i<builder->count;i++)free(builder->entries[i]);
	free(builder->entries);
	free(builder);
}

int acpi_description_context_get(acpi_description_builder*builder,acpi_description_context*context){
	if(!builder||!context)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	*context=builder->context;
	mutex_unlock(&builder->lock);
	return 0;
}

static int append_locked(acpi_description_builder*builder,const acpi_object_description*object,acpi_object_token*token){
	if(builder->sealed)return EBUSY;
	if(builder->count==ACPI_OBJECT_LIMIT)return E2BIG;
	int error;
	if(object&&(error=acpi_description_check_object(builder,ACPI_OBJECT_TOKEN_NONE,object)))return error;
	acpi_object_entry*entry=zalloc(sizeof(*entry));
	if(!entry)return ENOMEM;
	if(object){
		entry->object=*object;
		entry->assigned=true;
	}
	builder->entries[builder->count++]=entry;
	*token=builder->count;
	return 0;
}

int acpi_description_reserve(acpi_description_builder*builder,acpi_object_token*token){
	if(!builder||!token)return EINVAL;
	*token=ACPI_OBJECT_TOKEN_NONE;
	mutex_lock_uninterruptible(&builder->lock);
	int error=append_locked(builder,NULL,token);
	mutex_unlock(&builder->lock);
	return error;
}

int acpi_description_add(acpi_description_builder*builder,const acpi_object_description*object,acpi_object_token*token){
	if(!builder||!object||!token)return EINVAL;
	*token=ACPI_OBJECT_TOKEN_NONE;
	mutex_lock_uninterruptible(&builder->lock);
	int error=append_locked(builder,object,token);
	mutex_unlock(&builder->lock);
	return error;
}

int acpi_description_put(acpi_description_builder*builder,acpi_object_token token,const acpi_object_description*object){
	if(!builder||!object||!token)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	int error=token>builder->count?ENOENT:builder->sealed?EBUSY:0;
	if(!error)error=acpi_description_check_object(builder,token,object);
	if(!error){
		builder->entries[token-1]->object=*object;
		builder->entries[token-1]->assigned=true;
	}
	mutex_unlock(&builder->lock);
	return error;
}

int acpi_description_find(acpi_description_builder*builder,acpi_object_kind kind,uint32_t uid,acpi_object_token*token){
	if(!builder||!token||(unsigned)kind>=ACPI_OBJECT_KIND_COUNT)return EINVAL;
	*token=ACPI_OBJECT_TOKEN_NONE;
	int error=ENOENT;
	mutex_lock_uninterruptible(&builder->lock);
	for(unsigned i=0;i<builder->count;i++){
		const acpi_object_entry*entry=builder->entries[i];
		if(entry->assigned&&entry->object.kind==kind&&entry->object.uid==uid){
			*token=i+1;
			error=0;
			break;
		}
	}
	mutex_unlock(&builder->lock);
	return error;
}

int acpi_description_get(acpi_description_builder*builder,acpi_object_token token,acpi_object_description*object){
	if(!builder||!object||!token)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	int error=token>builder->count||!builder->entries[token-1]->assigned?ENOENT:0;
	if(!error)*object=builder->entries[token-1]->object;
	mutex_unlock(&builder->lock);
	return error;
}

size_t acpi_description_count(acpi_description_builder*builder){
	if(!builder)return 0;
	mutex_lock_uninterruptible(&builder->lock);
	size_t count=builder->count;
	mutex_unlock(&builder->lock);
	return count;
}

int acpi_description_seal(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	int error=builder->sealed?EALREADY:acpi_description_check_links(builder);
	if(!error)builder->sealed=true;
	mutex_unlock(&builder->lock);
	return error;
}
