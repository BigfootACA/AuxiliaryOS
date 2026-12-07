/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Reusable Synopsys DesignWare MIPI-DSI controller programming. */

#define TAG "dw-mipi-dsi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include"dw-mipi-dsi-internal.h"

static void dw_set_mode(dw_mipi_dsi*dsi,bool video){
	uint32_t value=DSI_PHY_TXREQUESTCLKHS;
	dw_write(dsi,DSI_PWR_UP,0);
	if(video)dw_write(dsi,DSI_MODE_CFG,0);
	else dw_write(dsi,DSI_MODE_CFG,DSI_ENABLE_CMD_MODE);
	if(dsi->mode_flags&MIPI_DSI_CLOCK_NON_CONTINUOUS)value|=DSI_AUTO_CLKLANE_CTRL;
	dw_write(dsi,DSI_LPCLK_CTRL,value);
	dw_write(dsi,DSI_PWR_UP,DSI_POWERUP);
}

static uint32_t dw_hcomponent_cycles(dw_mipi_dsi*dsi,const display_timing*mode,uint32_t component){
	uint64_t value;
	uint32_t minimum=(const uint32_t[]){10,5,4,3}[dsi->lanes-1U];
	if(dsi->mode_flags&MIPI_DSI_MODE_VIDEO_BURST)
		value=((uint64_t)component*dsi->lane_mbps*1000U+(uint64_t)mode->clock_khz*8U-1U)/((uint64_t)mode->clock_khz*8U);
	else value=((uint64_t)component*dw_format_bpp(dsi->format)+
		(uint64_t)dsi->lanes*8U-1U)/((uint64_t)dsi->lanes*8U);
	return (uint32_t)MAX(MIN(value,UINT32_MAX),(uint64_t)minimum);
}

