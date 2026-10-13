/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Allwinner USB2 PHY support, adapted from Linux phy-sun4i-usb.
 */

#define TAG "allwinner-usb2phy"
#include"allwinner-usb2-internal.h"

device_mem*sunxi_usb2_named_resource(device*dev,const char*name,unsigned fallback){
	fdt tree=of_node_get_fdt(&dev->of);
	device_mem*resource=dev->res;
	int index=-1;
	if(tree&&fdt_getprop(tree,dev->of.node,"reg-names",NULL)){
		index=fdt_stringlist_search(tree,dev->of.node,"reg-names",name);
		if(index<0)return NULL;
	}else index=(int)fallback;
	while(resource&&index-->0)resource=resource->next;
	return resource;
}

static uint32_t sunxi_usb2_readl(sunxi_usb2_phy*usb,unsigned offset){
	return mmio_read32(usb->base+offset);
}

static void sunxi_usb2_writel(sunxi_usb2_phy*usb,unsigned offset,uint32_t value){
	mmio_write32(usb->base+offset,value);
}

static void sunxi_usb2_update_iscr(sunxi_usb2_phy*usb,uint32_t clear,uint32_t set){
	uintn_t flags=spinlock_lock_irqsave(&usb->register_lock);
	uint32_t value=sunxi_usb2_readl(usb,SUNXI_USB_ISCR);
	value=(value&~clear)|set;
	sunxi_usb2_writel(usb,SUNXI_USB_ISCR,value);
	spinlock_unlock_irqrestore(&usb->register_lock,flags);
}

static void sunxi_usb2_phy_write(sunxi_usb2_lane*lane,unsigned address,uint32_t data,unsigned bits){
	sunxi_usb2_phy*usb=lane->parent;
	uint8_t*control=usb->base+usb->cfg->phyctl_offset;
	uint32_t select=BIT(lane->index*2U),value;
	uintn_t flags=spinlock_lock_irqsave(&usb->register_lock);
	if(usb->cfg->phyctl_offset==SUNXI_USB_PHYCTL_A33)mmio_write32(control,0);
	for(unsigned bit=0;bit<bits;bit++){
		value=mmio_read32(control);
		value=(value&~(0xffU<<8))|((address+bit)<<8);
		mmio_write32(control,value);
		value=mmio_read8(control);
		if(data&BIT(bit))value|=SUNXI_USB_PHYCTL_DATA;
		else value&=~SUNXI_USB_PHYCTL_DATA;
		value&=~select;
		mmio_write8(control,(uint8_t)value);
		mmio_write8(control,(uint8_t)(value|select));
		mmio_write8(control,(uint8_t)value);
	}
	spinlock_unlock_irqrestore(&usb->register_lock,flags);
}

static void sunxi_usb2_passby(sunxi_usb2_lane*lane,bool enable){
	sunxi_usb2_phy*usb=lane->parent;
	uint32_t bits,value;
	if(!lane->pmu)return;
	bits=SUNXI_USB_AHB_ICHR8_EN|SUNXI_USB_AHB_INCR4_BURST_EN|
		SUNXI_USB_AHB_INCRX_ALIGN_EN|SUNXI_USB_ULPI_BYPASS_EN;
	if(usb->cfg->hsic_index>0&&lane->index==(unsigned)usb->cfg->hsic_index)
		bits|=SUNXI_USB_EHCI_HS_FORCE|SUNXI_USB_HSIC_CONNECT_INT|
			SUNXI_USB_HSIC;
	value=mmio_read32(lane->pmu);
	mmio_write32(lane->pmu,enable?value|bits:value&~bits);
}

static int sunxi_usb2_gpio_value(gpio_desc*gpio,int fallback){
	int value;
	if(!gpio)return fallback;
	value=gpiod_get_value(gpio);
	return value==0||value==1?value:fallback;
}

