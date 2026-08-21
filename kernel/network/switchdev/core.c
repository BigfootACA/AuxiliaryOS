/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Switchdev notifier and port-object dispatch, adapted from Linux
 * net/switchdev/switchdev.c for the local net_device lifetime rules.
 */

#define TAG "switchdev"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/switchdev.h>

static spinlock switchdev_lock=spinlock_initiator;
static switchdev_notifier*atomic_notifiers;
static switchdev_notifier*blocking_notifiers;
static unsigned atomic_count;
static unsigned blocking_count;

static switchdev_notifier**switchdev_list(bool blocking){
	return blocking?&blocking_notifiers:&atomic_notifiers;
}

static unsigned*switchdev_count(bool blocking){
	return blocking?&blocking_count:&atomic_count;
}

static int switchdev_register(
	switchdev_notifier*notifier,bool blocking
){
	switchdev_notifier**head;
	unsigned*count;
	if(unlikely(!notifier||!notifier->notify))RET(EINVAL);
	head=switchdev_list(blocking);
	count=switchdev_count(blocking);
	spinlock_lock(&switchdev_lock);
	if(notifier->registered){
		spinlock_unlock(&switchdev_lock);
		RET(EEXIST);
	}
	if(*count>=SWITCHDEV_NOTIFIERS_MAX){
		spinlock_unlock(&switchdev_lock);
		RET(ENOSPC);
	}
	for(switchdev_notifier*it=*head;it;it=it->next)
		if(it==notifier||it->notify==notifier->notify){
			spinlock_unlock(&switchdev_lock);
			RET(EEXIST);
		}
	notifier->next=*head;
	notifier->active=0;
	notifier->registered=true;
	notifier->blocking=blocking;
	*head=notifier;
	(*count)++;
	spinlock_unlock(&switchdev_lock);
	return 0;
}

static int switchdev_unregister(switchdev_notifier*notifier,bool blocking){
	switchdev_notifier**head;
	switchdev_notifier**at;
	unsigned*count;
	if(unlikely(!notifier))RET(EINVAL);
	head=switchdev_list(blocking);
	count=switchdev_count(blocking);
	spinlock_lock(&switchdev_lock);
	for(at=head;*at&&*at!=notifier;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&switchdev_lock);
		RET(ENOENT);
	}
	if(notifier->active){
		spinlock_unlock(&switchdev_lock);
		RET(EBUSY);
	}
	*at=notifier->next;
	notifier->next=NULL;
	notifier->registered=false;
	notifier->blocking=false;
	if(*count)(*count)--;
	spinlock_unlock(&switchdev_lock);
	return 0;
}

int register_switchdev_notifier(switchdev_notifier*notifier){
	return switchdev_register(notifier,false);
}

int unregister_switchdev_notifier(switchdev_notifier*notifier){
	return switchdev_unregister(notifier,false);
}

int register_switchdev_blocking_notifier(switchdev_notifier*notifier){
	return switchdev_register(notifier,true);
}

int unregister_switchdev_blocking_notifier(switchdev_notifier*notifier){
	return switchdev_unregister(notifier,true);
}

static int switchdev_call(
	unsigned long event,net_device*dev,switchdev_notifier_info*info,bool blocking
){
	switchdev_notifier*snapshot[SWITCHDEV_NOTIFIERS_MAX];
	switchdev_notifier*it;
	switchdev_notifier**head=switchdev_list(blocking);
	unsigned count=0;
	int result=0;
	if(unlikely(!info))RET(EINVAL);
	info->dev=dev;
	spinlock_lock(&switchdev_lock);
	for(it=*head;it&&count<ARRAYLEN(snapshot);it=it->next)
		if(it->registered){
			it->active++;
			snapshot[count++]=it;
		}
	spinlock_unlock(&switchdev_lock);
	for(unsigned index=0;index<count;index++){
		int r;
		it=snapshot[index];
		r=it->notify(it,event,dev,info);
		if(r&&r!=EOPNOTSUPP&&!result)result=r;
		spinlock_lock(&switchdev_lock);
		WARN_ON(!it->active);
		if(it->active)it->active--;
		spinlock_unlock(&switchdev_lock);
	}
	return result;
}

int call_switchdev_notifiers(
	unsigned long event,net_device*dev,switchdev_notifier_info*info
){
	return switchdev_call(event,dev,info,false);
}

int call_switchdev_blocking_notifiers(
	unsigned long event,net_device*dev,switchdev_notifier_info*info
){
	return switchdev_call(event,dev,info,true);
}

int switchdev_port_attr_set(net_device*dev,const switchdev_attr*attr){
	switchdev_notifier_port_attr_info info={
		.info={.dev=dev},
		.attr=attr,
		.handled=false,
	};
	int r;
	if(unlikely(!dev||!attr))RET(EINVAL);
	if(attr->flags&SWITCHDEV_F_DEFER)RET(EOPNOTSUPP);
	r=call_switchdev_blocking_notifiers(
		SWITCHDEV_PORT_ATTR_SET,dev,&info.info
	);
	if(r)return r;
	return info.handled?0:EOPNOTSUPP;
}

static int switchdev_port_obj_call(
	net_device*dev,const switchdev_obj*obj,unsigned long event
){
	switchdev_notifier_port_obj_info info={
		.info={.dev=dev},
		.obj=obj,
		.handled=false,
	};
	int r;
	if(unlikely(!dev||!obj))RET(EINVAL);
	if(obj->flags&SWITCHDEV_F_DEFER)RET(EOPNOTSUPP);
	r=call_switchdev_blocking_notifiers(event,dev,&info.info);
	if(r)return r;
	return info.handled?0:EOPNOTSUPP;
}

int switchdev_port_obj_add(net_device*dev,const switchdev_obj*obj){
	return switchdev_port_obj_call(dev,obj,SWITCHDEV_PORT_OBJ_ADD);
}

int switchdev_port_obj_del(net_device*dev,const switchdev_obj*obj){
	return switchdev_port_obj_call(dev,obj,SWITCHDEV_PORT_OBJ_DEL);
}

int switchdev_handle_port_attr_set(
	net_device*dev,switchdev_notifier_port_attr_info*info,
	bool(*check_cb)(const net_device*dev),
	int(*set_cb)(net_device*dev,const void*context,const switchdev_attr*attr)
){
	int r;
	if(unlikely(!dev||!info||!check_cb||!set_cb))RET(EINVAL);
	if(!check_cb(dev))return EOPNOTSUPP;
	r=set_cb(dev,info->info.context,info->attr);
	if(!r)info->handled=true;
	return r;
}

int switchdev_handle_port_obj_add(
	net_device*dev,switchdev_notifier_port_obj_info*info,
	bool(*check_cb)(const net_device*dev),
	int(*add_cb)(net_device*dev,const void*context,const switchdev_obj*obj)
){
	int r;
	if(unlikely(!dev||!info||!check_cb||!add_cb))RET(EINVAL);
	if(!check_cb(dev))return EOPNOTSUPP;
	r=add_cb(dev,info->info.context,info->obj);
	if(!r)info->handled=true;
	return r;
}

int switchdev_handle_port_obj_del(
	net_device*dev,switchdev_notifier_port_obj_info*info,
	bool(*check_cb)(const net_device*dev),
	int(*del_cb)(net_device*dev,const void*context,const switchdev_obj*obj)
){
	int r;
	if(unlikely(!dev||!info||!check_cb||!del_cb))RET(EINVAL);
	if(!check_cb(dev))return EOPNOTSUPP;
	r=del_cb(dev,info->info.context,info->obj);
	if(!r)info->handled=true;
	return r;
}
