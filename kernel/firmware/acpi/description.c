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

static const void**payload_of(acpi_object_description*object,size_t*size){
	switch(object->kind){
		case ACPI_OBJECT_AML:*size=object->aml.size;return &object->aml.data;
		case ACPI_OBJECT_TABLE:*size=object->table.size;return &object->table.data;
		default:return NULL;
	}
}

static void free_payload(acpi_object_entry*entry){
	size_t size;
	const void**payload=entry->assigned?payload_of(&entry->object,&size):NULL;
	if(payload)free((void*)*payload);
}

/* Variable-size objects keep their own copy, freed with the builder. */
static int copy_payload(acpi_object_description*object){
	size_t size;
	const void**payload=payload_of(object,&size);
	if(!payload)return 0;
	void*copy=memdup(*payload,size);
	if(!copy)return ENOMEM;
	*payload=copy;
	return 0;
}

void acpi_description_destroy(acpi_description_builder*builder){
	if(!builder)return;
	for(unsigned i=0;i<builder->count;i++){
		free_payload(builder->entries[i]);
		free(builder->entries[i]);
	}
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
		if((error=copy_payload(&entry->object))){
			free(entry);
			return error;
		}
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
	acpi_object_description copy=*object;
	if(!error)error=copy_payload(&copy);
	if(!error){
		free_payload(builder->entries[token-1]);
		builder->entries[token-1]->object=copy;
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

int acpi_description_adopt_pci_root(
	acpi_description_builder*builder,const acpi_object_description*root,bool*adopted
){
	if(!builder||!root||!adopted||root->kind!=ACPI_OBJECT_PCI_ROOT)return EINVAL;
	*adopted=false;
	mutex_lock_uninterruptible(&builder->lock);
	int error=builder->sealed?EBUSY:0;
	for(unsigned i=0;!error&&i<builder->count;i++){
		acpi_object_entry*entry=builder->entries[i];
		if(!entry->assigned||entry->object.kind!=ACPI_OBJECT_PCI_ROOT)continue;
		acpi_object_description*candidate=&entry->object;
		if(candidate->pci_root.segment!=root->pci_root.segment||
			candidate->pci_root.first_bus!=root->pci_root.first_bus||
			candidate->pci_root.last_bus!=root->pci_root.last_bus||
			candidate->pci_root.ecam!=root->pci_root.ecam)continue;
		candidate->pci_root.described=true;
		*adopted=true;
		break;
	}
	mutex_unlock(&builder->lock);
	return error;
}
