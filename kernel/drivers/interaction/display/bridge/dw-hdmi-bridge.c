/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Reusable Synopsys DesignWare HDMI transmitter core.
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include"dw-hdmi.h"

#define HDMI_IH_PHY_STAT0       0x0104
#define HDMI_IH_I2CMPHY_STAT0   0x0108
#define HDMI_IH_MUTE_PHY_STAT0  0x0184
#define HDMI_IH_MUTE_I2CMPHY_STAT0 0x0188
#define HDMI_IH_MUTE            0x01ff
#define HDMI_VP_PR_CD           0x0801
#define HDMI_VP_STUFF           0x0802
#define HDMI_VP_CONF            0x0804
#define HDMI_FC_INVIDCONF       0x1000
#define HDMI_FC_INHACTV0        0x1001
#define HDMI_FC_INHBLANK0       0x1003
#define HDMI_FC_INVACTV0        0x1005
#define HDMI_FC_INVBLANK        0x1007
#define HDMI_FC_HSYNCINDELAY0   0x1008
#define HDMI_FC_HSYNCINWIDTH0   0x100a
#define HDMI_FC_VSYNCINDELAY    0x100c
#define HDMI_FC_VSYNCINWIDTH    0x100d
#define HDMI_PHY_CONF0          0x3000
#define HDMI_PHY_TST0           0x3001
#define HDMI_PHY_STAT0          0x3004
#define HDMI_PHY_MASK0          0x3006
#define HDMI_PHY_I2CM_SLAVE_ADDR 0x3020
#define HDMI_PHY_I2CM_ADDRESS_ADDR 0x3021
#define HDMI_PHY_I2CM_DATAO_1_ADDR 0x3022
#define HDMI_PHY_I2CM_DATAO_0_ADDR 0x3023
#define HDMI_PHY_I2CM_OPERATION_ADDR 0x3026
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
#define HDMI_PHY_HPD            BIT(1)
#define HDMI_PHY_CONF0_GEN2_PDDQ BIT(4)
#define HDMI_PHY_CONF0_GEN2_TXPWRON BIT(3)
#define HDMI_PHY_TST0_TSTCLR    BIT(5)
#define HDMI_PHY_I2CM_WRITE     0x10

struct dw_hdmi{
	device*dev;
	uint8_t*base;
	size_t register_length;
	unsigned reg_stride;
	unsigned irq;
	display_output*output;
	display_encoder encoder;
	display_bridge bridge;
	display_connector connector;
	dw_hdmi_plat_data data;
	bool irq_registered;
	bool encoder_registered;
	bool bridge_registered;
	bool connector_registered;
	bool output_initialized;
	bool platform_enabled;
	bool phy_initialized;
	bool phy_powered;
};

static inline uint8_t dw_read(dw_hdmi*hdmi,unsigned reg){
	return mmio_read8(hdmi->base+(size_t)reg*hdmi->reg_stride);
}

static inline void dw_write(dw_hdmi*hdmi,unsigned reg,uint8_t value){
	mmio_write8(hdmi->base+(size_t)reg*hdmi->reg_stride,value);
}

static inline void dw_update(dw_hdmi*hdmi,unsigned reg,uint8_t mask,uint8_t value){
	dw_write(hdmi,reg,(dw_read(hdmi,reg)&~mask)|(value&mask));
}

static void dw_write16(dw_hdmi*hdmi,unsigned low,uint32_t value){
	dw_write(hdmi,low,(uint8_t)value);
	dw_write(hdmi,low+1,(uint8_t)(value>>8));
}

int dw_hdmi_phy_i2c_set_addr(dw_hdmi*hdmi,uint8_t address){
	if(unlikely(!hdmi))RET(EINVAL);
	dw_update(hdmi,HDMI_PHY_TST0,HDMI_PHY_TST0_TSTCLR,HDMI_PHY_TST0_TSTCLR);
	dw_write(hdmi,HDMI_PHY_I2CM_SLAVE_ADDR,address);
	dw_update(hdmi,HDMI_PHY_TST0,HDMI_PHY_TST0_TSTCLR,0);
	return 0;
}

