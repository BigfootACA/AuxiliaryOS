/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synopsys DW-HDMI glue for Allwinner H3, adapted from Linux dw-hdmi.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/drm.h>
#include<kernel/irq.h>
#include<kernel/phy.h>
#include<kernel/reset.h>
#include<kernel/driver/clock.h>
#include"sun4i.h"

#define HDMI_IH_PHY_STAT0       0x0104
#define HDMI_IH_MUTE_PHY_STAT0  0x0184
#define HDMI_IH_MUTE            0x01ff
#define HDMI_VP_PR_CD           0x0801
#define HDMI_VP_STUFF           0x0802
#define HDMI_VP_CONF            0x0804
#define HDMI_FC_INVIDCONF       0x1000
#define HDMI_FC_INHACTV0        0x1001
#define HDMI_FC_INHACTV1        0x1002
#define HDMI_FC_INHBLANK0       0x1003
#define HDMI_FC_INHBLANK1       0x1004
#define HDMI_FC_INVACTV0        0x1005
#define HDMI_FC_INVACTV1        0x1006
#define HDMI_FC_INVBLANK        0x1007
#define HDMI_FC_HSYNCINDELAY0   0x1008
#define HDMI_FC_HSYNCINDELAY1   0x1009
#define HDMI_FC_HSYNCINWIDTH0   0x100a
#define HDMI_FC_HSYNCINWIDTH1   0x100b
#define HDMI_FC_VSYNCINDELAY    0x100c
#define HDMI_FC_VSYNCINWIDTH    0x100d
#define HDMI_MC_CLKDIS          0x4001
#define HDMI_MC_SWRSTZREQ       0x4002
#define HDMI_MC_FLOWCTRL        0x4004
#define HDMI_MC_PHYRSTZ         0x4005
#define HDMI_FC_HDCP_KEEP_OUT   BIT(7)
#define HDMI_FC_VSYNC_POL_HIGH  BIT(6)
#define HDMI_FC_HSYNC_POL_HIGH  BIT(5)
#define HDMI_FC_DE_POL_HIGH     BIT(4)
#define HDMI_FC_DVI_MODE        BIT(3)
#define HDMI_FC_VBLANK_HIGH     BIT(1)
#define HDMI_FC_INTERLACE       BIT(0)

typedef struct sun8i_dw_hdmi{
	/* Must remain first: display core treats device::data as display_device. */
	drm_output output;
	device*dev;
	uint8_t*base;
	clk*iahb,*isfr,*tmds;
	reset_control*reset;
	phy*phy;
	unsigned irq;
	drm_encoder encoder;
	drm_bridge bridge;
	drm_connector connector;
	sun4i_drm*master;
	bool clocks_on,phy_ready;
}sun8i_dw_hdmi;

static inline void hdmi_write(sun8i_dw_hdmi*h,unsigned reg,uint8_t value){
	mmio_write8(h->base+reg,value);
}

static inline uint8_t hdmi_read(sun8i_dw_hdmi*h,unsigned reg){
	return mmio_read8(h->base+reg);
}

static void hdmi_write16(sun8i_dw_hdmi*h,unsigned low,uint32_t value){
	hdmi_write(h,low,(uint8_t)value),hdmi_write(h,low+1,(uint8_t)(value>>8));
}

static int sun8i_hdmi_mode_valid(drm_encoder*encoder,const drm_mode*mode){
	(void)encoder;
	if(unlikely(!mode||mode->clock_khz<25000||mode->clock_khz>165000))
		RET(ERANGE);
	return 0;
}

static int sun8i_encoder_enable(drm_encoder*encoder,const drm_mode*mode){
	sun8i_dw_hdmi*h=encoder?encoder->private:NULL;
	int r;
	if(unlikely(!h||!mode))RET(EINVAL);
	if(h->clocks_on)return 0;
	CHKRET(reset_control_deassert(h->reset));
	if((r=clk_prepare_enable(h->iahb))!=0)return r;
	if((r=clk_prepare_enable(h->isfr))!=0)goto fail_iahb;
	if((r=clk_prepare_enable(h->tmds))!=0)goto fail_isfr;
	(void)clk_set_rate(h->tmds,(uint64_t)mode->clock_khz*1000U);
	h->clocks_on=true;
	return 0;
fail_isfr:
	clk_disable_unprepare(h->isfr);
fail_iahb:
	clk_disable_unprepare(h->iahb);
	return r;
}

static void sun8i_encoder_disable(drm_encoder*encoder){
	sun8i_dw_hdmi*h=encoder?encoder->private:NULL;
	if(!h||!h->clocks_on)return;
	clk_disable_unprepare(h->tmds),clk_disable_unprepare(h->isfr);
	clk_disable_unprepare(h->iahb),h->clocks_on=false;
}