static int dw_program_controller(dw_mipi_dsi*dsi,const display_timing*mode){
	const dw_mipi_dsi_phy_ops*ops=dsi->data.phy_ops;
	dw_mipi_dsi_dphy_timing phy_timing;
	uint32_t color,polarity=0,video=DSI_ENABLE_LOW_POWER;
	uint32_t phy_value;
	uint32_t hsa=mode->hsync_end-mode->hsync_start;
	uint32_t hbp=mode->htotal-mode->hsync_end;
	uint32_t vsa=mode->vsync_end-mode->vsync_start;
	uint32_t vfp=mode->vsync_start-mode->vdisplay;
	uint32_t vbp=mode->vtotal-mode->vsync_end;
	unsigned esc_rate=20,esc_div,packet_size=mode->hdisplay;
	int r;
	if(ops->get_esc_clk_rate&&((r=ops->get_esc_clk_rate(dsi->data.private,&esc_rate))!=0||!esc_rate))return r?:EINVAL;
	esc_div=((dsi->lane_mbps+7U)/8U+esc_rate-1U)/esc_rate;
	esc_div=MAX(1U,MIN(esc_div,255U));
	dw_write(dsi,DSI_PWR_UP,0);
	dw_write(dsi,DSI_CLKMGR_CFG,DSI_TO_CLK_DIV(0)|DSI_ESC_CLK_DIV(esc_div));
	switch(dsi->format){
	case MIPI_DSI_FMT_RGB565:color=DSI_DPI_COLOR_16BIT;break;
	case MIPI_DSI_FMT_RGB666:
		color=DSI_DPI_COLOR_18BIT_LOOSE|DSI_DPI_LOOSELY18;break;
	case MIPI_DSI_FMT_RGB666_PACKED:
		color=DSI_DPI_COLOR_18BIT_PACKED;break;
	case MIPI_DSI_FMT_RGB888:color=DSI_DPI_COLOR_24BIT;break;
	default:return ENOTSUP;
	}
	if(mode->flags&DISPLAY_TIMING_NHSYNC)polarity|=DSI_HSYNC_ACTIVE_LOW;
	if(mode->flags&DISPLAY_TIMING_NVSYNC)polarity|=DSI_VSYNC_ACTIVE_LOW;
	dw_write(dsi,DSI_DPI_VCID,dsi->channel&3U);
	dw_write(dsi,DSI_DPI_COLOR_CODING,color);
	dw_write(dsi,DSI_DPI_CFG_POL,polarity);
	dw_write(dsi,DSI_PCKHDL_CFG,DSI_CRC_RX_EN|DSI_ECC_RX_EN|DSI_BTA_EN|((dsi->mode_flags&MIPI_DSI_MODE_NO_EOT_PACKET)?0:DSI_EOTP_TX_EN));
	if(dsi->mode_flags&MIPI_DSI_MODE_VIDEO_BURST)video|=DSI_VID_MODE_BURST;
	else if(dsi->mode_flags&MIPI_DSI_MODE_VIDEO_SYNC_PULSE)
		video|=DSI_VID_MODE_SYNC_PULSES;
	else video|=DSI_VID_MODE_SYNC_EVENTS;
	dw_write(dsi,DSI_VID_MODE_CFG,video);
	if(dsi->master||dsi->slave)packet_size=(packet_size+1U)/2U;
	dw_write(dsi,DSI_VID_PKT_SIZE,packet_size&0x3fffU);
	dw_write(dsi,DSI_VID_NUM_CHUNKS,0);
	dw_write(dsi,DSI_VID_NULL_SIZE,0);
	dw_write(dsi,DSI_TO_CNT_CFG,0);
	dw_write(dsi,DSI_BTA_TO_CNT,0xd00U);
	dw_write(dsi,DSI_MODE_CFG,DSI_ENABLE_CMD_MODE);
	dw_write(dsi,DSI_VID_HLINE_TIME,dw_hcomponent_cycles(dsi,mode,mode->htotal));
	dw_write(dsi,DSI_VID_HSA_TIME,dw_hcomponent_cycles(dsi,mode,hsa));
	dw_write(dsi,DSI_VID_HBP_TIME,dw_hcomponent_cycles(dsi,mode,hbp));
	dw_write(dsi,DSI_VID_VACTIVE_LINES,mode->vdisplay);
	dw_write(dsi,DSI_VID_VSA_LINES,vsa);
	dw_write(dsi,DSI_VID_VFP_LINES,vfp);
	dw_write(dsi,DSI_VID_VBP_LINES,vbp);
	dw_write(dsi,DSI_PHY_RSTZ,0);
	dw_write(dsi,DSI_PHY_TST_CTRL0,0);
	dw_write(dsi,DSI_PHY_TST_CTRL0,DSI_PHY_TESTCLR);
	dw_write(dsi,DSI_PHY_TST_CTRL0,0);
	if((r=ops->get_timing(dsi->data.private,dsi->lane_mbps,&phy_timing))!=0)return r;
	if((dw_read(dsi,DSI_VERSION)&DSI_VERSION_MASK)>=DSI_HWVER_131){
		phy_value=((uint32_t)(phy_timing.data_hs2lp&0x3ffU)<<16)|(phy_timing.data_lp2hs&0x3ffU);
		dw_write(dsi,DSI_PHY_TMR_CFG,phy_value);
		dw_write(dsi,DSI_PHY_TMR_RD_CFG,10000U);
	}else{
		phy_value=((uint32_t)(phy_timing.data_hs2lp&0xffU)<<24)|((uint32_t)(phy_timing.data_lp2hs&0xffU)<<16)|10000U;
		dw_write(dsi,DSI_PHY_TMR_CFG,phy_value);
	}
	phy_value=((uint32_t)(phy_timing.clk_hs2lp&0x3ffU)<<16)|(phy_timing.clk_lp2hs&0x3ffU);
	dw_write(dsi,DSI_PHY_TMR_LPCLK_CFG,phy_value);
	dw_write(dsi,DSI_PHY_IF_CFG,DSI_PHY_STOP_WAIT(0x20)|DSI_PHY_N_LANES(dsi->lanes));
	dw_read(dsi,DSI_INT_ST0),dw_read(dsi,DSI_INT_ST1);
	dw_write(dsi,DSI_INT_MSK0,0),dw_write(dsi,DSI_INT_MSK1,0);
	return 0;
}

static void dw_stop_one(dw_mipi_dsi*dsi){
	const dw_mipi_dsi_phy_ops*ops;
	if(!dsi)return;
	ops=dsi->data.phy_ops;
	if(dsi->powered)dw_set_mode(dsi,false);
	dw_write(dsi,DSI_PWR_UP,0),dw_write(dsi,DSI_PHY_RSTZ,0);
	if(dsi->phy_powered){
		if(ops->power_off)ops->power_off(dsi->data.private);
		dsi->phy_powered=false;
	}
	if(dsi->phy_initialized){
		if(ops->exit)ops->exit(dsi->data.private);
		dsi->phy_initialized=false;
	}
	if(dsi->platform_enabled){
		if(dsi->data.disable)dsi->data.disable(dsi->data.private);
		dsi->platform_enabled=false;
	}
	dsi->powered=false;
}

