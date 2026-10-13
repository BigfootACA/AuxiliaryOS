#define TAG "allwinner-usb2phy"
#include"allwinner-usb2-internal.h"

static int sunxi_usb2_get_gpio(sunxi_usb2_phy*usb,const char*name,gpio_desc**out){
	gpio_desc*gpio;
	int r;
	errno=0,gpio=gpiod_get_optional(usb->dev,name,0);
	if(!gpio){
		r=errno;
		if(!r||r==ENODEV||r==ENOENT){
			errno=0,*out=NULL;
			return 0;
		}
		return r;
	}
	if((r=gpiod_request(gpio,name))!=0||(r=gpiod_direction_input(gpio))!=0){
		gpiod_put(gpio);
		return r;
	}
	*out=gpio;
	return 0;
}

static int sunxi_usb2_release_lane(sunxi_usb2_lane*lane){
	int r;
	if(!lane)return 0;
	if((r=sunxi_usb2_lane_vbus_disable(lane))!=0)return r;
	while(lane->resource_users)
		if((r=sunxi_usb2_lane_resources_release(lane))!=0)return r;
	regulator_put(lane->vbus),lane->vbus=NULL;
	reset_control_put(lane->reset),lane->reset=NULL;
	clk_put(lane->clock2),lane->clock2=NULL;
	clk_put(lane->clock),lane->clock=NULL;
	lane->pmu=NULL;
	return 0;
}

static int sunxi_usb2_release(sunxi_usb2_phy*usb){
	int r;
	if(!usb)return 0;
	if(usb->provider_registered){
		if((r=phy_provider_unregister(&usb->provider))!=0)return r;
		usb->provider_registered=false;
	}
	for(unsigned i=0;i<SUNXI_USB_MAX_PHYS;i++){
		if((r=sunxi_usb2_release_lane(&usb->lanes[i]))!=0)return r;
		usb->phys[i]=NULL;
	}
	gpiod_put(usb->vbus_gpio),usb->vbus_gpio=NULL;
	gpiod_put(usb->id_gpio),usb->id_gpio=NULL;
	return 0;
}

