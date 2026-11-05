// SPDX-License-Identifier: LGPL-3.0-or-later
/* Serialized ChipIdea none/host/device role lifecycle. */

#define TAG "chipidea-role"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/usb/usb.h>
#include"ci.h"

static int ci_role_default_start_host(void*context){
	return ci_host_start(context);
}

static int ci_role_default_stop_host(void*context){
	return ci_host_stop(context);
}

static int ci_role_default_start_device(void*context){
	ci_hdrc*ci=context;
	int r;
	if(!ci)return EINVAL;
	r=ci_host_phy_start(ci,PHY_MODE_USB_DEVICE);
	/*
	 * The PHY is a child of this controller and cannot probe before it, so
	 * the first start runs ahead of the PHY provider. Publish the UDC only
	 * after the PHY is up, as Linux would have done by deferring this probe.
	 */
	if(r==EPROBE_DEFER||r==ENODEV){
		if(!ci->role||!ci->role->phy_deferred)
			dev_info(ci->dev,"waiting for device PHY resources");
		if(ci->role)ci->role->phy_deferred=true;
		return EPROBE_DEFER;
	}
	if(r)dev_warn(ci->dev,"device PHY start failed: %s",strerror(r));
	else if(ci->role)ci->role->phy_deferred=false;
	if(ci->gadget)return 0;
	if((r=ci_gadget_register(ci->dev,ci)))return r;
	return 0;
}

/*
 * The device PHY probed after the role was started. Start the device role
 * again now that its child provider exists; that powers the PHY and publishes
 * the UDC only once both are ready.
 */
int ci_role_retry_phy(ci_role*r){
	int err;
	if(unlikely(!r||!r->ops||!r->ops->start_device))RET(EINVAL);
	if((err=mutex_lock_uninterruptible(&r->lock)))return err;
	if(!r->phy_deferred||r->stopping||r->active!=USB_ROLE_DEVICE){
		mutex_unlock(&r->lock);
		return 0;
	}
	err=r->ops->start_device(r->context);
	if(err==EPROBE_DEFER||err==ENODEV){
		mutex_unlock(&r->lock);
		return 0;
	}
	if(err)dev_warn(r->dev,"device PHY retry failed: %s",strerror(err));
	else{
		r->phy_deferred=false;
		dev_info(r->dev,"device PHY ready, gadget started");
	}
	mutex_unlock(&r->lock);
	return err;
}

/*
 * Roles without a monitor task (dr_mode=peripheral) still need the retry,
 * so run it from the device probing passes too.
 */
#define CI_ROLE_RETRY_MAX 8U

static ci_role*ci_roles;
static spinlock ci_roles_lock;
static bool ci_roles_lock_ready;

static void ci_role_register(ci_role*r){
	if(!ci_roles_lock_ready){
		spinlock_init(&ci_roles_lock);
		ci_roles_lock_ready=true;
	}
	spinlock_lock(&ci_roles_lock);
	r->next=ci_roles;
	ci_roles=r;
	spinlock_unlock(&ci_roles_lock);
}

static void ci_role_unregister(ci_role*r){
	if(!ci_roles_lock_ready)return;
	spinlock_lock(&ci_roles_lock);
	for(ci_role**at=&ci_roles;*at;at=&(*at)->next)
		if(*at==r){
			*at=r->next;
			break;
		}
	r->next=NULL;
	spinlock_unlock(&ci_roles_lock);
}

size_t ci_role_retry_phy_all(void){
	ci_role*pending[CI_ROLE_RETRY_MAX];
	size_t count=0,progress=0;
	int r;
	if(!ci_roles_lock_ready)return 0;
	spinlock_lock(&ci_roles_lock);
	for(ci_role*r=ci_roles;r&&count<CI_ROLE_RETRY_MAX;r=r->next)
		if(r->phy_deferred)pending[count++]=r;
	spinlock_unlock(&ci_roles_lock);
	for(size_t i=0;i<count;i++){
		r=ci_role_retry_phy(pending[i]);
		if(!r&&!pending[i]->phy_deferred)progress++;
	}
	return progress;
}

