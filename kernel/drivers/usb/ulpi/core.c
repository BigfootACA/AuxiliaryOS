// SPDX-License-Identifier: LGPL-3.0-or-later
/* Generic referenced ULPI transport registration. */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/usb/ulpi.h>
#include<platform.h>

struct ulpi{
	device*controller;
	const ulpi_ops*ops;
	void*context;
	fdt tree;
	int node;
	unsigned refs;
	bool registered;
	ulpi*next;
};

static spinlock ulpi_lock=spinlock_initiator;
static ulpi*interfaces;

static bool ulpi_node_available(fdt tree,int node){
	const char*status;
	int length;
	if(!tree||node<0)return false;
	status=fdt_getprop(tree,node,"status",&length);
	if(!status)return true;
	if(length<=0)return false;
	if(strcmp(status,"okay")==0||strcmp(status,"ok")==0)return true;
	return false;
}

static int ulpi_child_node(fdt tree,int parent){
	int bus,child;
	if(!tree||parent<0)return -1;
	bus=fdt_subnode_offset(tree,parent,"ulpi");
	if(bus<0)return -1;
	fdt_for_each_subnode(child,tree,bus)
		if(ulpi_node_available(tree,child))return child;
	return -1;
}

static ulpi*ulpi_find_controller_locked(device*controller){
	ulpi*it;
	for(it=interfaces;it;it=it->next)
		if(it->registered&&it->controller==controller)return it;
	return NULL;
}

static ulpi*ulpi_find_consumer_locked(device*consumer){
	ulpi*it;
	fdt tree;
	int node;
	device*ancestor;
	if(!consumer)return NULL;
	tree=of_node_get_fdt(&consumer->of);
	node=consumer->of.node;
	for(it=interfaces;it;it=it->next)
		if(it->registered&&it->tree==tree&&it->node==node)return it;
	for(ancestor=consumer;ancestor;ancestor=ancestor->parent){
		if((it=ulpi_find_controller_locked(ancestor)))return it;
	}
	return NULL;
}

ulpi*ulpi_register_interface(device*controller,const ulpi_ops*ops,void*context){
	ulpi*interface;
	fdt tree;
	int node=-1;
	if(unlikely(!controller||!ops||!ops->read||!ops->write))EPRET(EINVAL);
	interface=zalloc(sizeof(*interface));
	if(unlikely(!interface))EPRET(ENOMEM);
	tree=of_node_get_fdt(&controller->of);
	if(tree)node=ulpi_child_node(tree,controller->of.node);
	interface->controller=controller;
	interface->ops=ops;
	interface->context=context;
	interface->tree=tree;
	interface->node=node;
	spinlock_lock(&ulpi_lock);
	if(ulpi_find_controller_locked(controller)){
		spinlock_unlock(&ulpi_lock);
		free(interface);
		EPRET(EEXIST);
	}
	interface->registered=true;
	interface->next=interfaces;
	interfaces=interface;
	spinlock_unlock(&ulpi_lock);
	return interface;
}

int ulpi_unregister_interface(ulpi*interface){
	ulpi**at;
	if(unlikely(!interface))RET(EINVAL);
	spinlock_lock(&ulpi_lock);
	for(at=&interfaces;*at&&*at!=interface;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&ulpi_lock);
		RET(ENOENT);
	}
	if(interface->refs){
		spinlock_unlock(&ulpi_lock);
		RET(EBUSY);
	}
	*at=interface->next;
	interface->next=NULL;
	interface->registered=false;
	spinlock_unlock(&ulpi_lock);
	free(interface);
	return 0;
}

ulpi*ulpi_get_by_controller(device*controller){
	ulpi*interface;
	if(unlikely(!controller))EPRET(EINVAL);
	spinlock_lock(&ulpi_lock);
	interface=ulpi_find_controller_locked(controller);
	if(interface)interface->refs++;
	spinlock_unlock(&ulpi_lock);
	if(!interface)EPRET(ENODEV);
	return interface;
}

ulpi*ulpi_get(device*consumer){
	ulpi*interface;
	if(unlikely(!consumer))EPRET(EINVAL);
	spinlock_lock(&ulpi_lock);
	interface=ulpi_find_consumer_locked(consumer);
	if(interface)interface->refs++;
	spinlock_unlock(&ulpi_lock);
	if(!interface)EPRET(ENODEV);
	return interface;
}

void ulpi_put(ulpi*interface){
	if(!interface)return;
	spinlock_lock(&ulpi_lock);
	if(interface->refs)interface->refs--;
	spinlock_unlock(&ulpi_lock);
}

int ulpi_read(ulpi*interface,uint8_t address){
	if(unlikely(!interface||!interface->registered||!interface->ops))RET(EINVAL);
	return interface->ops->read(interface->context,address);
}

int ulpi_write(ulpi*interface,uint8_t address,uint8_t value){
	if(unlikely(!interface||!interface->registered||!interface->ops))RET(EINVAL);
	return interface->ops->write(interface->context,address,value);
}

unsigned ulpi_refcount(const ulpi*interface){
	return interface?interface->refs:0;
}

fdt ulpi_of_fdt(const ulpi*interface){
	return interface?interface->tree:NULL;
}

int ulpi_of_node(const ulpi*interface){
	return interface?interface->node:-1;
}
