/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"description-private.h"
#include<kernel/mm/memory.h>

acpi_description_builder*acpi_description_create(const acpi_description_context*context){
	if(!context||(unsigned)context->view>ACPI_RESOURCE_VIEW_GUEST||!context->generation||!context->major)EPRET(EINVAL);
	acpi_description_builder*builder=zalloc(sizeof(*builder));
	if(!builder)return NULL;
	builder->entries=kvzalloc(ACPI_OBJECT_LIMIT*sizeof(*builder->entries));
	if(!builder->entries){
		free(builder);
		return NULL;
	}
	mutex_init(&builder->lock,"acpi-description");
	builder->context=*context;
	return builder;
}

/* Counts the payload copies the builders own; a leak keeps the count up. */
static size_t acpi_description_payloads;

size_t acpi_description_payload_count(void){
	return __atomic_load_n(&acpi_description_payloads,__ATOMIC_RELAXED);
}

static const void**payload_of(acpi_object_description*object,size_t*size){
	switch(object->kind){
		case ACPI_OBJECT_AML:*size=object->aml.size;return &object->aml.data;
		case ACPI_OBJECT_TABLE:*size=object->table.size;return &object->table.data;
		default:return NULL;
	}
}

static void release_payload(acpi_object_description*object,bool assigned){
	size_t size;
	const void**payload=assigned?payload_of(object,&size):NULL;
	if(payload){
		free((void*)*payload);
		__atomic_sub_fetch(&acpi_description_payloads,1,__ATOMIC_RELAXED);
	}
}

static void free_payload(acpi_object_entry*entry){
	release_payload(&entry->object,entry->assigned);
}

/* Variable-size objects keep their own copy, freed with the builder. */
static int copy_payload(acpi_object_description*object){
	size_t size;
	const void**payload=payload_of(object,&size);
	if(!payload)return 0;
	void*copy=memdup(*payload,size);
	if(!copy)return ENOMEM;
	*payload=copy;
	__atomic_add_fetch(&acpi_description_payloads,1,__ATOMIC_RELAXED);
	return 0;
}

void acpi_description_destroy(acpi_description_builder*builder){
	if(!builder)return;
	for(unsigned i=0;i<builder->count;i++){
		free_payload(builder->entries[i]);
		free(builder->entries[i]);
	}
	/* A journal that was not committed still owns the replaced payloads. */
	for(unsigned i=0;i<builder->journal_count;i++){
		acpi_description_journal*record=&builder->journal[i];
		if(record->replaced)release_payload(&record->object,record->assigned);
	}
	free(builder->journal);
	kvfree(builder->entries);
	free(builder);
}

/* Every entry point that changes the builder or depends on its state
 * refuses a builder that cannot be undone. */
int acpi_description_check_usable(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	int error=builder->broken?ENOSPC:builder->sealed?EBUSY:0;
	mutex_unlock(&builder->lock);
	return error;
}

int acpi_description_context_get(acpi_description_builder*builder,acpi_description_context*context){
	if(!builder||!context)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	*context=builder->context;
	mutex_unlock(&builder->lock);
	return 0;
}