static int ci_role_default_stop_device(void*context){
	ci_hdrc*ci=context;
	int r;
	if(!ci)return EINVAL;
	if((r=ci_gadget_unregister(ci->dev,ci)))return r;
	ci_host_phy_stop(ci);
	return 0;
}

static int ci_role_default_set_vbus(void*context,bool on){
	return ci_host_vbus(context,on);
}

static const ci_role_ops ci_role_default_ops={
	.start_host=ci_role_default_start_host,
	.stop_host=ci_role_default_stop_host,
	.start_device=ci_role_default_start_device,
	.stop_device=ci_role_default_stop_device,
	.set_vbus=ci_role_default_set_vbus,
};

int ci_role_initial(device*dev,usb_role*role,bool*dynamic,bool*legacy){
	char*mode=NULL,*default_mode=NULL;
	bool role_switch,extcon;
	fdt tree;
	int r=0;
	if(unlikely(!dev||!role||!dynamic||!legacy))RET(EINVAL);
	*role=USB_ROLE_DEVICE;
	*dynamic=false;
	*legacy=false;
	if(!(tree=of_node_get_fdt(&dev->of)))return 0;
	role_switch=fdt_getprop(tree,dev->of.node,"usb-role-switch",NULL)!=NULL;
	extcon=fdt_getprop(tree,dev->of.node,"extcon",NULL)!=NULL;
	*dynamic=role_switch||extcon;
	*legacy=extcon&&!role_switch;
	mode=of_read_string(&dev->of,"dr_mode",NULL);
	if(mode&&!strcmp(mode,"host"))*role=USB_ROLE_HOST;
	else if(mode&&(!strcmp(mode,"peripheral")||!strcmp(mode,"device")))
		*role=USB_ROLE_DEVICE;
	else if(mode&&strcmp(mode,"otg"))r=EINVAL;
	if(r)goto out;
	if(role_switch){
		default_mode=of_read_string(&dev->of,"role-switch-default-mode",NULL);
		if(default_mode&&!strcmp(default_mode,"host"))*role=USB_ROLE_HOST;
		else if(default_mode&&strcmp(default_mode,"peripheral")&&
			strcmp(default_mode,"device"))r=EINVAL;
	}
out:
	free(default_mode);
	free(mode);
	return r;
}

void ci_role_init(ci_role*r,device*dev,void*context,const ci_role_ops*ops){
	if(!r)return;
	memzero(r,sizeof(*r));
	r->dev=dev;
	r->context=context;
	r->ops=ops;
	r->active=USB_ROLE_NONE;
	r->wait=(wait_queue)wait_queue_initiator("chipidea-role");
	mutex_init(&r->lock,dev&&dev->id[0]?dev->id:"chipidea-role");
}

static int ci_role_stop_locked(ci_role*r){
	int err=0,ret;
	if(r->active==USB_ROLE_HOST){
		if((ret=r->ops->stop_host(r->context)))return ret;
		r->active=USB_ROLE_NONE;
	}else if(r->active==USB_ROLE_DEVICE){
		if((ret=r->ops->stop_device(r->context)))return ret;
		r->active=USB_ROLE_NONE;
	}
	if(r->vbus){
		ret=r->ops->set_vbus(r->context,false);
		if(ret&&!err)err=ret;
		else if(!ret)r->vbus=false;
	}
	return err;
}

static int ci_role_start_locked(ci_role*r,usb_role role){
	int err;
	if(role==USB_ROLE_NONE)return 0;
	if(role==USB_ROLE_HOST){
		if((err=r->ops->set_vbus(r->context,true)))return err;
		r->vbus=true;
		if((err=r->ops->start_host(r->context))){
			(void)r->ops->stop_host(r->context);
			if(!r->ops->set_vbus(r->context,false))r->vbus=false;
			return err;
		}
		r->active=USB_ROLE_HOST;
		return 0;
	}
	if(role==USB_ROLE_DEVICE){
		if((err=r->ops->start_device(r->context))){
			if(err!=EPROBE_DEFER){
				(void)r->ops->stop_device(r->context);
				return err;
			}
			/*
			 * A child PHY may still be probing. Keep the role selected and let
			 * ci_role_retry_phy() finish the hardware start.
			 */
		}
		r->active=USB_ROLE_DEVICE;
		return 0;
	}
	return EINVAL;
}