int dw_hdmi_phy_i2c_write(dw_hdmi*hdmi,uint16_t data,uint8_t address){
	uint8_t status;
	if(unlikely(!hdmi))RET(EINVAL);
	dw_write(hdmi,HDMI_IH_I2CMPHY_STAT0,0xff);
	dw_write(hdmi,HDMI_PHY_I2CM_ADDRESS_ADDR,address);
	dw_write(hdmi,HDMI_PHY_I2CM_DATAO_1_ADDR,(uint8_t)(data>>8));
	dw_write(hdmi,HDMI_PHY_I2CM_DATAO_0_ADDR,(uint8_t)data);
	dw_write(hdmi,HDMI_PHY_I2CM_OPERATION_ADDR,HDMI_PHY_I2CM_WRITE);
	for(unsigned timeout=10000;timeout;timeout--){
		status=dw_read(hdmi,HDMI_IH_I2CMPHY_STAT0)&0x3;
		if(status){
			dw_write(hdmi,HDMI_IH_I2CMPHY_STAT0,status);
			return status&BIT(0)?EIO:0;
		}
		usleep(10);
	}
	RET(ETIMEDOUT);
}

void dw_hdmi_phy_gen2_pddq(dw_hdmi*hdmi,bool enable){
	if(hdmi)dw_update(hdmi,HDMI_PHY_CONF0,HDMI_PHY_CONF0_GEN2_PDDQ,enable?HDMI_PHY_CONF0_GEN2_PDDQ:0);
}

void dw_hdmi_phy_gen2_txpwron(dw_hdmi*hdmi,bool enable){
	if(hdmi)dw_update(hdmi,HDMI_PHY_CONF0,HDMI_PHY_CONF0_GEN2_TXPWRON,enable?HDMI_PHY_CONF0_GEN2_TXPWRON:0);
}

void dw_hdmi_phy_gen2_reset(dw_hdmi*hdmi){
	if(!hdmi)return;
	dw_write(hdmi,HDMI_MC_PHYRSTZ,1);
	dw_write(hdmi,HDMI_MC_PHYRSTZ,0);
}

static int dw_phy_i2c_set_addr(void*controller,uint8_t address){
	return dw_hdmi_phy_i2c_set_addr(controller,address);
}

static int dw_phy_i2c_write(void*controller,uint16_t data,uint8_t address){
	return dw_hdmi_phy_i2c_write(controller,data,address);
}

static void dw_phy_gen2_pddq(void*controller,bool enable){
	dw_hdmi_phy_gen2_pddq(controller,enable);
}

static void dw_phy_gen2_txpwron(void*controller,bool enable){
	dw_hdmi_phy_gen2_txpwron(controller,enable);
}

static void dw_phy_gen2_reset(void*controller){
	dw_hdmi_phy_gen2_reset(controller);
}

static const phy_hdmi_controller_ops dw_phy_controller_ops={
	.i2c_set_addr=dw_phy_i2c_set_addr,
	.i2c_write=dw_phy_i2c_write,
	.gen2_pddq=dw_phy_gen2_pddq,
	.gen2_txpwron=dw_phy_gen2_txpwron,
	.gen2_reset=dw_phy_gen2_reset,
};

static int dw_mode_valid(display_encoder*encoder,const display_timing*timing){
	dw_hdmi*hdmi=encoder?encoder->private:NULL;
	if(unlikely(!hdmi||!timing||timing->clock_khz<25000||timing->clock_khz>(hdmi->data.max_pixel_clock_khz?:165000)))RET(ERANGE);
	if(hdmi->data.mode_valid)
		return hdmi->data.mode_valid(hdmi->data.private,timing);
	return 0;
}

static int dw_encoder_enable(display_encoder*encoder,const display_timing*timing){
	dw_hdmi*hdmi=encoder?encoder->private:NULL;
	int r;
	if(unlikely(!hdmi||!timing))RET(EINVAL);
	if(hdmi->platform_enabled)return 0;
	if(hdmi->data.enable&&(r=hdmi->data.enable(hdmi->data.private,timing))!=0)
		return r;
	hdmi->platform_enabled=true;
	return 0;
}

