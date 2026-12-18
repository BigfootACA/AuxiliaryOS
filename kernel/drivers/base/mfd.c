/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/driver.h>
#include<kernel/core/mfd.h>
#include<kernel/core/spinlock.h>
#include"bus-private.h"
#include"pm-private.h"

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

#define MFD_DEPTH_MAX 8U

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

static bool mfd_node_matches(of_node*node,const mfd_cell*cell){
	const char*name;
	const char*unit;
	int length;
	if(cell->of_compatible&&of_is_compatible(node,cell->of_compatible))return true;
	if(!cell->of_name)return false;
	if(!(name=of_node_name(node,&length)))return false;
	if((unit=memchr(name,'@',(size_t)length)))length=(int)(unit-name);
	return strlen(cell->of_name)==(size_t)length&&!memcmp(name,cell->of_name,(size_t)length);
}

static of_match*mfd_find_match(const driver*drv,of_node*node){
	of_match*match;
	if(!drv->of)return NULL;
	for(match=drv->of;match->compatible;match++)
		if(of_is_compatible(node,match->compatible))return match;
	return NULL;
}

/* Under mfd_lock: the cell tree above dev changed (a cell added or
 * removed; unregister removes every cell), so a later too-deep refusal of
 * any parent up the chain is news again. */
static void tree_changed_locked(device*dev){
	for(unsigned depth=0;dev&&depth<=MFD_DEPTH_MAX+1;depth++){
		dev->mfd_depth_warned=false;
		device*up=NULL;
		for(mfd_device*entry=mfd_devices;entry;entry=entry->next)
			if(entry->child==dev){up=entry->parent;break;}
		dev=up;
	}
}

static void mfd_store(mfd_device*entry){
	spinlock_lock(&mfd_lock);
	entry->next=mfd_devices;
	mfd_devices=entry;
	tree_changed_locked(entry->parent);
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

static int mfd_add_node(device*parent,of_node*node,const char*driver_id,mfd_device**created){
	const driver*drv;
	mfd_device*entry;
	device*child;
	of_node of;
	int r;
	bool owned=false;
	spinlock_lock(&mfd_lock);
	for(entry=mfd_devices;entry;entry=entry->next)
		if(entry->parent==parent&&of_node_equal(&entry->child->of,node)){owned=true;break;}
	spinlock_unlock(&mfd_lock);
	if(owned)return 0;
	if(device_find_by_of_node(node))return 0;
	if(!(drv=driver_find_by_id(driver_id)))return ENOENT;
	if(!(entry=zalloc(sizeof(*entry))))return ENOMEM;
	if(!(child=device_create_by_driver(drv))){
		free(entry);
		return errno?:ENOMEM;
	}
	of=*node;
	of.match=mfd_find_match(drv,node);
	if((r=device_fill_of_node(child,&of))!=0)goto fail;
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
	of_node child;
	int r=0;
	if(!parent||count<0||(count&&!cells)||!of_node_is_valid(&parent->of))return EINVAL;
	if(!device_bus_get(parent))return ENODEV;
	if(!mfd_begin(&operation,parent,true)){device_bus_put(parent);return EBUSY;}
	for(int i=0;i<count;i++){
		if(!cells[i].driver_id||!*cells[i].driver_id||(!cells[i].of_compatible&&!cells[i].of_name)){
			r=EINVAL;
			goto fail;
		}
	}
	for(int next=of_get_next_child(&parent->of,NULL,&child);!next;next=of_get_next_child(&parent->of,&child,&child)){
		if(!of_is_enabled(&child))continue;
		for(int i=0;i<count;i++){
			if(!mfd_node_matches(&child,&cells[i]))continue;
			if((r=mfd_add_node(parent,&child,cells[i].driver_id,&created))!=0)goto fail;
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

enum{CELLS_RUNNING,CELLS_SUSPENDED,CELLS_TOO_DEEP};

/* A cell may be an MFD parent itself: its unregister would refuse too. */
static int cells_suspended_locked(device*parent,unsigned depth){
	if(depth>MFD_DEPTH_MAX)return CELLS_TOO_DEEP;
	for(mfd_device*entry=mfd_devices;entry;entry=entry->next){
		if(entry->parent!=parent)continue;
		if(device_links_pm_suspended(entry->child))return CELLS_SUSPENDED;
		int r=cells_suspended_locked(entry->child,depth+1);
		if(r!=CELLS_RUNNING)return r;
	}
	return CELLS_RUNNING;
}

#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
static unsigned depth_warnings;

unsigned mfd_test_depth_warnings(void){
	return __atomic_load_n(&depth_warnings,__ATOMIC_ACQUIRE);
}
#endif

bool mfd_cells_suspended(device*parent){
	spinlock_lock(&mfd_lock);
	int r=cells_suspended_locked(parent,0);
	/* Removal of the same tree may be retried; say why only once. */
	bool warn=r==CELLS_TOO_DEEP&&!parent->mfd_depth_warned;
	if(warn)parent->mfd_depth_warned=true;
	spinlock_unlock(&mfd_lock);
	if(warn){
#if defined(CONFIG_SELFTEST)&&CONFIG_SELFTEST
		__atomic_add_fetch(&depth_warnings,1,__ATOMIC_RELEASE);
#endif
		dev_warn(parent,"MFD cells nest deeper than %u levels; refusing removal",MFD_DEPTH_MAX);
	}
	return r!=CELLS_RUNNING;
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
		if(entry){
			*at=entry->next;
			tree_changed_locked(parent);
		}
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
