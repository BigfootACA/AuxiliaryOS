/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* USB role-switch provider registry and OF graph lookup. */

#define TAG "usb-role"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>

#define USB_ROLE_GRAPH_NODES 16U

struct usb_role_switch{
	device*provider;
	fdt tree;
	int node;
	const char*name;
	usb_role_switch_set_fn set;
	usb_role_switch_get_fn get;
	usb_role_switch_orientation_fn get_orientation;
	void*driver_data;
	usb_role role;
	mutex lock;
	usb_role_switch*next;
	unsigned users;
	bool registered;
	bool unregistering;
};

static spinlock usb_role_lock=spinlock_initiator;
static usb_role_switch*usb_role_switches;

static usb_role_switch*usb_role_find_locked(fdt tree,int node){
	for(usb_role_switch*sw=usb_role_switches;sw;sw=sw->next)
		if(sw->tree==tree&&sw->node==node&&sw->registered&&!sw->unregistering)return sw;
	return NULL;
}

static usb_role_switch*usb_role_get_node(const of_node*node){
	usb_role_switch*sw;
	fdt tree;
	errno=0;
	if(unlikely(!node||(tree=of_node_get_fdt((of_node*)node))==NULL))return PSETERR(EINVAL);
	spinlock_lock(&usb_role_lock);
	sw=usb_role_find_locked(tree,node->node);
	if(sw&&sw->users==UINT_MAX){
		sw=NULL;
		errno=EOVERFLOW;
	}else if(sw)sw->users++;
	spinlock_unlock(&usb_role_lock);
	return sw;
}

int usb_role_switch_register(device*provider,const usb_role_switch_desc*desc,usb_role_switch**out){
	usb_role_switch*sw;
	usb_role_switch*it;
	fdt tree;
	if(unlikely(!out))return EINVAL;
	*out=NULL;
	if(unlikely(!provider||!desc||!desc->set||!(tree=of_node_get_fdt(&provider->of))))return EINVAL;
	if(unlikely(!(sw=zalloc(sizeof(*sw)))))return ENOMEM;
	sw->provider=provider;
	sw->tree=tree;
	sw->node=provider->of.node;
	sw->name=desc->name&&desc->name[0]?desc->name:provider->id;
	sw->set=desc->set;
	sw->get=desc->get;
	sw->get_orientation=desc->get_orientation;
	sw->driver_data=desc->driver_data;
	sw->role=USB_ROLE_NONE;
	sw->users=1;
	mutex_init(&sw->lock,sw->name);
	spinlock_lock(&usb_role_lock);
	for(it=usb_role_switches;it;it=it->next)
		if(it->tree==tree&&it->node==sw->node&&it->registered)break;
	if(it){
		spinlock_unlock(&usb_role_lock);
		free(sw);
		return EEXIST;
	}
	sw->registered=true;
	sw->next=usb_role_switches;
	usb_role_switches=sw;
	spinlock_unlock(&usb_role_lock);
	*out=sw;
	return 0;
}

void usb_role_switch_unregister(usb_role_switch*sw){
	usb_role_switch**at;
	bool release=false;
	if(!sw)return;
	spinlock_lock(&usb_role_lock);
	for(at=&usb_role_switches;*at&&*at!=sw;at=&(*at)->next);
	if(!*at||!sw->registered||sw->unregistering){
		spinlock_unlock(&usb_role_lock);
		return;
	}
	sw->unregistering=true;
	*at=sw->next;
	sw->next=NULL;
	spinlock_unlock(&usb_role_lock);
	(void)mutex_lock_uninterruptible(&sw->lock);
	sw->registered=false;
	mutex_unlock(&sw->lock);
	spinlock_lock(&usb_role_lock);
	if(sw->users)sw->users--;
	if(!sw->users)release=true;
	spinlock_unlock(&usb_role_lock);
	if(release)free(sw);
}

static bool usb_role_node_seen(const of_node*nodes,unsigned count,const of_node*node){
	for(unsigned i=0;i<count;i++)
		if(nodes[i].fdt==node->fdt&&nodes[i].node==node->node)return true;
	return false;
}

