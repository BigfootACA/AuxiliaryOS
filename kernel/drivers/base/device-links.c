/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/kernel.h>
#include"bus-private.h"
#include"pm-private.h"

static spinlock links_lock=spinlock_initiator;
static device*devices;
static unsigned blocked_suppliers;

static void block_supplier(device*dev,bool blocked){
	if(dev->link_blocked==blocked)return;
	if(dev->link_listed){
		if(blocked)blocked_suppliers++;
		else blocked_suppliers--;
	}
	dev->link_blocked=blocked;
}

void device_links_add(device*dev){
	spinlock_lock(&links_lock);
	dev->link_owned=dev->status==DEVICE_STARTED||dev->remove_pending;
	dev->link_listed=true;
	if(dev->link_blocked)blocked_suppliers++;
	dev->link_next=devices;
	devices=dev;
	spinlock_unlock(&links_lock);
	if(dev->status==DEVICE_STARTED)device_sync_state_changed(dev);
}

void device_links_del(device*dev){
	spinlock_lock(&links_lock);
	for(device**p=&devices;*p;p=&(*p)->link_next)if(*p==dev){
		block_supplier(dev,false);
		dev->link_listed=false;
		*p=dev->link_next;
		dev->link_next=NULL;
		break;
	}
	spinlock_unlock(&links_lock);
}

static device*resolve(of_node*node,void*data){
	(void)data;
	if(!of_node_is_valid(node))return NULL;
	of_node current=*node;
	do{
		for(device*p=devices;p;p=p->link_next)
			if(of_node_equal(&p->of,&current))return p;
	}while(!of_get_parent(&current,&current));
	return NULL;
}

typedef struct dependency_check{
	device*target;
	of_node*blocked;
	bool busy;
}dependency_check;

static void check_supplier(device*consumer,device*supplier,of_node*node,const char*property,void*data){
	dependency_check*check=data;
	(void)consumer;(void)property;
	if(supplier&&(supplier->link_blocked||supplier->link_removing)){
		*check->blocked=*node;
		check->busy=true;
	}
}

int device_links_probe_begin(device*dev,of_node*blocked){
	int r=0;
	spinlock_lock(&links_lock);
	if(dev->link_probing||dev->link_removing)r=EBUSY;
	else if(dev->link_owned)r=dev->status==DEVICE_STARTED?EALREADY:EBUSY;
	else{
		/* Reserve before checking suppliers; teardown uses this same lock. */
		dev->link_probing=dev->link_owned=true;
		dependency_check check={.blocked=blocked};
		if(dev->parent&&(dev->parent->link_blocked||dev->parent->link_removing)){
			*blocked=dev->parent->of;
			check.busy=true;
		}
		/* With no teardown gate, the ownership reservation alone suffices. */
		if(blocked_suppliers)device_for_each_supplier(dev,resolve,NULL,check_supplier,&check);
		if(check.busy)r=EPROBE_DEFER;
	}
	spinlock_unlock(&links_lock);
	return r;
}

void device_links_probe_end(device*dev){
	spinlock_lock(&links_lock);
	dev->link_probing=false;
	dev->link_owned=dev->status==DEVICE_STARTED||dev->remove_pending;
	if(dev->status==DEVICE_STARTED)block_supplier(dev,false);
	spinlock_unlock(&links_lock);
}

static void check_consumer(device*consumer,device*supplier,of_node*node,const char*property,void*data){
	dependency_check*check=data;
	(void)consumer;(void)node;(void)property;
	if(supplier==check->target)check->busy=true;
}

int device_links_remove_begin(device*dev){
	int r=0;
	spinlock_lock(&links_lock);
	dependency_check check={.target=dev};
	if(dev->link_probing||dev->link_removing||dev->link_suspended)check.busy=true;
	for(device*p=devices;p&&!check.busy;p=p->link_next){
		if(p==dev||!p->link_owned)continue;
		if(p->parent==dev)check.busy=true;
		device_for_each_supplier(p,resolve,NULL,check_consumer,&check);
	}
	if(check.busy)r=EBUSY;
	else{
		dev->link_removing=true;
		block_supplier(dev,true);
	}
	spinlock_unlock(&links_lock);
	return r;
}

void device_links_remove_end(device*dev){
	spinlock_lock(&links_lock);
	dev->link_owned=dev->status==DEVICE_STARTED||dev->remove_pending;
	block_supplier(dev,dev->status!=DEVICE_STARTED);
	dev->link_removing=false;
	spinlock_unlock(&links_lock);
	device_sync_state_changed(dev);
}

void device_links_pm_suspend(device*dev){
	spinlock_lock(&links_lock);
	dev->link_suspended=true;
	block_supplier(dev,true);
	spinlock_unlock(&links_lock);
}

void device_links_pm_resume(device*dev){
	spinlock_lock(&links_lock);
	/* Only a started device is suspended, and probe end had unblocked it. */
	bool marked=dev->link_suspended&&dev->link_blocked;
	block_supplier(dev,false);
	dev->link_suspended=false;
	spinlock_unlock(&links_lock);
	WARN_ON(!marked);
}

bool device_links_pm_suspended(device*dev){
	spinlock_lock(&links_lock);
	bool suspended=dev->link_suspended;
	spinlock_unlock(&links_lock);
	return suspended;
}
