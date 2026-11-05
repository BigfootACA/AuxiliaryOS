// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea EHCI host lifecycle and glue-owned port resources. */

#define TAG "chipidea-host"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/phy.h>
#include"../host/ehci.h"
#include"ci.h"
#include"udc.h"

struct ci_host{
	ci_hdrc*ci;
	ehci_controller ehci;
	phy*lane;
	regulator*vbus;
	bool phy_powered;
	bool vbus_on;
	bool active;
};

static int ci_host_phy_get(ci_hdrc*ci,phy**out){
	ci_host*h=ci?ci->host:NULL;
	int r;
	if(unlikely(!h||!out))RET(EINVAL);
	*out=h->lane;
	if(h->lane)return 0;
	errno=0;
	h->lane=phy_get_optional(ci->dev,"usb-phy");
	if(h->lane){
		*out=h->lane;
		return 0;
	}
	r=errno;
	errno=0;
	if(!r||r==ENOENT||r==ENODEV)return 0;
	return r;
}

int ci_host_phy_prepare(ci_hdrc*ci){
	phy*lane=NULL;
	return ci_host_phy_get(ci,&lane);
}

int ci_host_phy_power_on(ci_hdrc*ci){
	ci_host*h=ci?ci->host:NULL;
	phy*lane=NULL;
	int r;
	if(unlikely(!h))RET(EINVAL);
	if((r=ci_host_phy_get(ci,&lane)))return r;
	if(!lane)return 0;
	if(h->phy_powered)return 0;
	if((r=phy_init(lane)))return r;
	if((r=phy_power_on(lane))){
		phy_exit(lane);
		return r;
	}
	h->phy_powered=true;
	return 0;
}

void ci_host_phy_stop(ci_hdrc*ci){
	ci_host*h=ci?ci->host:NULL;
	if(!h||!h->lane||!h->phy_powered)return;
	phy_power_off(h->lane);
	phy_exit(h->lane);
	h->phy_powered=false;
}

int ci_host_phy_set_mode(ci_hdrc*ci,phy_mode mode){
	ci_host*h=ci?ci->host:NULL;
	if(!h||!h->lane||!h->phy_powered)return 0;
	return phy_set_mode(h->lane,mode,0);
}

int ci_host_vbus(ci_hdrc*ci,bool on){
	ci_host*h=ci?ci->host:NULL;
	int r;
	if(unlikely(!h))RET(EINVAL);
	if(!h->vbus){
		errno=0;
		h->vbus=regulator_get_optional(ci->dev,"vbus");
		if(!h->vbus){
			r=errno;
			errno=0;
			if(r==ENOENT||r==ENODEV)return 0;
			if(r)return r;
			return 0;
		}
	}
	if(h->vbus_on==on)return 0;
	if((r=on?regulator_enable(h->vbus):regulator_disable(h->vbus)))return r;
	h->vbus_on=on;
	return 0;
}

int ci_host_probe(device*dev,ci_hdrc*ci){
	ci_host*h;
	if(unlikely(!dev||!ci))RET(EINVAL);
	if(ci->host)RET(EEXIST);
	if(!(h=zalloc(sizeof(*h))))RET(ENOMEM);
	h->ci=ci;
	ci->host=h;
	return 0;
}

static int ci_host_reset_done(ehci_controller*ehci){
	ci_host*h=(ci_host*)((uint8_t*)ehci - offsetof(ci_host,ehci));
	int r;
	if(h->ci->reset_done&&(r=h->ci->reset_done(h->ci)))goto fail;
	if((r=ci_core_host_config(h->ci)))goto fail;
	return 0;
fail:
	ci_host_phy_stop(h->ci);
	return r;
}

int ci_host_start(ci_hdrc*ci){
	ci_host*h=ci?ci->host:NULL;
	volatile uint8_t*base;
	size_t length;
	const char*name;
	ehci_io io;
	int r;
	if(unlikely(!h||!ci->dev||!ci->base))RET(EINVAL);
	if(h->active)return 0;
	if(ci->base_length<=CI_CAP_OFFSET)RET(ERANGE);
	base=ci->base+CI_CAP_OFFSET;
	length=ci->base_length-CI_CAP_OFFSET;
	name=ci->dev->id[0]?ci->dev->id:"chipidea-host";
	if((r=ci_host_phy_prepare(ci)))return r;
	io=(ehci_io){.read32=ci->read32,.write32=ci->write32,.context=ci->io_context};
	if((r=ehci_controller_init(
		&h->ehci,ci->dev,NULL,(void*)base,length,name,
		false,false,true,false,ci_host_reset_done,&io
	)))goto fail;
	h->active=true;
	return 0;
fail:
	ci_host_phy_stop(ci);
	return r;
}

int ci_host_stop(ci_hdrc*ci){
	ci_host*h=ci?ci->host:NULL;
	int r;
	if(unlikely(!h))RET(EINVAL);
	if(!h->active){
		ci_host_phy_stop(ci);
		return 0;
	}
	if((r=ehci_controller_destroy(&h->ehci)))return r;
	h->active=false;
	ci_host_phy_stop(ci);
	return 0;
}

int ci_host_remove(device*dev,ci_hdrc*ci){
	ci_host*h=ci?ci->host:NULL;
	int r;
	(void)dev;
	if(!h)return 0;
	if((r=ci_host_stop(ci)))return r;
	if(h->lane){
		phy_put(h->lane);
		h->lane=NULL;
	}
	if(h->vbus){
		regulator_put(h->vbus);
		h->vbus=NULL;
	}
	ci->host=NULL;
	free(h);
	return 0;
}
