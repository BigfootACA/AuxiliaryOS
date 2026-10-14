/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Allwinner MUSB platform binding and dual-role lifecycle.
 */

#define TAG "sunxi-musb"
#include"sunxi-controller.h"

static int sunxi_musb_role_worker(void*arg){
	sunxi_musb*musb=arg;
	if(unlikely(!musb))return EINVAL;
	while(!__atomic_load_n(&musb->role_stopping,__ATOMIC_ACQUIRE)){
		phy_mode mode;
		usb_role role;
		bool vbus;
		int r=sunxi_usb2_phy_detect_mode(musb->usb_phy,&mode,&vbus);
		if(!r){
			role=mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_HOST_SS?
				USB_ROLE_HOST:(vbus?USB_ROLE_DEVICE:USB_ROLE_NONE);
			r=sunxi_musb_apply_role(musb,role);
			if(r&&r!=ENODEV&&r!=EINTR&&!__atomic_load_n(&musb->role_stopping,__ATOMIC_ACQUIRE))
				dev_warn(musb->dev,"failed to follow USB connector role: %s",strerror(r));
		}
		if(!__atomic_load_n(&musb->role_stopping,__ATOMIC_ACQUIRE))
			(void)wait_queue_wait_timeout(&musb->role_wait,100);
	}
	return 0;
}

static int sunxi_musb_start_role_monitor(sunxi_musb*musb){
	int r;
	if(!musb||!musb->monitor_role)return 0;
	__atomic_store_n(&musb->role_stopping,false,__ATOMIC_RELEASE);
	musb->role_task=task_create_kernel_ex("sunxi-musb-role",sunxi_musb_role_worker,musb,TASK_PRIORITY_DEFAULT,false);
	if(!musb->role_task)return errno?:ENOMEM;
	if((r=task_start(musb->role_task))!=0){
		task_free(musb->role_task);
		musb->role_task=NULL;
		return r;
	}
	return 0;
}

static int sunxi_musb_stop_role_monitor(sunxi_musb*musb){
	task*worker;
	int r;
	if(!musb||(worker=musb->role_task)==NULL)return 0;
	__atomic_store_n(&musb->role_stopping,true,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&musb->role_wait);
	do{
		r=task_join(worker,NULL);
	}while(r==EINTR);
	if(!r)musb->role_task=NULL;
	return r;
}

static int sunxi_musb_role_set(usb_role_switch*sw,usb_role role){
	return sunxi_musb_apply_role(usb_role_switch_get_drvdata(sw),role);
}

static usb_role sunxi_musb_role_get(usb_role_switch*sw){
	sunxi_musb*musb=usb_role_switch_get_drvdata(sw);
	usb_role role=USB_ROLE_NONE;
	if(!musb||mutex_lock_uninterruptible(&musb->role_lock)!=0)return role;
	role=musb->current_role;
	mutex_unlock(&musb->role_lock);
	return role;
}

static bool sunxi_musb_property_present(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	int length;
	return tree&&fdt_getprop(tree,dev->of.node,name,&length)!=NULL;
}

static int sunxi_musb_parse_mode(sunxi_musb*musb,usb_role*initial,bool*explicit_role){
	char*mode,*default_mode=NULL;
	if(unlikely(!musb||!musb->dev||!initial||!explicit_role))RET(EINVAL);
	*explicit_role=false;
	mode=of_read_string(&musb->dev->of,"dr_mode",NULL);
	if(mode&&!strcmp(mode,"host")){
		musb->supports_host=true;
		*initial=USB_ROLE_HOST;
	}else if(mode&&!strcmp(mode,"peripheral")){
		musb->supports_device=true;
		*initial=USB_ROLE_DEVICE;
	}else if(mode&&!strcmp(mode,"otg")){
		musb->supports_host=true;
		musb->supports_device=true;
		musb->dynamic_role=true;
		*initial=USB_ROLE_DEVICE;
		musb->monitor_role=
			sunxi_musb_property_present(musb->dev,"extcon")&&
			!sunxi_musb_property_present(musb->dev,"usb-role-switch");
		default_mode=of_read_string(&musb->dev->of,"role-switch-default-mode",NULL);
		if(default_mode&&!strcmp(default_mode,"host")){
			*initial=USB_ROLE_HOST;
			*explicit_role=true;
		}else if(default_mode&&!strcmp(default_mode,"peripheral")){
			*initial=USB_ROLE_DEVICE;
			*explicit_role=true;
		}else if(default_mode){
			free(default_mode);
			free(mode);
			RET(EINVAL);
		}
		free(default_mode);
	}else{
		free(mode);
		RET(EINVAL);
	}
	free(mode);
	return 0;
}