usb_role_switch*usb_role_switch_get(device*consumer){
	of_node nodes[USB_ROLE_GRAPH_NODES];
	of_node endpoint;
	of_node previous;
	of_node remote;
	of_node parent;
	of_phandle_args legacy;
	unsigned head=0;
	unsigned count=0;
	fdt tree;
	int r;
	if(unlikely(!consumer||(tree=of_node_get_fdt(&consumer->of))==NULL))return PSETERR(EINVAL);
	r=of_parse_phandle_with_fixed_args(&consumer->of,"extcon",0,0,&legacy);
	if(!r){
		usb_role_switch*sw=usb_role_get_node(&legacy.node);
		if(sw)return sw;
		return PSETERR(errno?:EPROBE_DEFER);
	}
	nodes[count++]=consumer->of;
	while(head<count){
		of_node current=nodes[head++];
		usb_role_switch*sw=usb_role_get_node(&current);
		bool have_previous=false;
		if(sw)return sw;
		if(errno)return NULL;
		if(of_is_compatible(&current,"usb-b-connector")){
			int parent_node=fdt_parent_offset(tree,current.node);
			if(parent_node>=0){
				parent=(of_node){
					.fdt=current.fdt,
					.node=parent_node,
				};
				sw=usb_role_get_node(&parent);
				if(sw)return sw;
				if(errno)return NULL;
			}
		}
		while(of_graph_get_next_endpoint(&current,have_previous?&previous:NULL,&endpoint)==0){
			previous=endpoint;
			have_previous=true;
			if(of_graph_get_remote_port_parent(&endpoint,&remote)!=0||usb_role_node_seen(nodes,count,&remote))continue;
			if(count>=ARRAY_SIZE(nodes))return PSETERR(E2BIG);
			nodes[count++]=remote;
		}
	}
	return PSETERR(EPROBE_DEFER);
}

void usb_role_switch_put(usb_role_switch*sw){
	bool release=false;
	if(!sw)return;
	spinlock_lock(&usb_role_lock);
	if(sw->users)sw->users--;
	if(!sw->users&&!sw->registered)release=true;
	spinlock_unlock(&usb_role_lock);
	if(release)free(sw);
}

int usb_role_switch_set_role(usb_role_switch*sw,usb_role role){
	int r;
	if(unlikely(!sw||role<USB_ROLE_NONE||role>USB_ROLE_DEVICE))return EINVAL;
	if((r=mutex_lock(&sw->lock))!=0)return r;
	if(!sw->registered||sw->unregistering||!sw->provider||sw->provider->status!=DEVICE_STARTED)r=ENODEV;
	else if((r=sw->set(sw,role))==0)sw->role=role;
	mutex_unlock(&sw->lock);
	return r;
}

usb_role usb_role_switch_get_role(usb_role_switch*sw){
	usb_role role=USB_ROLE_NONE;
	if(!sw||mutex_lock(&sw->lock)!=0)return role;
	if(sw->registered&&!sw->unregistering&&sw->provider&&sw->provider->status==DEVICE_STARTED){
		if(sw->get)role=sw->get(sw);
		else role=sw->role;
	}
	mutex_unlock(&sw->lock);
	return role<=USB_ROLE_DEVICE?role:USB_ROLE_NONE;
}

int usb_role_switch_get_orientation(usb_role_switch*sw){
	int orientation=-1;
	if(!sw||mutex_lock(&sw->lock)!=0)return orientation;
	if(sw->registered&&!sw->unregistering&&sw->provider&&sw->provider->status==DEVICE_STARTED&&sw->get_orientation)
		orientation=sw->get_orientation(sw);
	mutex_unlock(&sw->lock);
	return orientation>=-1&&orientation<=1?orientation:-1;
}

void usb_role_switch_set_drvdata(usb_role_switch*sw,void*data){
	if(sw)sw->driver_data=data;
}

void*usb_role_switch_get_drvdata(usb_role_switch*sw){
	return sw?sw->driver_data:NULL;
}

const char*usb_role_string(usb_role role){
	switch(role){
		case USB_ROLE_NONE:return "none";
		case USB_ROLE_HOST:return "host";
		case USB_ROLE_DEVICE:return "device";
		default:return "unknown";
	}
}