static void dw_encoder_disable(display_encoder*encoder){
	dw_hdmi*hdmi=encoder?encoder->private:NULL;
	if(!hdmi||!hdmi->platform_enabled)return;
	if(hdmi->data.disable)hdmi->data.disable(hdmi->data.private);
	hdmi->platform_enabled=false;
}

static const display_encoder_ops dw_encoder_ops={
	.mode_valid=dw_mode_valid,
	.atomic_enable=dw_encoder_enable,
	.atomic_disable=dw_encoder_disable,
};

static int dw_bridge_valid(display_bridge*bridge,const display_timing*timing){
	dw_hdmi*hdmi=bridge?bridge->private:NULL;
	if(hdmi)
		return dw_mode_valid(&hdmi->encoder,timing);
	return EINVAL;
}

static int dw_bridge_pre_enable(display_bridge*bridge,const display_timing*timing){
	dw_hdmi*hdmi=bridge?bridge->private:NULL;
	phy_configure_opts_hdmi options;
	int r;
	if(unlikely(!hdmi||!timing||!hdmi->data.hdmi_phy))RET(EINVAL);
	if(!hdmi->phy_initialized){
		CHKRET(phy_init(hdmi->data.hdmi_phy));
		if((r=phy_set_mode(hdmi->data.hdmi_phy,PHY_MODE_HDMI,0))!=0){
			phy_exit(hdmi->data.hdmi_phy);
			return r;
		}
		hdmi->phy_initialized=true;
	}
	options=(phy_configure_opts_hdmi){
		.pixel_clock=(uint64_t)timing->clock_khz*1000U,
		.flags=timing->flags,
		.controller=hdmi,
		.controller_ops=&dw_phy_controller_ops,
	};
	if((r=phy_configure(hdmi->data.hdmi_phy,&options))!=0){
		phy_exit(hdmi->data.hdmi_phy);
		hdmi->phy_initialized=false;
		return r;
	}
	return 0;
}

static void dw_program_mode(dw_hdmi*hdmi,const display_timing*timing){
	uint32_t hblank=timing->htotal-timing->hdisplay;
	uint32_t vblank=timing->vtotal-timing->vdisplay;
	uint32_t hdelay=timing->hsync_start-timing->hdisplay;
	uint32_t vdelay=timing->vsync_start-timing->vdisplay;
	uint32_t hsync=timing->hsync_end-timing->hsync_start;
	uint32_t vsync=timing->vsync_end-timing->vsync_start;
	uint8_t conf=HDMI_FC_HDCP_KEEP_OUT|HDMI_FC_DE_POL_HIGH|
		HDMI_FC_VBLANK_HIGH;
	if(timing->flags&DISPLAY_TIMING_PHSYNC)conf|=HDMI_FC_HSYNC_POL_HIGH;
	if(timing->flags&DISPLAY_TIMING_PVSYNC)conf|=HDMI_FC_VSYNC_POL_HIGH;
	if(timing->flags&DISPLAY_TIMING_INTERLACE)conf|=HDMI_FC_INTERLACE;
	dw_write(hdmi,HDMI_FC_INVIDCONF,conf&~HDMI_FC_DVI_MODE);
	dw_write16(hdmi,HDMI_FC_INHACTV0,timing->hdisplay);
	dw_write16(hdmi,HDMI_FC_INHBLANK0,hblank);
	dw_write16(hdmi,HDMI_FC_INVACTV0,timing->vdisplay);
	dw_write(hdmi,HDMI_FC_INVBLANK,(uint8_t)vblank);
	dw_write16(hdmi,HDMI_FC_HSYNCINDELAY0,hdelay);
	dw_write16(hdmi,HDMI_FC_HSYNCINWIDTH0,hsync);
	dw_write(hdmi,HDMI_FC_VSYNCINDELAY,(uint8_t)vdelay);
	dw_write(hdmi,HDMI_FC_VSYNCINWIDTH,(uint8_t)vsync);
	dw_write(hdmi,HDMI_VP_PR_CD,0x40);
	dw_write(hdmi,HDMI_VP_STUFF,0x07);
	dw_write(hdmi,HDMI_VP_CONF,0x47);
	dw_write(hdmi,HDMI_MC_FLOWCTRL,0);
	dw_write(hdmi,HDMI_MC_CLKDIS,0x7c);
	dw_write(hdmi,HDMI_MC_SWRSTZREQ,0);
	dw_write(hdmi,HDMI_MC_PHYRSTZ,1);
}

