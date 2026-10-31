/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/of-tree.h>
#include"bus-private.h"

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
	fdt tree=of_node_get_fdt(node);
	if(!tree)return NULL;
	for(int off=node->node;off>=0;off=of_parent_offset(tree,off))
		for(device*p=devices;p;p=p->link_next)
			if(of_node_get_fdt(&p->of)==tree&&p->of.node==off)return p;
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
	if(dev->link_probing||dev->link_removing)check.busy=true;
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