static int sunxi_usb2_id(sunxi_usb2_phy*usb){
	switch(usb->requested_mode){
		case PHY_MODE_USB_HOST:
		case PHY_MODE_USB_HOST_LS:
		case PHY_MODE_USB_HOST_FS:
		case PHY_MODE_USB_HOST_HS:return 0;
		case PHY_MODE_USB_DEVICE:
		case PHY_MODE_USB_DEVICE_LS:
		case PHY_MODE_USB_DEVICE_FS:
		case PHY_MODE_USB_DEVICE_HS:return 1;
		default:return sunxi_usb2_gpio_value(usb->id_gpio,1);
	}
}

static int sunxi_usb2_vbus(sunxi_usb2_phy*usb){
	return sunxi_usb2_gpio_value(usb->vbus_gpio,1);
}

static void sunxi_usb2_update_phy0(sunxi_usb2_phy*usb){
	sunxi_usb2_lane*lane=&usb->lanes[0];
	uint32_t clear=SUNXI_USB_ISCR_FORCE_ID_MASK|
		SUNXI_USB_ISCR_FORCE_VBUS_MASK;
	uint32_t set=sunxi_usb2_id(usb)?SUNXI_USB_ISCR_FORCE_ID_HIGH:
		SUNXI_USB_ISCR_FORCE_ID_LOW;
	if(sunxi_usb2_vbus(usb))set|=SUNXI_USB_ISCR_FORCE_VBUS_HIGH;
	else set|=SUNXI_USB_ISCR_FORCE_VBUS_LOW;
	sunxi_usb2_update_iscr(usb,clear,set);
	if(lane->resources_on)sunxi_usb2_passby(lane,sunxi_usb2_id(usb)==0);
	if(usb->cfg->phy0_dual_route&&lane->resources_on){
		uint32_t value=sunxi_usb2_readl(usb,SUNXI_USB_OTGCTL);
		if(sunxi_usb2_id(usb))value|=SUNXI_USB_OTGCTL_ROUTE_MUSB;
		else value&=~SUNXI_USB_OTGCTL_ROUTE_MUSB;
		sunxi_usb2_writel(usb,SUNXI_USB_OTGCTL,value);
	}
}

static int sunxi_usb2_lane_resources_get(sunxi_usb2_lane*lane){
	int r;
	if((r=mutex_lock(&lane->parent->resource_lock))!=0)return r;
	if(lane->resource_users++){
		mutex_unlock(&lane->parent->resource_lock);
		return 0;
	}
	if((r=clk_prepare_enable(lane->clock))!=0)goto fail_count;
	if(lane->clock2&&(r=clk_prepare_enable(lane->clock2))!=0)
		goto fail_clock;
	if((r=reset_control_deassert(lane->reset))!=0)goto fail_clock2;
	lane->resources_on=true;
	mutex_unlock(&lane->parent->resource_lock);
	return 0;
fail_clock2:
	if(lane->clock2)clk_disable_unprepare(lane->clock2);
fail_clock:
	clk_disable_unprepare(lane->clock);
fail_count:
	lane->resource_users=0;
	mutex_unlock(&lane->parent->resource_lock);
	return r;
}

int sunxi_usb2_lane_resources_release(sunxi_usb2_lane*lane){
	int r;
	if(unlikely(!lane||!lane->parent))return EINVAL;
	if((r=mutex_lock_uninterruptible(&lane->parent->resource_lock))!=0)return r;
	if(!lane->resource_users){
		mutex_unlock(&lane->parent->resource_lock);
		return 0;
	}
	if(lane->resource_users>1U){
		lane->resource_users--;
		mutex_unlock(&lane->parent->resource_lock);
		return 0;
	}
	if((r=reset_control_assert(lane->reset))!=0){
		mutex_unlock(&lane->parent->resource_lock);
		return r;
	}
	lane->resource_users=0;
	lane->resources_on=false;
	if(lane->clock2)clk_disable_unprepare(lane->clock2);
	clk_disable_unprepare(lane->clock);
	mutex_unlock(&lane->parent->resource_lock);
	return 0;
}