static int dw_bridge_enable(display_bridge*bridge,const display_timing*timing){
	dw_hdmi*hdmi=bridge?bridge->private:NULL;
	int r;
	if(unlikely(!hdmi||!hdmi->phy_initialized||!hdmi->platform_enabled))
		RET(EINVAL);
	dw_program_mode(hdmi,timing);
	if((r=phy_power_on(hdmi->data.hdmi_phy))!=0)return r;
	hdmi->phy_powered=true;
	return 0;
}

static void dw_bridge_disable(display_bridge*bridge){
	dw_hdmi*hdmi=bridge?bridge->private:NULL;
	if(!hdmi)return;
	dw_write(hdmi,HDMI_MC_CLKDIS,0xff);
	if(hdmi->phy_powered){
		phy_power_off(hdmi->data.hdmi_phy);
		hdmi->phy_powered=false;
	}
}

static void dw_bridge_post_disable(display_bridge*bridge){
	dw_hdmi*hdmi=bridge?bridge->private:NULL;
	if(!hdmi||!hdmi->phy_initialized)return;
	phy_exit(hdmi->data.hdmi_phy);
	hdmi->phy_initialized=false;
}

static const display_bridge_ops dw_bridge_ops={
	.mode_valid=dw_bridge_valid,
	.atomic_pre_enable=dw_bridge_pre_enable,
	.atomic_enable=dw_bridge_enable,
	.atomic_disable=dw_bridge_disable,
	.atomic_post_disable=dw_bridge_post_disable,
};

static display_connector_status dw_detect(display_connector*connector){
	dw_hdmi*hdmi=connector?connector->private:NULL;
	if(!hdmi)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	return dw_read(hdmi,HDMI_PHY_STAT0)&HDMI_PHY_HPD?
		DISPLAY_CONNECTOR_STATUS_CONNECTED:DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
}

static int dw_get_modes(display_connector*connector,display_timing*timings,size_t capacity){
	(void)connector;
	(void)timings;
	(void)capacity;
	return 0;
}

static int dw_connector_valid(display_connector*connector,const display_timing*timing){
	dw_hdmi*hdmi=connector?connector->private:NULL;
	if(hdmi)
		return dw_mode_valid(&hdmi->encoder,timing);
	return EINVAL;
}

static const display_connector_ops dw_connector_ops={
	.detect=dw_detect,
	.get_modes=dw_get_modes,
	.mode_valid=dw_connector_valid,
};

static bool dw_irq(unsigned irq,void*arg){
	dw_hdmi*hdmi=arg;
	uint8_t status;
	(void)irq;
	if(unlikely(!hdmi))return false;
	status=dw_read(hdmi,HDMI_IH_PHY_STAT0);
	if(!status)return false;
	dw_write(hdmi,HDMI_IH_PHY_STAT0,status);
	return true;
}