static const drm_encoder_ops sun8i_encoder_ops={
	.mode_valid=sun8i_hdmi_mode_valid,.atomic_enable=sun8i_encoder_enable,
	.atomic_disable=sun8i_encoder_disable,
};

static int sun8i_bridge_mode_valid(drm_bridge*bridge,const drm_mode*mode){
	(void)bridge;
	return sun8i_hdmi_mode_valid(NULL,mode);
}

static int sun8i_bridge_pre_enable(drm_bridge*bridge,const drm_mode*mode){
	sun8i_dw_hdmi*h=bridge?bridge->private:NULL;
	drm_phy_configure_opts_hdmi opts;
	int r;
	if(unlikely(!h||!h->phy||!mode))RET(EINVAL);
	if(!h->phy_ready){
		CHKRET(phy_init(h->phy));
		if((r=phy_set_mode(h->phy,PHY_MODE_HDMI,0))!=0)goto fail_exit;
		h->phy_ready=true;
	}
	opts=(drm_phy_configure_opts_hdmi){
		.pixel_clock=(uint64_t)mode->clock_khz*1000U,.flags=mode->flags,
	};
	if((r=phy_configure(h->phy,&opts))!=0)goto fail_exit;
	return 0;
fail_exit:
	phy_exit(h->phy),h->phy_ready=false;
	return r;
}

static void sun8i_hdmi_program(sun8i_dw_hdmi*h,const drm_mode*m){
	uint32_t hblank=m->htotal-m->hdisplay,vblank=m->vtotal-m->vdisplay;
	uint32_t hdelay=m->hsync_start-m->hdisplay;
	uint32_t vdelay=m->vsync_start-m->vdisplay;
	uint32_t hsync=m->hsync_end-m->hsync_start;
	uint32_t vsync=m->vsync_end-m->vsync_start;
	uint8_t conf=HDMI_FC_HDCP_KEEP_OUT|HDMI_FC_DE_POL_HIGH|
		HDMI_FC_VBLANK_HIGH;
	if(m->flags&DRM_MODE_PHSYNC)conf|=HDMI_FC_HSYNC_POL_HIGH;
	if(m->flags&DRM_MODE_PVSYNC)conf|=HDMI_FC_VSYNC_POL_HIGH;
	if(m->flags&DRM_MODE_INTERLACE)conf|=HDMI_FC_INTERLACE;
	hdmi_write(h,HDMI_FC_INVIDCONF,conf&~HDMI_FC_DVI_MODE);
	hdmi_write16(h,HDMI_FC_INHACTV0,m->hdisplay);
	hdmi_write16(h,HDMI_FC_INHBLANK0,hblank);
	hdmi_write16(h,HDMI_FC_INVACTV0,m->vdisplay);
	hdmi_write(h,HDMI_FC_INVBLANK,(uint8_t)vblank);
	hdmi_write16(h,HDMI_FC_HSYNCINDELAY0,hdelay);
	hdmi_write16(h,HDMI_FC_HSYNCINWIDTH0,hsync);
	hdmi_write(h,HDMI_FC_VSYNCINDELAY,(uint8_t)vdelay);
	hdmi_write(h,HDMI_FC_VSYNCINWIDTH,(uint8_t)vsync);
	hdmi_write(h,HDMI_VP_PR_CD,0x40);
	hdmi_write(h,HDMI_VP_STUFF,0x07);
	hdmi_write(h,HDMI_VP_CONF,0x47);
	hdmi_write(h,HDMI_MC_FLOWCTRL,0);
	hdmi_write(h,HDMI_MC_CLKDIS,0x7c);
	hdmi_write(h,HDMI_MC_SWRSTZREQ,0);
	hdmi_write(h,HDMI_MC_PHYRSTZ,1);
}

static int sun8i_bridge_enable(drm_bridge*bridge,const drm_mode*mode){
	sun8i_dw_hdmi*h=bridge?bridge->private:NULL;
	if(unlikely(!h||!h->phy_ready||!h->clocks_on))RET(EINVAL);
	sun8i_hdmi_program(h,mode);
	return phy_power_on(h->phy);
}

static void sun8i_bridge_disable(drm_bridge*bridge){
	sun8i_dw_hdmi*h=bridge?bridge->private:NULL;
	if(!h)return;
	if(h->clocks_on)hdmi_write(h,HDMI_MC_CLKDIS,0xff);
	if(h->phy_ready)phy_power_off(h->phy);
}

static void sun8i_bridge_post_disable(drm_bridge*bridge){
	sun8i_dw_hdmi*h=bridge?bridge->private:NULL;
	if(!h||!h->phy_ready)return;
	phy_exit(h->phy),h->phy_ready=false;
}

static const drm_bridge_ops sun8i_bridge_ops={
	.mode_valid=sun8i_bridge_mode_valid,
	.atomic_pre_enable=sun8i_bridge_pre_enable,
	.atomic_enable=sun8i_bridge_enable,.atomic_disable=sun8i_bridge_disable,
	.atomic_post_disable=sun8i_bridge_post_disable,
};