static int dw_start_one(dw_mipi_dsi*dsi,const display_timing*mode){
	const dw_mipi_dsi_phy_ops*ops=dsi->data.phy_ops;
	int r;
	if(dsi->powered)return 0;
	if(dsi->data.enable&&(r=dsi->data.enable(dsi->data.private,mode,dsi->format))!=0)return r;
	dsi->platform_enabled=true;
	if((r=ops->get_lane_mbps(dsi->data.private,mode,dsi->mode_flags,dsi->lanes,dsi->format,&dsi->lane_mbps))!=0||!dsi->lane_mbps){
		if(!r)r=ERANGE;
		goto fail;
	}
	dsi->timing=*mode;
	if((r=dw_program_controller(dsi,mode))!=0)goto fail;
	if((r=ops->init(dsi->data.private))!=0)goto fail;
	dsi->phy_initialized=true;
	if(ops->power_on&&(r=ops->power_on(dsi->data.private))!=0)goto fail;
	dsi->phy_powered=true;
	dw_write(dsi,DSI_PHY_RSTZ,DSI_PHY_ENFORCEPLL|DSI_PHY_ENABLECLK|DSI_PHY_UNRSTZ|DSI_PHY_UNSHUTDOWNZ);
	if(dw_wait_bits(dsi,DSI_PHY_STATUS,DSI_PHY_LOCK,DSI_PHY_LOCK,DSI_PHY_TIMEOUT_US))dev_warn(dsi->dev,"PHY lock timeout");
	if(dw_wait_bits(dsi,DSI_PHY_STATUS,DSI_PHY_STOP_STATE_CLK,DSI_PHY_STOP_STATE_CLK,DSI_PHY_TIMEOUT_US))
		dev_warn(dsi->dev,"PHY clock lane stop-state timeout");
	dw_set_mode(dsi,false),dsi->powered=true;
	return 0;
fail:
	dw_stop_one(dsi);
	return r;
}

static int dw_bridge_valid(display_bridge*bridge,const display_timing*mode){
	dw_mipi_dsi*dsi=bridge?bridge->private:NULL;
	return dw_mode_valid_one(dsi,mode);
}

static int dw_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	dw_mipi_dsi*dsi=bridge?bridge->private:NULL;
	int r;
	if(unlikely(!dsi||!mode))RET(EINVAL);
	if((r=dw_start_one(dsi,mode))!=0)return r;
	if(dsi->slave&&(r=dw_start_one(dsi->slave,mode))!=0){
		dw_stop_one(dsi);
		return r;
	}
	return 0;
}

static int dw_bridge_enable(display_bridge*bridge,const display_timing*mode){
	dw_mipi_dsi*dsi=bridge?bridge->private:NULL;
	bool video;
	(void)mode;
	if(unlikely(!dsi||!dsi->powered))RET(EINVAL);
	video=!!(dsi->mode_flags&MIPI_DSI_MODE_VIDEO);
	dw_set_mode(dsi,video);
	if(dsi->slave)dw_set_mode(dsi->slave,video);
	return 0;
}

static void dw_bridge_disable(display_bridge*bridge){
	dw_mipi_dsi*dsi=bridge?bridge->private:NULL;
	if(!dsi)return;
	if(dsi->powered)dw_set_mode(dsi,false);
	if(dsi->slave&&dsi->slave->powered)dw_set_mode(dsi->slave,false);
}

static void dw_bridge_post_disable(display_bridge*bridge){
	dw_mipi_dsi*dsi=bridge?bridge->private:NULL;
	if(!dsi)return;
	if(dsi->slave)dw_stop_one(dsi->slave);
	dw_stop_one(dsi);
}

static const display_bridge_ops dw_bridge_ops={
	.mode_valid=dw_bridge_valid,
	.atomic_pre_enable=dw_bridge_pre_enable,
	.atomic_enable=dw_bridge_enable,
	.atomic_disable=dw_bridge_disable,
	.atomic_post_disable=dw_bridge_post_disable,
};

static int dw_connector_valid(display_connector*connector,const display_timing*mode){
	dw_mipi_dsi*dsi=connector?connector->private:NULL;
	return dw_mode_valid_one(dsi,mode);
}

static const display_connector_ops dw_connector_ops={
	.detect=dw_detect,
	.get_modes=dw_get_modes,
	.mode_valid=dw_connector_valid,
};

static int dw_unregister(dw_mipi_dsi*dsi){
	int r;
	if(!dsi)return EINVAL;
	if(dsi->output_initialized){
		if((r=display_output_deinit(dsi->output))!=0)return r;
		dsi->output_initialized=false;
	}
	if(dsi->connector_registered){
		if((r=display_connector_unregister(&dsi->connector))!=0)return r;
		dsi->connector_registered=false;
	}
	if(dsi->bridge_registered){
		if((r=display_bridge_unregister(&dsi->bridge))!=0)return r;
		dsi->bridge_registered=false,dsi->host.bridge=NULL;
	}
	if(dsi->encoder_registered){
		if((r=display_encoder_unregister(&dsi->encoder))!=0)return r;
		dsi->encoder_registered=false;
	}
	if(dsi->host_registered){
		if((r=display_mipi_dsi_host_unregister(&dsi->host))!=0)return r;
		dsi->host_registered=false;
	}
	return 0;
}