static int append_locked(acpi_description_builder*builder,const acpi_object_description*object,acpi_object_token*token){
	if(builder->broken)return ENOSPC;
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

/* The journal grows with the number of the replaced objects. */
static bool journal_reserve(acpi_description_builder*builder){
	if(builder->journal_count<builder->journal_capacity)return true;
	unsigned capacity=builder->journal_capacity?builder->journal_capacity*2:8;
	if(capacity>ACPI_OBJECT_LIMIT)capacity=ACPI_OBJECT_LIMIT;
	if(capacity<=builder->journal_capacity)return false;
	acpi_description_journal*journal=realloc(builder->journal,capacity*sizeof(*journal));
	if(!journal)return false;
	builder->journal=journal;
	builder->journal_capacity=capacity;
	return true;
}

/* A replaced object is kept so that a failed description can restore it;
 * every replacement of a running description is kept, not only the objects
 * that existed before the description started. */
static bool journal_object(acpi_description_builder*builder,acpi_object_token token,bool replaced){
	if(!journal_reserve(builder))return false;
	{
		acpi_description_journal*record=&builder->journal[builder->journal_count++];
		acpi_object_entry*entry=builder->entries[token-1];
		record->token=token;
		record->object=entry->object;
		record->assigned=entry->assigned;
		record->replaced=replaced;
	}
	return true;
}

int acpi_description_put(acpi_description_builder*builder,acpi_object_token token,const acpi_object_description*object){
	if(!builder||!object||!token)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	int error=builder->broken?ENOSPC:token>builder->count?ENOENT:builder->sealed?EBUSY:0;
	if(!error)error=acpi_description_check_object(builder,token,object);
	acpi_object_description copy=*object;
	if(!error)error=copy_payload(&copy);
	if(!error){
		bool replaced=false;
		if(builder->in_transaction){
			if(!journal_object(builder,token,true)){
				/* The replaced object cannot be restored later on. */
				builder->broken=true;
				error=ENOSPC;
			}else replaced=true;
		}
		if(error)release_payload(&copy,true);
		else{
			acpi_object_entry*entry=builder->entries[token-1];
			if(!replaced)free_payload(entry);
			entry->object=copy;
			entry->assigned=true;
		}
	}
	mutex_unlock(&builder->lock);
	return error;
}

int acpi_description_transaction_begin(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	int error=builder->broken?ENOSPC:builder->in_transaction?EBUSY:0;
	if(!error){
		builder->mark=builder->count;
		builder->journal_count=0;
		builder->in_transaction=true;
	}
	mutex_unlock(&builder->lock);
	return error;
}

/* The committed description keeps the new objects and releases the old ones. */
int acpi_description_transaction_commit(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	int error=builder->broken?ENOSPC:0;
	if(!error){
		for(unsigned i=0;i<builder->journal_count;i++){
			acpi_description_journal*record=&builder->journal[i];
			if(record->replaced)release_payload(&record->object,record->assigned);
		}
		builder->journal_count=0;
	}
	builder->in_transaction=false;
	mutex_unlock(&builder->lock);
	return error;
}

/* The objects a failed description added leave the builder again. */
int acpi_description_transaction_rollback(acpi_description_builder*builder){
	if(!builder)return EINVAL;
	mutex_lock_uninterruptible(&builder->lock);
	int error=0;
	if(builder->broken){
		/* The description cannot be undone; the builder keeps the objects
		 * it still owns and cannot be used any more. */
		error=ENOSPC;
	}else if(!builder->in_transaction)error=EINVAL;
	else{
		for(unsigned i=builder->journal_count;i-->0;){
			acpi_description_journal*record=&builder->journal[i];
			acpi_object_entry*entry=builder->entries[record->token-1];
			/* A replaced object owns a new payload that has to go;
			 * a mutation keeps the payload of the entry. */
			if(record->replaced)free_payload(entry);
			entry->object=record->object;
			entry->assigned=record->assigned;
		}
		for(unsigned i=builder->count;i-->builder->mark;){
			free_payload(builder->entries[i]);
			free(builder->entries[i]);
			builder->entries[i]=NULL;
		}
		builder->count=builder->mark;
		builder->journal_count=0;
	}
	builder->in_transaction=false;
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
	int error=builder->broken?ENOSPC:builder->sealed?EALREADY:acpi_description_check_links(builder);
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
	int error=builder->broken?ENOSPC:builder->sealed?EBUSY:0;
	for(unsigned i=0;!error&&i<builder->count;i++){
		acpi_object_entry*entry=builder->entries[i];
		if(!entry->assigned||entry->object.kind!=ACPI_OBJECT_PCI_ROOT)continue;
		acpi_object_description*candidate=&entry->object;
		if(candidate->pci_root.segment!=root->pci_root.segment||
			candidate->pci_root.first_bus!=root->pci_root.first_bus||
			candidate->pci_root.last_bus!=root->pci_root.last_bus||
			candidate->pci_root.ecam!=root->pci_root.ecam)continue;
		/* The mutation belongs to the transaction that is running. */
		if(builder->in_transaction&&!journal_object(builder,i+1,false)){
			builder->broken=true;
			error=ENOSPC;
			break;
		}
		candidate->pci_root.described=true;
		*adopted=true;
		break;
	}
	mutex_unlock(&builder->lock);
	return error;
}