int dw_hdmi_bind(
	dw_hdmi**controller,display_output*output,device*dev,
	void*registers,size_t register_length,unsigned irq,
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,
	const dw_hdmi_plat_data*data
){
	dw_hdmi*hdmi;
	const char*name;
	int r;
	if(controller)*controller=NULL;
	if(unlikely(!controller||!output||!dev||dev->data!=output||!registers||!pipeline||!plane||!crtc||!data||!data->hdmi_phy))RET(EINVAL);
	if(unlikely(!(hdmi=zalloc(sizeof(*hdmi)))))RET(ENOMEM);
	hdmi->dev=dev;
	hdmi->base=registers;
	hdmi->register_length=register_length;
	hdmi->reg_stride=data->reg_stride?:1U;
	if(unlikely(hdmi->reg_stride!=1U&&hdmi->reg_stride!=4U)){
		free(hdmi);
		RET(EINVAL);
	}
	if(unlikely((size_t)HDMI_MC_PHYRSTZ*hdmi->reg_stride>=register_length)){
		free(hdmi);
		RET(ENOSPC);
	}
	hdmi->irq=irq;
	hdmi->output=output;
	hdmi->data=*data;
	name=data->output_name?:"HDMI-A-1";
	hdmi->encoder=(display_encoder){
		.dev=dev,
		.name=name,
		.ops=&dw_encoder_ops,
		.type=DISPLAY_ENCODER_TMDS,
		.private=hdmi,
	};
	if((r=display_encoder_register(pipeline,&hdmi->encoder))!=0)goto fail;
	hdmi->encoder_registered=true;
	hdmi->encoder.possible_crtcs=BIT(crtc->index);
	crtc->possible_encoders|=BIT(hdmi->encoder.index);
	hdmi->bridge=(display_bridge){
		.dev=dev,
		.name="dw-hdmi",
		.ops=&dw_bridge_ops,
		.private=hdmi,
	};
	if((r=display_bridge_register(pipeline,&hdmi->bridge))!=0)goto fail;
	hdmi->bridge_registered=true;
	hdmi->connector=(display_connector){
		.dev=dev,
		.name=name,
		.ops=&dw_connector_ops,
		.type=DISPLAY_CONNECTOR_HDMIA,
		.bridge=&hdmi->bridge,
		.private=hdmi,
	};
	if((r=display_connector_register(pipeline,&hdmi->connector))!=0)goto fail;
	hdmi->connector_registered=true;
	if((r=irq_register(irq,dw_irq,hdmi,"dw-hdmi"))!=0)goto fail;
	hdmi->irq_registered=true;
	dw_write(hdmi,HDMI_IH_PHY_STAT0,0xff);
	dw_write(hdmi,HDMI_IH_I2CMPHY_STAT0,0xff);
	dw_write(hdmi,HDMI_IH_MUTE_PHY_STAT0,0);
	dw_write(hdmi,HDMI_IH_MUTE_I2CMPHY_STAT0,0);
	dw_write(hdmi,HDMI_PHY_MASK0,0);
	dw_write(hdmi,HDMI_IH_MUTE,0);
	irq_enable(irq);
	if((r=display_output_init(output,dev,pipeline,plane,crtc,&hdmi->encoder,&hdmi->connector,NULL,0))!=0)goto fail;
	hdmi->output_initialized=true;
	*controller=hdmi;
	return 0;
fail:
	/* display_output_init can populate output before a later setup failure. */
	{
		int err=r;
		if(output->pipeline){
			int cleanup=display_output_deinit(output);
			if(cleanup)return cleanup;
		}
		hdmi->output_initialized=false;
		if(hdmi->connector_registered){
			(void)display_connector_unregister(&hdmi->connector);
			hdmi->connector_registered=false;
		}
		if(hdmi->bridge_registered){
			(void)display_bridge_unregister(&hdmi->bridge);
			hdmi->bridge_registered=false;
		}
		if(hdmi->encoder_registered){
			(void)display_encoder_unregister(&hdmi->encoder);
			hdmi->encoder_registered=false;
		}
		if(hdmi->irq_registered){
			irq_disable(irq);
			(void)irq_unregister_handler(irq,dw_irq,hdmi);
			hdmi->irq_registered=false;
		}
		free(hdmi);
		return err;
	}
}

int dw_hdmi_unbind(dw_hdmi*hdmi){
	int r;
	if(unlikely(!hdmi))return EINVAL;
	if(hdmi->output_initialized){
		if((r=display_output_deinit(hdmi->output))!=0)return r;
		hdmi->output_initialized=false;
	}
	if(hdmi->connector_registered){
		if((r=display_connector_unregister(&hdmi->connector))!=0)return r;
		hdmi->connector_registered=false;
	}
	if(hdmi->bridge_registered){
		if((r=display_bridge_unregister(&hdmi->bridge))!=0)return r;
		hdmi->bridge_registered=false;
	}
	if(hdmi->encoder_registered){
		if((r=display_encoder_unregister(&hdmi->encoder))!=0)return r;
		hdmi->encoder_registered=false;
	}
	if(hdmi->irq_registered){
		irq_disable(hdmi->irq);
		if((r=irq_unregister_handler(hdmi->irq,dw_irq,hdmi))!=0){
			irq_enable(hdmi->irq);
			return r;
		}
		hdmi->irq_registered=false;
	}
	free(hdmi);
	return 0;
}