static int sunxi_usb2_lane_init(phy*generic){
	sunxi_usb2_lane*lane=generic?generic->private:NULL;
	sunxi_usb2_phy*usb=lane?lane->parent:NULL;
	sunxi_usb2_lane*helper=NULL;
	uint32_t value;
	int cleanup,r;
	if(unlikely(!usb||lane->index>=SUNXI_USB_MAX_PHYS))RET(EINVAL);
	if((r=sunxi_usb2_lane_resources_get(lane))!=0)return r;
	if(usb->cfg->needs_phy2_siddq&&lane->index!=2U){
		helper=&usb->lanes[2];
		if(!usb->phys[2]){
			r=ENODEV;
			goto fail_lane;
		}
		if((r=sunxi_usb2_lane_resources_get(helper))!=0)goto fail_lane;
		if(helper->pmu&&usb->cfg->hci_phy_ctl_clear){
			value=mmio_read32(helper->pmu+SUNXI_USB_HCI_PHY_CTL);
			mmio_write32(helper->pmu+SUNXI_USB_HCI_PHY_CTL,value&~usb->cfg->hci_phy_ctl_clear);
		}
	}
	if(lane->pmu&&usb->cfg->hci_phy_ctl_clear){
		value=mmio_read32(lane->pmu+SUNXI_USB_HCI_PHY_CTL);
		mmio_write32(lane->pmu+SUNXI_USB_HCI_PHY_CTL,value&~usb->cfg->hci_phy_ctl_clear);
	}
	if(usb->cfg->siddq_in_base){
		if(!lane->index){
			value=sunxi_usb2_readl(usb,usb->cfg->phyctl_offset);
			value|=SUNXI_USB_PHY_CTL_VBUSVLDEXT;
			value&=~SUNXI_USB_PHY_CTL_SIDDQ;
			sunxi_usb2_writel(usb,usb->cfg->phyctl_offset,value);
		}
	}else{
		if(!lane->index)sunxi_usb2_phy_write(lane,SUNXI_USB_PHY_RES45_CAL_EN,1,1);
		sunxi_usb2_phy_write(lane,SUNXI_USB_PHY_TX_AMPLITUDE,0x14,5);
		sunxi_usb2_phy_write(lane,SUNXI_USB_PHY_DISCON_THRESHOLD,usb->cfg->disc_threshold,2);
	}
	sunxi_usb2_passby(lane,true);
	if(!lane->index){
		sunxi_usb2_update_iscr(usb,0,SUNXI_USB_ISCR_DPDM_PULLUP_EN|SUNXI_USB_ISCR_ID_PULLUP_EN);
		sunxi_usb2_update_phy0(usb);
	}
	return 0;
fail_lane:
	cleanup=sunxi_usb2_lane_resources_release(lane);
	return cleanup?:r;
}

static void sunxi_usb2_lane_exit(phy*generic){
	sunxi_usb2_lane*lane=generic?generic->private:NULL;
	sunxi_usb2_phy*usb=lane?lane->parent:NULL;
	if(!usb)return;
	if(!lane->index){
		if(usb->cfg->siddq_in_base){
			uint32_t value=sunxi_usb2_readl(usb,usb->cfg->phyctl_offset);
			sunxi_usb2_writel(usb,usb->cfg->phyctl_offset,value|SUNXI_USB_PHY_CTL_SIDDQ);
		}
		sunxi_usb2_update_iscr(usb,SUNXI_USB_ISCR_DPDM_PULLUP_EN|SUNXI_USB_ISCR_ID_PULLUP_EN,0);
	}
	sunxi_usb2_passby(lane,false);
	if(usb->cfg->needs_phy2_siddq&&lane->index!=2U&&usb->phys[2])
		(void)sunxi_usb2_lane_resources_release(&usb->lanes[2]);
	(void)sunxi_usb2_lane_resources_release(lane);
}

static int sunxi_usb2_lane_power_on(phy*generic){
	sunxi_usb2_lane*lane=generic?generic->private:NULL;
	sunxi_usb2_phy*usb=lane?lane->parent:NULL;
	int r;
	if(unlikely(!usb))RET(EINVAL);
	if(!lane->vbus||lane->vbus_on)return 0;
	if(!lane->index&&sunxi_usb2_id(usb)!=0)return 0;
	if(!lane->index&&usb->vbus_gpio&&sunxi_usb2_vbus(usb))return 0;
	if((r=regulator_enable(lane->vbus))!=0)return r;
	lane->vbus_on=true;
	return 0;
}