static int sunxi_musb_prepare_resources(sunxi_musb*musb,phy_mode mode){
	int r=usb_hcd_resources_prepare_mode(musb->dev,&musb->resources,sunxi_musb_phy_names,ARRAY_SIZE(sunxi_musb_phy_names),mode,false);
	if(r)return r;
	if(!musb->resources.clock_count||!musb->resources.phy_count||(musb->cfg->has_reset&&!musb->resources.reset)){
		int cleanup = usb_hcd_resources_release_checked(&musb->resources);

		if (cleanup) {
			musb->dev->remove_pending = true;
			return cleanup;
		}
		return ENODEV;
	}
	musb->resources_ready=true;
	musb->resource_mode=mode;
	musb->usb_phy=musb->resources.phys[0];
	return 0;
}

static int sunxi_musb_detect_initial_role(sunxi_musb*musb,usb_role*role){
	phy_mode mode;
	bool vbus;
	int r=sunxi_usb2_phy_detect_mode(musb->usb_phy,&mode,&vbus);
	if(r)return r;
	if(mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_HOST_SS)
		*role=USB_ROLE_HOST;
	else if(mode>=PHY_MODE_USB_DEVICE&&mode<=PHY_MODE_USB_DEVICE_SS)
		*role=vbus?USB_ROLE_DEVICE:USB_ROLE_NONE;
	else return EINVAL;
	return 0;
}

static int sunxi_musb_cleanup(sunxi_musb*musb){
	int r;
	if(musb->role_switch){
		usb_role_switch_unregister(musb->role_switch);
		musb->role_switch=NULL;
	}
	if((r=mutex_lock_uninterruptible(&musb->role_lock))!=0)return r;
	musb->removing=true;
	mutex_unlock(&musb->role_lock);
	if((r=sunxi_musb_stop_role_monitor(musb))!=0)return r;
	if (musb->resources_ready && !musb->resources.releasing) {
		r = sunxi_musb_apply_role(musb, USB_ROLE_NONE);
		if (r)
			return r;
	}
	if(musb->gadget_registered&&(r=sunxi_musb_gadget_unregister(musb))!=0)return r;
	if((r=sunxi_musb_irq_release(musb))!=0)return r;
	if((r=sunxi_musb_sram_release(musb))!=0)return r;
	if (musb->resources.dev) {
		r = usb_hcd_resources_release_checked(&musb->resources);
		if (r)
			return r;
	}
	musb->resources_ready = false;
	musb->usb_phy = NULL;
	return 0;
}

