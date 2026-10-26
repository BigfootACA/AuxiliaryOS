/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/mfd.h>
#include<kernel/core/spinlock.h>
#include"bus-private.h"

typedef struct mfd_device mfd_device;
struct mfd_device{
	device*parent;
	device*child;
	mfd_device*next;
};

typedef struct mfd_operation{
	device*parent;
	struct mfd_operation*next;
}mfd_operation;

static mfd_device*mfd_devices;
static mfd_operation*mfd_operations;
static spinlock mfd_lock=spinlock_initiator;

static bool mfd_begin(mfd_operation*operation,device*parent,bool adding){
	bool busy;
	spinlock_lock(&mfd_lock);
	busy=adding&&parent->mfd_closing;
	for(mfd_operation*at=mfd_operations;at;at=at->next)if(at->parent==parent){busy=true;break;}
	if(!busy){
		operation->parent=parent;
		operation->next=mfd_operations;
		mfd_operations=operation;
	}
	spinlock_unlock(&mfd_lock);
	return !busy;
}

static void mfd_end(mfd_operation*operation){
	spinlock_lock(&mfd_lock);
	for(mfd_operation**at=&mfd_operations;*at;at=&(*at)->next)if(*at==operation){
		*at=operation->next;
		break;
	}
	spinlock_unlock(&mfd_lock);
}

static bool mfd_node_matches(fdt tree,int node,const mfd_cell*cell){
	const char*name;
	const char*unit;
	int length;
	if(cell->of_compatible&&fdt_node_check_compatible(tree,node,cell->of_compatible)==0)return true;
	if(!cell->of_name)return false;
	if(!(name=fdt_get_name(tree,node,&length)))return false;
	if((unit=memchr(name,'@',(size_t)length)))length=(int)(unit-name);
	return strlen(cell->of_name)==(size_t)length&&!memcmp(name,cell->of_name,(size_t)length);
}

static of_match*mfd_find_match(const driver*drv,fdt tree,int node){
	of_match*match;
	if(!drv->of)return NULL;
	for(match=drv->of;match->compatible;match++)
		if(fdt_stringlist_search(tree,node,"compatible",match->compatible)>=0)return match;
	return NULL;
}

static void mfd_store(mfd_device*entry){
	spinlock_lock(&mfd_lock);
	entry->next=mfd_devices;
	mfd_devices=entry;
	spinlock_unlock(&mfd_lock);
}

static int mfd_unregister(mfd_device*entry){
	device*child=entry->child;
	int r;
	if((r=device_unregister(child))!=0)return r;
	device_mem_free_all(child);
	free(child->data);
	free(child);
	free(entry);
	return 0;
}

static int mfd_add_node(device*parent,fdt tree,int node,const char*driver_id,mfd_device**created){
	const driver*drv;
	mfd_device*entry;
	device*child;
	of_node of;
	int r;
	bool owned=false;
	spinlock_lock(&mfd_lock);
	for(entry=mfd_devices;entry;entry=entry->next)
		if(entry->parent==parent&&entry->child->of.node==node){owned=true;break;}
	spinlock_unlock(&mfd_lock);
	if(owned)return 0;
	if(device_find_by_node(tree,node))return 0;
	if(!(drv=driver_find_by_id(driver_id)))return ENOENT;
	if(!(entry=zalloc(sizeof(*entry))))return ENOMEM;
	if(!(child=device_create_by_driver(drv))){
		free(entry);
		return errno?:ENOMEM;
	}
	of=(of_node){
		.match=mfd_find_match(drv,tree,node),
		.fdt=parent->of.fdt,
		.node=node,
	};
	if((r=device_fill_of_node_with_parent(child,&of,parent->of.node))!=0)goto fail;
	if((r=device_register(parent,child))!=0)goto fail;
	entry->parent=parent;
	entry->child=child;
	entry->next=*created;
	*created=entry;
	return 0;
fail:
	device_mem_free_all(child);
	free(child->data);
	free(child);
	free(entry);
	return r;
}

static int mfd_unwind(mfd_device*created,int error){
	mfd_device*entry;
	int r;
	while(created){
		entry=created;
		created=entry->next;
		entry->next=NULL;
		if((r=mfd_unregister(entry))!=0){
			mfd_store(entry);
			if(!error)error=r;
		}
	}
	return error;
}

int mfd_add_devices(device*parent,const mfd_cell*cells,int count){
	mfd_device*created=NULL;
	mfd_operation operation;
	fdt tree;
	int child,r=0;
	if(!parent||count<0||(count&&!cells)||!(tree=of_node_get_fdt(&parent->of)))return EINVAL;
	if(!device_bus_get(parent))return ENODEV;
	if(!mfd_begin(&operation,parent,true)){device_bus_put(parent);return EBUSY;}
	for(int i=0;i<count;i++){
		if(!cells[i].driver_id||!*cells[i].driver_id||(!cells[i].of_compatible&&!cells[i].of_name)){
			r=EINVAL;
			goto fail;
		}
	}
	fdt_for_each_subnode(child,tree,parent->of.node){
		if(!fdt_is_enabled(tree,child))continue;
		for(int i=0;i<count;i++){
			if(!mfd_node_matches(tree,child,&cells[i]))continue;
			if((r=mfd_add_node(parent,tree,child,cells[i].driver_id,&created))!=0)goto fail;
			break;
		}
	}
	while(created){
		mfd_device*entry=created;
		created=entry->next;
		mfd_store(entry);
	}
	mfd_end(&operation);
	device_bus_put(parent);
	return 0;
fail:
	r=mfd_unwind(created,r);
	mfd_end(&operation);
	device_bus_put(parent);
	return r;
}

int mfd_remove_begin(device*parent){
	bool busy;
	spinlock_lock(&mfd_lock);
	busy=parent->mfd_closing;
	for(mfd_operation*at=mfd_operations;at;at=at->next)if(at->parent==parent){busy=true;break;}
	if(!busy)parent->mfd_closing=true;
	spinlock_unlock(&mfd_lock);
	return busy?EBUSY:0;
}

void mfd_remove_end(device*parent){
	spinlock_lock(&mfd_lock);
	parent->mfd_closing=false;
	spinlock_unlock(&mfd_lock);
}

int mfd_remove_devices(device*parent){
	mfd_device**at,*entry;
	mfd_operation operation;
	int r;
	if(!parent)return EINVAL;
	if(!mfd_begin(&operation,parent,false))return EBUSY;
	for(;;){
		spinlock_lock(&mfd_lock);
		for(at=&mfd_devices;*at&&(*at)->parent!=parent;at=&(*at)->next);
		entry=*at;
		if(entry)*at=entry->next;
		spinlock_unlock(&mfd_lock);
		if(!entry){r=0;break;}
		entry->next=NULL;
		if((r=mfd_unregister(entry))!=0){
			mfd_store(entry);
			break;
		}
	}
	mfd_end(&operation);
	return r;
}