int sunxi_usb2_lane_vbus_disable(sunxi_usb2_lane*lane){
	int r;
	if(unlikely(!lane))return EINVAL;
	if(!lane->vbus||!lane->vbus_on)return 0;
	r=regulator_disable(lane->vbus);
	if(!r)lane->vbus_on=false;
	return r;
}

static void sunxi_usb2_lane_power_off(phy*generic){
	sunxi_usb2_lane*lane=generic?generic->private:NULL;
	if(lane)(void)sunxi_usb2_lane_vbus_disable(lane);
}

static int sunxi_usb2_lane_set_mode(phy*generic,phy_mode mode,unsigned submode){
	sunxi_usb2_lane*lane=generic?generic->private:NULL;
	sunxi_usb2_phy*usb=lane?lane->parent:NULL;
	phy_mode old_mode;
	bool valid_mode;
	bool host;
	int r;
	(void)submode;
	if(unlikely(!usb))RET(EINVAL);
	if(lane->index){
		if(mode<PHY_MODE_USB_HOST||mode>PHY_MODE_USB_HOST_SS)RET(EINVAL);
		return 0;
	}
	valid_mode=(mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_HOST_SS)||
		(mode>=PHY_MODE_USB_DEVICE&&mode<=PHY_MODE_USB_DEVICE_SS)||mode==PHY_MODE_USB_OTG;
	if(!valid_mode)RET(EINVAL);
	old_mode=usb->requested_mode,usb->requested_mode=mode;
	if(lane->resources_on)sunxi_usb2_update_phy0(usb);
	host=sunxi_usb2_id(usb)==0;
	if(!lane->vbus||!generic->power_count)return 0;
	if(host&&!lane->vbus_on&&(!usb->vbus_gpio||!sunxi_usb2_vbus(usb))){
		if((r=regulator_enable(lane->vbus))!=0)goto rollback;
		lane->vbus_on=true;
	}else if(!host&&lane->vbus_on){
		if((r=regulator_disable(lane->vbus))!=0)goto rollback;
		lane->vbus_on=false;
	}
	return 0;
rollback:
	usb->requested_mode=old_mode;
	if(lane->resources_on)sunxi_usb2_update_phy0(usb);
	return r;
}

const phy_ops sunxi_usb2_ops={
	.init=sunxi_usb2_lane_init,
	.exit=sunxi_usb2_lane_exit,
	.power_on=sunxi_usb2_lane_power_on,
	.power_off=sunxi_usb2_lane_power_off,
	.set_mode=sunxi_usb2_lane_set_mode,
};

int sunxi_usb2_phy_set_squelch(phy*generic,bool enabled){
	sunxi_usb2_lane*lane=generic?generic->private:NULL;
	if(unlikely(!lane||!lane->parent||!lane->resources_on))RET(EINVAL);
	sunxi_usb2_phy_write(lane,SUNXI_USB_PHY_SQUELCH_DETECT,enabled?0U:2U,2);
	return 0;
}

int sunxi_usb2_phy_detect_mode(phy*generic,phy_mode*mode,bool*vbus){
	sunxi_usb2_lane*lane=generic?generic->private:NULL;
	sunxi_usb2_phy*usb=lane?lane->parent:NULL;
	int id;
	if(unlikely(!usb||lane->index||!mode))RET(EINVAL);
	id=sunxi_usb2_gpio_value(usb->id_gpio,-1);
	if(id<0)id=sunxi_usb2_id(usb);
	*mode=id?PHY_MODE_USB_DEVICE:PHY_MODE_USB_HOST;
	if(vbus)*vbus=sunxi_usb2_vbus(usb)!=0;
	return 0;
}

phy*sunxi_usb2_xlate(phy_provider*provider,const uint32_t*args,unsigned count){
	if(unlikely(!provider||!args||count!=1U||args[0]>=provider->count||!provider->phys[args[0]])){
		SETERR(ENODEV);
		return NULL;
	}
	return provider->phys[args[0]];
}