static int sunxi_musb_probe(device*dev){
	sunxi_musb*musb;
	const sunxi_musb_cfg*cfg;
	usb_role_switch_desc role_desc;
	usb_role initial_role=USB_ROLE_NONE;
	phy_mode initial_mode;
	bool explicit_role=false;
	int cleanup,r;
	if(unlikely(!dev||!dev->res||!(musb=dev->data)||!dev->of.match||!(cfg=dev->of.match->data)))RET(EINVAL);
	if(dev->res->length<=SUNXI_MUSB_CONFIGDATA)RET(ERANGE);
	if (dev->remove_pending)
		return EBUSY;
	memzero(musb,sizeof(*musb));
	musb->dev=dev;
	musb->cfg=cfg;
	musb->base=(uint8_t*)(uintn_t)dev->res->base;
	musb->length=(size_t)dev->res->length;
	spinlock_init(&musb->lock);
	mutex_init(&musb->role_lock,dev->id);
	musb->role_wait=(wait_queue)wait_queue_initiator("sunxi-musb-role");
	if((r=sunxi_musb_parse_mode(musb,&initial_role,&explicit_role))!=0)
		return r;
	initial_mode=musb->dynamic_role?PHY_MODE_USB_OTG:
		(initial_role==USB_ROLE_HOST?PHY_MODE_USB_HOST:PHY_MODE_USB_DEVICE);
	if((r=sunxi_musb_prepare_resources(musb,initial_mode))!=0)return r;
	if(musb->dynamic_role&&!explicit_role&&(r=sunxi_musb_detect_initial_role(musb,&initial_role))!=0)goto fail;
	if((r=sunxi_musb_sram_claim(musb))!=0)goto fail;
	sunxi_musb_writeb(musb,SUNXI_MUSB_VEND0,0);
	sunxi_musb_writeb(musb,SUNXI_MUSB_INTRUSBE,0);
	sunxi_musb_writew(musb,SUNXI_MUSB_INTRTXE,0);
	sunxi_musb_writew(musb,SUNXI_MUSB_INTRRXE,0);
	sunxi_musb_ack_hardware(musb);
	if(musb->supports_device&&(r=sunxi_musb_gadget_register(musb))!=0)goto fail;
	if((r=sunxi_musb_irq_register(musb))!=0)goto fail;
	if((r=sunxi_musb_apply_role(musb,initial_role))!=0)goto fail;
	if(musb->dynamic_role){
		role_desc=(usb_role_switch_desc){
			.name=dev->id,
			.set=sunxi_musb_role_set,
			.get=sunxi_musb_role_get,
			.driver_data=musb,
		};
		musb->role_switch=usb_role_switch_register(dev,&role_desc);
		if(!musb->role_switch){
			r=errno?:EIO;
			goto fail;
		}
	}
	if((r=sunxi_musb_start_role_monitor(musb))!=0)goto fail;
	dev_info(dev,"Allwinner MUSB with %u endpoints in %s role",musb->cfg->num_eps,usb_role_string(musb->current_role));
	return 0;
fail:
	cleanup=sunxi_musb_cleanup(musb);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int sunxi_musb_remove(device*dev){
	sunxi_musb*musb=dev?dev->data:NULL;
	if(unlikely(!musb||musb->dev!=dev))RET(EINVAL);
	return sunxi_musb_cleanup(musb);
}

static const sunxi_musb_cfg sun4i_a10_musb_cfg={.num_eps=6,.has_sram=true};
static const sunxi_musb_cfg sun6i_a31_musb_cfg={.num_eps=6,.has_reset=true};
static const sunxi_musb_cfg sun8i_a33_musb_cfg={.num_eps=6,.has_reset=true,.no_configdata=true};
static const sunxi_musb_cfg sun8i_h3_musb_cfg={.num_eps=5,.has_reset=true,.no_configdata=true};
static const sunxi_musb_cfg suniv_f1c100s_musb_cfg={.num_eps=6,.has_sram=true,.has_reset=true,.no_configdata=true};

static of_match sunxi_musb_of_match[]={
	{"allwinner,sun4i-a10-musb",&sun4i_a10_musb_cfg},
	{"allwinner,sun6i-a31-musb",&sun6i_a31_musb_cfg},
	{"allwinner,sun8i-a33-musb",&sun8i_a33_musb_cfg},
	{"allwinner,sun8i-a83t-musb",&sun8i_a33_musb_cfg},
	{"allwinner,sun20i-d1-musb",&sun8i_a33_musb_cfg},
	{"allwinner,sun50i-a100-musb",&sun8i_a33_musb_cfg},
	{"allwinner,sun50i-h6-musb",&sun8i_a33_musb_cfg},
	{"allwinner,sun55i-a523-musb",&sun8i_a33_musb_cfg},
	{"allwinner,sun8i-h3-musb",&sun8i_h3_musb_cfg},
	{"allwinner,sun50i-h616-musb",&sun8i_h3_musb_cfg},
	{"allwinner,suniv-f1c100s-musb",&suniv_f1c100s_musb_cfg},
	{NULL,NULL},
};

static driver sunxi_musb_driver={
	.id="sunxi-musb",
	.name="Allwinner MUSB dual-role controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sunxi_musb),
	.of=sunxi_musb_of_match,
	.probe=sunxi_musb_probe,
	.remove=sunxi_musb_remove,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sunxi_musb_driver);