int ci_role_apply(ci_role*r,usb_role role){
	usb_role previous;
	int err,restore;
	if(unlikely(!r||!r->ops))RET(EINVAL);
	if(role<USB_ROLE_NONE||role>USB_ROLE_DEVICE)RET(EINVAL);
	if((err=mutex_lock_uninterruptible(&r->lock)))return err;
	if(r->stopping){
		mutex_unlock(&r->lock);
		RET(ESHUTDOWN);
	}
	if(r->active==role){
		mutex_unlock(&r->lock);
		return 0;
	}
	previous=r->active;
	if((err=ci_role_stop_locked(r)))goto out;
	if(!(err=ci_role_start_locked(r,role)))goto out;
	(void)ci_role_stop_locked(r);
	if((restore=ci_role_start_locked(r,previous))){
		(void)ci_role_stop_locked(r);
		r->active=USB_ROLE_NONE;
	}
out:
	mutex_unlock(&r->lock);
	return err;
}

usb_role ci_role_active(ci_role*r){
	usb_role role=USB_ROLE_NONE;
	if(!r||mutex_lock_uninterruptible(&r->lock))return role;
	role=r->active;
	mutex_unlock(&r->lock);
	return role;
}

int ci_role_attach_connector(ci_role*r){
	usb_role_switch*sw;
	int err;
	if(unlikely(!r||!r->dev))RET(EINVAL);
	if(r->connector)return 0;
	errno=0;
	sw=usb_role_switch_get(r->dev);
	if(!sw){
		err=errno;
		errno=0;
		return err?err:ENODEV;
	}
	r->connector=sw;
	return 0;
}

int ci_role_follow_connector(ci_role*r){
	if(unlikely(!r))RET(EINVAL);
	if(!r->connector)return ENODEV;
	return ci_role_apply(r,usb_role_switch_get_role(r->connector));
}

int ci_role_poll(ci_role*r){
	int err;
	if(unlikely(!r))RET(EINVAL);
	if(r->stopping)return ESHUTDOWN;
	if(!r->connector&&(err=ci_role_attach_connector(r)))return err;
	return ci_role_follow_connector(r);
}

static int ci_role_monitor(void*arg){
	ci_role*r=arg;
	int err;
	while(!__atomic_load_n(&r->stopping,__ATOMIC_ACQUIRE)){
		err=ci_role_poll(r);
		/* A missing extcon supplier must not hide the child PHY retry. */
		if(r->phy_deferred&&(!err||err==EPROBE_DEFER||err==ENODEV))
			err=ci_role_retry_phy(r);
		if(err&&err!=EPROBE_DEFER&&err!=ENODEV&&err!=EINTR&&
			!__atomic_load_n(&r->stopping,__ATOMIC_ACQUIRE))
			dev_warn(r->dev,"role update failed: %s",strerror(err));
		if(!__atomic_load_n(&r->stopping,__ATOMIC_ACQUIRE))
			(void)wait_queue_wait_timeout(&r->wait,100);
	}
	return 0;
}

int ci_role_start_monitor(ci_role*r){
	int err;
	if(unlikely(!r))RET(EINVAL);
	if(!r->dynamic||r->monitor)return 0;
	r->stopping=false;
	r->monitor=task_create_kernel_ex(
		"chipidea-role",ci_role_monitor,r,TASK_PRIORITY_DEFAULT,false);
	if(!r->monitor)return errno?:ENOMEM;
	if((err=task_start(r->monitor))){
		task_free(r->monitor);
		r->monitor=NULL;
		return err;
	}
	return 0;
}