int dw_mipi_dsi_bind(
	dw_mipi_dsi**controller,
	display_output*output,
	device*dev,
	void*registers,
	size_t register_length,
	display_pipeline*pipeline,
	display_plane*plane,
	display_crtc*crtc,
	const dw_mipi_dsi_plat_data*data
){
	dw_mipi_dsi*dsi;
	const char*name;
	int r;
	if(controller)*controller=NULL;
	if(
		!controller||!output||!dev||dev->data!=output||!registers||
		register_length<DSI_PHY_TMR_RD_CFG+4U||!pipeline||!plane||!crtc||
		!data||!data->phy_ops||!data->phy_ops->init||
		!data->phy_ops->get_lane_mbps||!data->phy_ops->get_timing||
		!data->max_data_lanes||data->max_data_lanes>4U
	)RET(EINVAL);
	dsi=zalloc(sizeof(*dsi));
	if(unlikely(!dsi))RET(ENOMEM);
	dsi->dev=dev;
	dsi->base=registers;
	dsi->register_length=register_length;
	dsi->output=output;
	dsi->data=*data;
	dsi->lanes=data->max_data_lanes;
	dsi->format=MIPI_DSI_FMT_RGB888;
	dsi->mode_flags=MIPI_DSI_MODE_VIDEO|MIPI_DSI_MODE_VIDEO_SYNC_PULSE;
	mutex_init(&dsi->transfer_lock,"dw-mipi-dsi-transfer");
	dsi->host=(display_mipi_dsi_host){
		.dev=dev,
		.ops=&dw_host_ops,
		.private=dsi,
	};
	if((r=display_mipi_dsi_host_register(&dsi->host))!=0)goto fail;
	dsi->host_registered=true;
	name=data->output_name?:"DSI-1";
	dsi->encoder=(display_encoder){
		.dev=dev,
		.name=name,
		.ops=&dw_encoder_ops,
		.type=DISPLAY_ENCODER_DSI,
		.private=dsi,
	};
	if((r=display_encoder_register(pipeline,&dsi->encoder))!=0)goto fail;
	dsi->encoder_registered=true;
	dsi->encoder.possible_crtcs=BIT(crtc->index);
	crtc->possible_encoders|=BIT(dsi->encoder.index);
	dsi->bridge=(display_bridge){
		.dev=dev,
		.name="dw-mipi-dsi",
		.ops=&dw_bridge_ops,
		.private=dsi,
	};
	if((r=display_bridge_register(pipeline,&dsi->bridge))!=0)goto fail;
	dsi->bridge_registered=true;
	dsi->host.bridge=&dsi->bridge;
	dsi->connector=(display_connector){
		.dev=dev,
		.name=name,
		.ops=&dw_connector_ops,
		.type=DISPLAY_CONNECTOR_DSI,
		.bridge=&dsi->bridge,
		.private=dsi,
	};
	if((r=display_connector_register(pipeline,&dsi->connector))!=0)goto fail;
	dsi->connector_registered=true;
	if((r=display_output_init(output,dev,pipeline,plane,crtc,&dsi->encoder,&dsi->connector,NULL,0))!=0)goto fail;
	dsi->output_initialized=true;
	*controller=dsi;
	return 0;
fail:
	/* display_output_init can populate output before reporting an error. */
	{
		int err=r;
		if(output->pipeline){
			int cleanup=display_output_deinit(output);
			if(cleanup)return cleanup;
		}
		dsi->output_initialized=false;
		if((r=dw_unregister(dsi))!=0)return r;
		free(dsi);
		return err;
	}
}

int dw_mipi_dsi_unbind(dw_mipi_dsi*dsi){
	int r;
	if(unlikely(!dsi))RET(EINVAL);
	if((r=dw_unregister(dsi))!=0)return r;
	if(dsi->master)dsi->master->slave=NULL;
	if(dsi->slave)dsi->slave->master=NULL;
	dsi->master=NULL,dsi->slave=NULL;
	free(dsi);
	return 0;
}

int dw_mipi_dsi_set_slave(dw_mipi_dsi*master,dw_mipi_dsi*slave){
	if(
		!master||!slave||master==slave||master->master||master->slave||
		slave->master||slave->slave||master->powered||slave->powered
	)RET(EINVAL);
	master->slave=slave,slave->master=master;
	slave->lanes=master->lanes,slave->channel=master->channel;
	slave->format=master->format,slave->mode_flags=master->mode_flags;
	return 0;
}

display_mipi_dsi_host*dw_mipi_dsi_get_host(dw_mipi_dsi*dsi){
	return dsi?&dsi->host:NULL;
}

display_bridge*dw_mipi_dsi_get_bridge(dw_mipi_dsi*dsi){
	return dsi?&dsi->bridge:NULL;
}