static int sunxi_usb2_get_lane(sunxi_usb2_phy*usb,unsigned index,bool*absent){
	sunxi_usb2_lane*lane=&usb->lanes[index];
	device_mem*resource;
	char name[32];
	int n,r;
	if(unlikely(!absent))return EINVAL;
	*absent=false;
	lane->parent=usb,lane->index=index;
	n=snprintf(name,sizeof(name),"usb%u_reset",index);
	if(n<0||(size_t)n>=sizeof(name))return EOVERFLOW;
	errno=0,lane->reset=reset_control_get_optional(usb->dev,name);
	if(!lane->reset){
		r=errno?:ENODEV;
		if(r==ENODEV||r==ENOENT){
			*absent=true;
			return 0;
		}
		return r;
	}
	n=snprintf(name,sizeof(name),usb->cfg->dedicated_clocks?"usb%u_phy":"usb_phy",index);
	if(n<0||(size_t)n>=sizeof(name)){
		r=EOVERFLOW;
		goto fail;
	}
	lane->clock=clk_get(usb->dev,name);
	if(!lane->clock){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(usb->cfg->hsic_index>0&&index==(unsigned)usb->cfg->hsic_index)
		n=snprintf(name,sizeof(name),"usb%u_hsic_12M",index);
	else n=snprintf(name,sizeof(name),"pmu%u_clk",index);
	if(n<0||(size_t)n>=sizeof(name)){
		r=EOVERFLOW;
		goto fail;
	}
	errno=0;
	if(usb->cfg->hsic_index>0&&index==(unsigned)usb->cfg->hsic_index)
		lane->clock2=clk_get(usb->dev,name);
	else lane->clock2=clk_get_optional(usb->dev,name);
	if(!lane->clock2&&usb->cfg->hsic_index>0&&index==(unsigned)usb->cfg->hsic_index){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(!lane->clock2&&errno&&errno!=ENODEV&&errno!=ENOENT){
		r=errno;
		goto fail;
	}
	errno=0;
	n=snprintf(name,sizeof(name),"usb%u_vbus",index);
	if(n<0||(size_t)n>=sizeof(name)){
		r=EOVERFLOW;
		goto fail;
	}
	lane->vbus=regulator_get_optional(usb->dev,name);
	if(!lane->vbus&&errno&&errno!=ENODEV&&errno!=ENOENT){
		r=errno;
		goto fail;
	}
	errno=0;
	if(index||usb->cfg->phy0_dual_route){
		n=snprintf(name,sizeof(name),"pmu%u",index);
		if(n<0||(size_t)n>=sizeof(name)){
			r=EOVERFLOW;
			goto fail;
		}
		resource=sunxi_usb2_named_resource(usb->dev,name,index+1U);
		if(!resource||resource->length<SUNXI_USB_HCI_PHY_CTL+4U){
			r=ENODEV;
			goto fail;
		}
		lane->pmu=(uint8_t*)(uintptr_t)resource->base;
	}
	lane->generic=(phy){
		.dev=usb->dev,
		.ops=&sunxi_usb2_ops,
		.private=lane,
	};
	usb->phys[index]=&lane->generic;
	usb->lane_count++;
	return 0;
fail:
	sunxi_usb2_release_lane(lane);
	return r;
}

int sunxi_usb2_probe(device*dev){
	sunxi_usb2_phy*usb;
	device_mem*control;
	bool invalid_control;
	uint32_t cells;
	int r;
	if(unlikely(!dev||!(usb=dev->data)||!dev->of.match||!(usb->cfg=dev->of.match->data)))return EINVAL;
	control=sunxi_usb2_named_resource(dev,"phy_ctrl",0);
	invalid_control=!control||control->length<4U||
	usb->cfg->phyctl_offset>control->length-4U||
	(usb->cfg->phy0_dual_route&&control->length<SUNXI_USB_OTGCTL+4U)||
	control->length>SIZE_MAX;
	if(invalid_control)return ENODEV;
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells!=1U)return EINVAL;
	usb->dev=dev,usb->base=(uint8_t*)(uintptr_t)control->base;
	usb->length=(size_t)control->length,usb->requested_mode=PHY_MODE_USB_OTG;
	spinlock_init(&usb->register_lock);
	mutex_init(&usb->resource_lock,"allwinner-usb2phy");
	r=sunxi_usb2_get_gpio(usb,"usb0_id_det",&usb->id_gpio);
	if(r)goto fail;
	r=sunxi_usb2_get_gpio(usb,"usb0_vbus_det",&usb->vbus_gpio);
	if(r)goto fail;
	for(unsigned i=0;i<SUNXI_USB_MAX_PHYS;i++){
		bool absent;
		if(usb->cfg->missing_phys&BIT(i))continue;
		r=sunxi_usb2_get_lane(usb,i,&absent);
		if(r)goto fail;
		if(!absent)continue;
		if(i>0U&&!usb->cfg->needs_phy2_siddq)break;
		r=ENODEV;
		goto fail;
	}
	if(!usb->phys[0]||!usb->lane_count){
		r=ENODEV;
		goto fail;
	}
	usb->provider=(phy_provider){
		.dev=dev,
		.phys=usb->phys,
		.count=SUNXI_USB_MAX_PHYS,
		.cells=1,
		.xlate=sunxi_usb2_xlate,
	};
	if((r=phy_provider_register(&usb->provider))!=0)goto fail;
	usb->provider_registered=true;
	dev_info(dev,"Allwinner USB2 PHY registered with %u lane%s",usb->lane_count,usb->lane_count==1U?"":"s");
	return 0;
fail:
	{
		int cleanup=sunxi_usb2_release(usb);
		return cleanup?:r;
	}
}

int sunxi_usb2_remove(device*dev){
	sunxi_usb2_phy*usb=dev?dev->data:NULL;
	if(unlikely(!usb))return EINVAL;
	return sunxi_usb2_release(usb);
}