int ci_role_stop_monitor(ci_role*r){
	task*monitor;
	int err;
	if(!r||!(monitor=r->monitor))return 0;
	__atomic_store_n(&r->stopping,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&r->wait);
	do{
		err=task_join(monitor,NULL);
	}while(err==EINTR);
	if(!err)r->monitor=NULL;
	return err;
}

static int ci_role_provider_set(usb_role_switch*sw,usb_role role){
	ci_role*r=usb_role_switch_get_drvdata(sw);
	return r?ci_role_apply(r,role):EINVAL;
}

static usb_role ci_role_provider_get(usb_role_switch*sw){
	ci_role*r=usb_role_switch_get_drvdata(sw);
	return r?ci_role_active(r):USB_ROLE_NONE;
}

int ci_role_register_provider(ci_role*r){
	usb_role_switch_desc desc;
	if(unlikely(!r||!r->dev))RET(EINVAL);
	if(r->provider)return 0;
	desc=(usb_role_switch_desc){
		.name=r->dev->id,
		.set=ci_role_provider_set,
		.get=ci_role_provider_get,
		.driver_data=r,
	};
	r->provider=usb_role_switch_register(r->dev,&desc);
	if(!r->provider)return errno?:EIO;
	return 0;
}

void ci_role_unregister_provider(ci_role*r){
	if(!r||!r->provider)return;
	usb_role_switch_unregister(r->provider);
	r->provider=NULL;
}

int ci_role_shutdown(ci_role*r){
	int err;
	if(unlikely(!r))RET(EINVAL);
	if((err=mutex_lock_uninterruptible(&r->lock)))return err;
	r->stopping=true;
	err=ci_role_stop_locked(r);
	mutex_unlock(&r->lock);
	return err;
}

int ci_role_probe(device*dev,ci_hdrc*ci){
	ci_role*r;
	usb_role initial;
	bool dynamic,legacy;
	int err;
	if(unlikely(!dev||!ci))RET(EINVAL);
	if(ci->role)RET(EEXIST);
	if((err=ci_role_initial(dev,&initial,&dynamic,&legacy)))return err;
	if(!(r=zalloc(sizeof(*r))))RET(ENOMEM);
	ci_role_init(r,dev,ci,&ci_role_default_ops);
	r->dynamic=dynamic;
	r->legacy_extcon=legacy;
	ci->role=r;
	if(dynamic){
		err=ci_role_attach_connector(r);
		if(!err&&r->connector)initial=usb_role_switch_get_role(r->connector);
		else if(err&&err!=EPROBE_DEFER&&err!=ENODEV)goto fail;
	}
	ci_role_register(r);
	if((err=ci_role_apply(r,initial)))goto fail;
	if(dynamic&&!legacy&&(err=ci_role_register_provider(r)))goto fail;
	if(dynamic&&(err=ci_role_start_monitor(r)))goto fail;
	return 0;
fail:
	ci_role_unregister(r);
	(void)ci_role_shutdown(r);
	return err;
}

/*
 * The device PHY lives below the controller, so a controller probe always
 * runs before it. Pick the pending role up again on every device pass.
 */
static size_t ci_role_phy_retry(void){
	return ci_role_retry_phy_all();
}
REGISTER_DEFERRED_RETRY(ci_role_phy,ci_role_phy_retry);

int ci_role_remove(device*dev,ci_hdrc*ci){
	ci_role*r=ci?ci->role:NULL;
	int err,cleanup;
	(void)dev;
	if(!r)return 0;
	err=ci_role_shutdown(r);
	ci_role_unregister(r);
	if((cleanup=ci_role_stop_monitor(r))&&!err)err=cleanup;
	ci_role_unregister_provider(r);
	if(r->connector){
		usb_role_switch_put(r->connector);
		r->connector=NULL;
	}
	if(err)return err;
	ci->role=NULL;
	free(r);
	return 0;
}