static drm_connector_status sun8i_connector_detect(drm_connector*connector){
	(void)connector;
	return DRM_CONNECTOR_STATUS_UNKNOWN;
}

static int sun8i_connector_modes(drm_connector*connector,drm_mode*modes,
	size_t capacity
){
	(void)connector;(void)modes;(void)capacity;
	return 0;
}

static int sun8i_connector_mode_valid(drm_connector*connector,
	const drm_mode*mode
){
	(void)connector;
	return sun8i_hdmi_mode_valid(NULL,mode);
}

static const drm_connector_ops sun8i_connector_ops={
	.detect=sun8i_connector_detect,.get_modes=sun8i_connector_modes,
	.mode_valid=sun8i_connector_mode_valid,
};

static bool sun8i_hdmi_irq(unsigned irq,void*arg){
	sun8i_dw_hdmi*h=arg;
	uint8_t status;
	(void)irq;
	if(unlikely(!h))return false;
	status=hdmi_read(h,HDMI_IH_PHY_STAT0);
	if(!status)return false;
	hdmi_write(h,HDMI_IH_PHY_STAT0,status);
	return true;
}

static int sun8i_dw_hdmi_probe(device*dev){
	sun8i_dw_hdmi*h;
	sun4i_drm*master;
	drm_crtc*crtc;
	drm_plane*plane;
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!dev||!(h=dev->data)||!dev->res||dev->res->length<0x5000))
		RET(ENODEV);
	if(!(master=sun4i_drm_get())||!(crtc=sun4i_tcon_crtc(sun4i_tcon_get()))||
	   !(plane=sun8i_mixer_plane(sun8i_mixer_get())))RET(EPROBE_DEFER);
	h->dev=dev,h->base=(uint8_t*)(uintptr_t)dev->res->base,h->master=master;
	h->iahb=clk_get(dev,"iahb"),h->isfr=clk_get(dev,"isfr");
	h->tmds=clk_get(dev,"tmds");
	if(!h->iahb||!h->isfr||!h->tmds)RET(errno?:EPROBE_DEFER);
	h->reset=reset_control_get(dev,"ctrl");
	if(!h->reset)RET(errno?:EPROBE_DEFER);
	h->phy=phy_get(dev,"phy");
	if(!h->phy)RET(errno?:EPROBE_DEFER);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)return r;
	h->encoder=(drm_encoder){.dev=dev,.name="sun8i-hdmi-encoder",
		.ops=&sun8i_encoder_ops,.type=DRM_ENCODER_TMDS,.private=h};
	CHKRET(drm_encoder_register(&master->drm,&h->encoder));
	h->encoder.possible_crtcs=BIT(crtc->index);
	crtc->possible_encoders|=BIT(h->encoder.index);
	h->bridge=(drm_bridge){.dev=dev,.name="dw-hdmi",
		.ops=&sun8i_bridge_ops,.private=h};
	CHKRET(drm_bridge_register(&master->drm,&h->bridge));
	h->connector=(drm_connector){.dev=dev,.name="HDMI-A-1",
		.ops=&sun8i_connector_ops,.type=DRM_CONNECTOR_HDMIA,
		.bridge=&h->bridge,.private=h};
	CHKRET(drm_connector_register(&master->drm,&h->connector));
	if((r=irq_register(irq,sun8i_hdmi_irq,h,"sun8i-hdmi"))!=0)return r;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	h->irq=irq;
	hdmi_write(h,HDMI_IH_PHY_STAT0,0xff);
	hdmi_write(h,HDMI_IH_MUTE_PHY_STAT0,0);
	hdmi_write(h,HDMI_IH_MUTE,0);
	irq_enable(irq);
	CHKRET(drm_output_init(&h->output,dev,&master->drm,plane,crtc,
		&h->encoder,&h->connector,NULL,0));
	dev_info(dev,"DW-HDMI output HDMI-A-1 on IRQ %u",irq);
	return 0;
}

static const of_match sun8i_dw_hdmi_of_match[]={
	{"allwinner,sun8i-h3-dw-hdmi",NULL},
	{"allwinner,sun8i-a83t-dw-hdmi",NULL},
	{NULL,NULL},
};

static display_driver sun8i_dw_hdmi_driver={
	.driver={
		.id="sun8i-dw-hdmi",.name="Allwinner DW-HDMI",
		.type=DRIVER_DISPLAY,.data_size=sizeof(sun8i_dw_hdmi),
		.probe=sun8i_dw_hdmi_probe,.of=(of_match*)sun8i_dw_hdmi_of_match,
		.features={.mmio=true,.translatable=true,.irq=true,.console=true},
	},
	.ops=&drm_display_ops,
};

REGISTER_DRIVER(sun8i_dw_hdmi_driver);
