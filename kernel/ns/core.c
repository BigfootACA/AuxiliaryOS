/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Namespace registry and reference lifetime.
 *
 * Instances are found by their nsfs inode number while they are alive.  A
 * lookup takes the reference under the registry lock, so an object cannot
 * disappear between the check and the caller's use.  Identifiers are never
 * reused within a boot.
 */
#define TAG "ns"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/mount-generation.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/user.h>

static namespace_type*types[NS_INDEX_MAX];
static bool core_ready;
static spinlock core_lock=spinlock_initiator;
static spinlock registry_lock=spinlock_initiator;
static list*registry;
static uint32_t next_inum=1;
static uint64_t next_instance=1;

static void assign_identity(ns_common*ns,namespace_type*type,ns_common*parent,
	ns_common*owner){
	ns->type=type;
	ns->refs=1;
	ns->state=NS_LIVE;
	ns->owner=owner?ns_get(owner):NULL;
	ns->parent=parent?ns_get(parent):NULL;
	ns->generation=1;
	spinlock_init(&ns->lock);
	spinlock_lock(&registry_lock);
	ns->inum=next_inum++;
	ns->instance=next_instance++;
	if(!next_inum||!next_instance){
		/* Wrap is fatal to stable identity; do not hand out colliding ids. */
		next_inum=0,next_instance=0;
	}
	if(ns->inum&&ns->instance)list_obj_add(&registry,&ns->registry);
	spinlock_unlock(&registry_lock);
}

void ns_core_init(void){
	bool ready;
	spinlock_lock(&core_lock);
	ready=core_ready;
	if(!ready)core_ready=true;
	spinlock_unlock(&core_lock);
	if(ready)return;
	FOREACH_INITDATA(INITDATA_NAMESPACE,item){
		namespace_type*type=item.data->value;
		if(!type||type->index>=NS_INDEX_MAX||!type->name||!type->name[0])continue;
		if(types[type->index]){
			log_warn("namespace type %u registered twice",(unsigned)type->index);
			continue;
		}
		types[type->index]=type;
		if(type->initial){
			assign_identity(type->initial,type,NULL,NULL);
			type->initial->refs=INT_MAX;
		}
	}
	/* Every initial non-user namespace is owned by the initial user ns. */
	if(types[NS_USER]&&types[NS_USER]->initial)
		for(uint8_t i=0;i<NS_INDEX_MAX;i++)
			if(i!=NS_USER&&types[i]&&types[i]->initial&&!types[i]->initial->owner)
				types[i]->initial->owner=ns_get(types[NS_USER]->initial);
}

namespace_type*ns_type_by_index(uint8_t index){
	ns_core_init();
	return index<NS_INDEX_MAX?types[index]:NULL;
}

namespace_type*ns_type_by_name(const char*name){
	ns_core_init();
	if(!name)return NULL;
	for(uint8_t i=0;i<NS_INDEX_MAX;i++)
		if(types[i]&&!strcmp(types[i]->name,name))return types[i];
	return NULL;
}

namespace_type*ns_type_by_flag(uint32_t flag){
	ns_core_init();
	for(uint8_t i=0;i<NS_INDEX_MAX;i++)
		if(types[i]&&types[i]->clone_flag==flag)return types[i];
	return NULL;
}

ns_common*ns_initial(uint8_t index){
	namespace_type*type=ns_type_by_index(index);
	return type?type->initial:NULL;
}

ns_common*ns_get(ns_common*ns){
	if(!ns)return NULL;
	if(__atomic_load_n(&ns->refs,__ATOMIC_ACQUIRE)==INT_MAX)return ns;
	__atomic_add_fetch(&ns->refs,1,__ATOMIC_ACQ_REL);
	return ns;
}

/* A zero refcount is terminal; never resurrect a released or unpublished one. */
ns_common*ns_tryget(ns_common*ns){
	int refs;
	if(!ns)return NULL;
	refs=__atomic_load_n(&ns->refs,__ATOMIC_ACQUIRE);
	while(refs>0){
		if(refs==INT_MAX)return ns;
		if(__atomic_compare_exchange_n(&ns->refs,&refs,refs+1,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return ns;
	}
	return NULL;
}

void ns_put(ns_common*ns){
	ns_common*parent,*owner;
	if(!ns||ns->refs==INT_MAX)return;
	if(__atomic_sub_fetch(&ns->refs,1,__ATOMIC_ACQ_REL))return;
	spinlock_lock(&registry_lock);
	if(ns->state==NS_LIVE){
		ns->state=NS_DYING;
		list_obj_strip(&registry,&ns->registry);
	}
	spinlock_unlock(&registry_lock);
	parent=ns->parent;
	owner=ns->owner;
	if(ns->type&&ns->type->ops&&ns->type->ops->release)
		ns->type->ops->release(ns);
	else free(ns);
	ns_put(parent);
	ns_put(owner);
}

ns_common*ns_lookup_inum(uint32_t inum){
	ns_common*found=NULL;
	if(!inum)return NULL;
	ns_core_init();
	spinlock_lock(&registry_lock);
	for(list*l=list_first(registry);l;l=list_next(l)){
		ns_common*ns=container_of(l,ns_common,registry);
		if(ns->state!=NS_LIVE||ns->inum!=inum)continue;
		found=ns_tryget(ns);
		break;
	}
	spinlock_unlock(&registry_lock);
	return found;
}

int ns_create(uint8_t index,ns_common*parent,ns_common*owner,ns_common**out){
	namespace_type*type;
	ns_common*ns=NULL;
	int r;
	if(!out)RET(EINVAL);
	*out=NULL;
	if(!(type=ns_type_by_index(index))||!type->enabled||!type->ops||!type->ops->create)
		RET(EINVAL);
	if((r=type->ops->create(parent,&ns))!=0)return r;
	if(!ns)RET(ENOMEM);
	assign_identity(ns,type,parent,owner);
	if(!ns->inum||!ns->instance){
		if(type->ops->release)type->ops->release(ns);
		else free(ns);
		RET(ENOSPC);
	}
	if(index==NS_MNT)filesystem_mount_notify_change();
	*out=ns;
	return 0;
}

uint32_t ns_inum(const ns_common*ns){
	return ns?ns->inum:0;
}

uint64_t ns_instance(const ns_common*ns){
	return ns?ns->instance:0;
}

const char*ns_state_name(enum ns_state state){
	switch(state){
		case NS_NEW:return "new";
		case NS_LIVE:return "live";
		case NS_DYING:return "dying";
		default:return "unknown";
	}
}
