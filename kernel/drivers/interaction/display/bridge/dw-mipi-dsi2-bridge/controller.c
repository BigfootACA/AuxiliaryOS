/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Reusable Synopsys DesignWare MIPI-DSI2 controller programming. */

#define TAG "dw-mipi-dsi2"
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
#include<kernel/core/driver.h>
#include"dw-mipi-dsi2-internal.h"

static int dsi2_fixed_time(uint32_t pixels,uint64_t phy_rate,uint64_t pixel_rate,uint32_t*out){
	uint64_t value;
	if(unlikely(!pixel_rate||!out||(pixels&&phy_rate>(UINT64_MAX>>16)/pixels)))RET(EOVERFLOW);
	value=(((uint64_t)pixels*phy_rate)<<16)+pixel_rate/2U;
	value/=pixel_rate;
	if(value>0x3fffffffU)RET(ERANGE);
	*out=(uint32_t)value;
	return 0;
}

static int dsi2_set_work_mode(dw_mipi_dsi2*dsi,unsigned mode){
	dsi2_write(dsi,DSI2_MODE_CTRL,mode);
	return dsi2_wait(dsi,DSI2_MODE_STATUS,7U,mode,DSI2_MODE_TIMEOUT_US);
}

static int dsi2_program_phy(dw_mipi_dsi2*dsi){
	const dw_mipi_dsi2_phy_ops*ops=dsi->data.phy_ops;
	dw_mipi_dsi2_phy_timing timing;
	uint64_t sys_rate=clk_get_rate(dsi->sys_clk),pixel_rate;
	uint64_t phy_rate,ipi_rate,ipi_ratio,sys_ratio;
	unsigned width,esc_div;
	uint32_t value;
	int r;
	if((r=ops->get_interface(dsi->data.private,&dsi->iface))!=0)return r;
	switch(dsi->iface.ppi_width){
	case 8:width=0;break;
	case 16:width=1;break;
	case 32:width=2;break;
	default:return EINVAL;
	}
	if(dsi->iface.phy_type!=DW_MIPI_DSI2_DPHY&&dsi->iface.phy_type!=DW_MIPI_DSI2_CPHY)RET(EINVAL);
	if(!sys_rate)RET(EIO);
	esc_div=(unsigned)((sys_rate+40000000U-1U)/40000000U);
	if(!esc_div||esc_div>31U)RET(ERANGE);
	value=DSI2_PPI_WIDTH(width)|DSI2_PHY_LANES(dsi->lanes)|DSI2_PHY_TYPE(dsi->iface.phy_type);
	dsi2_write(dsi,DSI2_PHY_MODE_CFG,value);
	dsi2_write(dsi,DSI2_PHY_CLK_CFG,DSI2_PHY_LPTX_CLK_DIV(esc_div)|DSI2_NON_CONTINUOUS_CLK);
	phy_rate=dsi2_phy_hs_clock(dsi);
	pixel_rate=(uint64_t)dsi->timing.clock_khz*1000U;
	ipi_rate=pixel_rate/4U;
	if(!phy_rate||!ipi_rate)RET(ERANGE);
	ipi_ratio=((phy_rate<<16)+ipi_rate/2U)/ipi_rate;
	sys_ratio=((phy_rate<<16)+sys_rate/2U)/sys_rate;
	if(ipi_ratio>0x3fffffU||sys_ratio>0x1ffffU)RET(ERANGE);
	dsi2_write(dsi,DSI2_PHY_IPI_RATIO_MAN_CFG,DSI2_PHY_IPI_RATIO(ipi_ratio));
	dsi2_write(dsi,DSI2_PHY_SYS_RATIO_MAN_CFG,DSI2_PHY_SYS_RATIO(sys_ratio));
	CHKRET(ops->get_timing(dsi->data.private,dsi->lane_mbps,&timing));
	if(timing.data_lp2hs>0x1fffffffU||timing.data_hs2lp>0x1fffffffU)
		RET(ERANGE);
	dsi2_write(dsi,DSI2_PHY_LP2HS_MAN_CFG,DSI2_PHY_TIME(timing.data_lp2hs));
	dsi2_write(dsi,DSI2_PHY_HS2LP_MAN_CFG,DSI2_PHY_TIME(timing.data_hs2lp));
	return 0;
}

static int dsi2_program_ipi(dw_mipi_dsi2*dsi){
	const display_timing*mode=&dsi->timing;
	uint64_t pixel=(uint64_t)mode->clock_khz*1000U;
	uint64_t phy=dsi2_phy_hs_clock(dsi);
	uint32_t depth,video=0,value;
	uint32_t hsa=mode->hsync_end-mode->hsync_start;
	uint32_t hbp=mode->htotal-mode->hsync_end;
	uint32_t vsa=mode->vsync_end-mode->vsync_start;
	uint32_t vbp=mode->vtotal-mode->vsync_end;
	uint32_t vfp=mode->vsync_start-mode->vdisplay;
	switch(dsi->format){
	case MIPI_DSI_FMT_RGB565:depth=DSI2_IPI_DEPTH_565;break;
	case MIPI_DSI_FMT_RGB666:
	case MIPI_DSI_FMT_RGB666_PACKED:depth=DSI2_IPI_DEPTH_6;break;
	case MIPI_DSI_FMT_RGB101010:depth=DSI2_IPI_DEPTH_10;break;
	case MIPI_DSI_FMT_RGB888:depth=DSI2_IPI_DEPTH_8;break;
	default:return ENOTSUP;
	}
	dsi2_write(dsi,DSI2_IPI_PIX_PKT_CFG,DSI2_MAX_PIX_PKT(mode->hdisplay));
	dsi2_write(dsi,DSI2_IPI_COLOR_MAN_CFG,DSI2_IPI_DEPTH(depth)|DSI2_IPI_FORMAT_RGB);
	if(!(dsi->mode_flags&MIPI_DSI_MODE_VIDEO))return 0;
	CHKRET(dsi2_fixed_time(hsa,phy,pixel,&value));
	dsi2_write(dsi,DSI2_IPI_VID_HSA_MAN_CFG,DSI2_H_TIME(value));
	CHKRET(dsi2_fixed_time(hbp,phy,pixel,&value));
	dsi2_write(dsi,DSI2_IPI_VID_HBP_MAN_CFG,DSI2_H_TIME(value));
	CHKRET(dsi2_fixed_time(mode->hdisplay,phy,pixel,&value));
	dsi2_write(dsi,DSI2_IPI_VID_HACT_MAN_CFG,DSI2_H_TIME(value));
	CHKRET(dsi2_fixed_time(mode->htotal,phy,pixel,&value));
	dsi2_write(dsi,DSI2_IPI_VID_HLINE_MAN_CFG,DSI2_H_TIME(value));
	dsi2_write(dsi,DSI2_IPI_VID_VSA_MAN_CFG,DSI2_V_TIME(vsa));
	dsi2_write(dsi,DSI2_IPI_VID_VBP_MAN_CFG,DSI2_V_TIME(vbp));
	dsi2_write(dsi,DSI2_IPI_VID_VACT_MAN_CFG,DSI2_VACT(mode->vdisplay));
	dsi2_write(dsi,DSI2_IPI_VID_VFP_MAN_CFG,DSI2_V_TIME(vfp));
	if(dsi->mode_flags&MIPI_DSI_MODE_VIDEO_NO_HFP)video|=DSI2_BLK_HFP_HS_EN;
	if(dsi->mode_flags&MIPI_DSI_MODE_VIDEO_NO_HBP)video|=DSI2_BLK_HBP_HS_EN;
	if(dsi->mode_flags&MIPI_DSI_MODE_VIDEO_NO_HSA)video|=DSI2_BLK_HSA_HS_EN;
	if(dsi->mode_flags&MIPI_DSI_MODE_VIDEO_BURST)video|=DSI2_VIDEO_BURST;
	else if(dsi->mode_flags&MIPI_DSI_MODE_VIDEO_SYNC_PULSE)
		video|=DSI2_VIDEO_SYNC_PULSES;
	else video|=DSI2_VIDEO_SYNC_EVENTS;
	dsi2_write(dsi,DSI2_DSI_VID_TX_CFG,video);
	return 0;
}

static void dsi2_disable_clocks(dw_mipi_dsi2*dsi){
	if(!dsi||!dsi->clocks_on)return;
	clk_disable_unprepare(dsi->sys_clk);
	clk_disable_unprepare(dsi->pclk);
	dsi->clocks_on=false;
}

static void dsi2_stop(dw_mipi_dsi2*dsi){
	const dw_mipi_dsi2_phy_ops*ops;
	if(!dsi)return;
	ops=dsi->data.phy_ops;
	if(dsi->clocks_on){
		dsi2_write(dsi,DSI2_IPI_PIX_PKT_CFG,0);
		if(dsi->powered)(void)dsi2_set_work_mode(dsi,DSI2_MODE_COMMAND);
		dsi2_write(dsi,DSI2_PWR_UP,0);
	}
	if(dsi->phy_powered){
		if(ops->power_off)ops->power_off(dsi->data.private);
		dsi->phy_powered=false;
	}
	if(dsi->phy_initialized){
		if(ops->exit)ops->exit(dsi->data.private);
		dsi->phy_initialized=false;
	}
	dsi2_disable_clocks(dsi);
	if(dsi->platform_enabled){
		if(dsi->data.disable)dsi->data.disable(dsi->data.private);
		dsi->platform_enabled=false;
	}
	dsi->powered=false;
}

static int dsi2_start(dw_mipi_dsi2*dsi,const display_timing*mode){
	const dw_mipi_dsi2_phy_ops*ops=dsi->data.phy_ops;
	uint32_t general=DSI2_BTA_EN|DSI2_EOTP_TX_EN;
	uint32_t clock_value;
	int r;
	if(dsi->powered)return 0;
	if(dsi->data.enable&&(r=dsi->data.enable(dsi->data.private,mode,dsi->format))!=0)return r;
	dsi->platform_enabled=true;
	if((r=clk_prepare_enable(dsi->pclk))!=0)goto fail;
	if((r=clk_prepare_enable(dsi->sys_clk))!=0){
		clk_disable_unprepare(dsi->pclk);
		goto fail;
	}
	dsi->clocks_on=true;
	if((r=ops->get_lane_mbps(dsi->data.private,mode,dsi->mode_flags,dsi->lanes,dsi->format,&dsi->lane_mbps))!=0||!dsi->lane_mbps){
		if(!r)r=ERANGE;
		goto fail;
	}
	dsi->timing=*mode;
	dsi2_write(dsi,DSI2_SOFT_RESET,0);
	usleep(50);
	dsi2_write(dsi,DSI2_SOFT_RESET,DSI2_SYS_RSTN|DSI2_PHY_RSTN|DSI2_IPI_RSTN);
	dsi2_write(dsi,DSI2_PWR_UP,0);
	dsi2_write(dsi,DSI2_MANUAL_MODE_CFG,DSI2_MANUAL_MODE_EN);
	if((r=dsi2_program_phy(dsi))!=0)goto fail;
	if((r=ops->init(dsi->data.private))!=0)goto fail;
	dsi->phy_initialized=true;
	if(ops->power_on&&(r=ops->power_on(dsi->data.private))!=0)goto fail;
	dsi->phy_powered=true;
	if(dsi->mode_flags&MIPI_DSI_MODE_NO_EOT_PACKET)general&=~DSI2_EOTP_TX_EN;
	dsi2_write(dsi,DSI2_DSI_GENERAL_CFG,general);
	dsi2_write(dsi,DSI2_DSI_VCID_CFG,DSI2_TX_VCID(dsi->channel));
	clock_value=(dsi->mode_flags&MIPI_DSI_CLOCK_NON_CONTINUOUS)?DSI2_NON_CONTINUOUS_CLK:0;
	dsi2_update(dsi,DSI2_PHY_CLK_CFG,DSI2_NON_CONTINUOUS_CLK,clock_value);
	dsi2_write(dsi,DSI2_PWR_UP,DSI2_POWER_UP);
	if((r=dsi2_set_work_mode(dsi,DSI2_MODE_COMMAND))!=0)goto fail;
	if((r=dsi2_program_ipi(dsi))!=0)goto fail;
	dsi->powered=true;
	return 0;
fail:
	dsi2_stop(dsi);
	return r;
}

static int dsi2_bridge_valid(display_bridge*bridge,const display_timing*mode){
	dw_mipi_dsi2*dsi=bridge?bridge->private:NULL;
	return dsi2_mode_valid_one(dsi,mode);
}

static int dsi2_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	dw_mipi_dsi2*dsi=bridge?bridge->private:NULL;
	if(unlikely(!dsi||!mode))RET(EINVAL);
	return dsi2_start(dsi,mode);
}

static int dsi2_bridge_enable(display_bridge*bridge,const display_timing*mode){
	dw_mipi_dsi2*dsi=bridge?bridge->private:NULL;
	unsigned work_mode;
	(void)mode;
	if(unlikely(!dsi||!dsi->powered))RET(EINVAL);
	work_mode=(dsi->mode_flags&MIPI_DSI_MODE_VIDEO)?DSI2_MODE_VIDEO:DSI2_MODE_DATA_STREAM;
	return dsi2_set_work_mode(dsi,work_mode);
}

static void dsi2_bridge_disable(display_bridge*bridge){
	dw_mipi_dsi2*dsi=bridge?bridge->private:NULL;
	if(dsi&&dsi->powered)(void)dsi2_set_work_mode(dsi,DSI2_MODE_COMMAND);
}

static void dsi2_bridge_post_disable(display_bridge*bridge){
	dw_mipi_dsi2*dsi=bridge?bridge->private:NULL;
	dsi2_stop(dsi);
}

static const display_bridge_ops dsi2_bridge_ops={
	.mode_valid=dsi2_bridge_valid,
	.atomic_pre_enable=dsi2_bridge_pre_enable,
	.atomic_enable=dsi2_bridge_enable,
	.atomic_disable=dsi2_bridge_disable,
	.atomic_post_disable=dsi2_bridge_post_disable,
};

static int dsi2_connector_valid(display_connector*connector,const display_timing*mode){
	dw_mipi_dsi2*dsi=connector?connector->private:NULL;
	return dsi2_mode_valid_one(dsi,mode);
}

static const display_connector_ops dsi2_connector_ops={
	.detect=dsi2_detect,
	.get_modes=dsi2_get_modes,
	.mode_valid=dsi2_connector_valid,
};

static int dsi2_unregister(dw_mipi_dsi2*dsi){
	int r;
	if(!dsi)return EINVAL;
	if(dsi->output_initialized){
		if((r=display_output_deinit(dsi->output))!=0)return r;
		dsi->output_initialized=false;
	}
	dsi2_stop(dsi);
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

static void dsi2_put_resources(dw_mipi_dsi2*dsi){
	if(!dsi)return;
	if(dsi->apb_reset)(void)reset_control_assert(dsi->apb_reset);
	reset_control_put(dsi->apb_reset),dsi->apb_reset=NULL;
	clk_put(dsi->sys_clk),dsi->sys_clk=NULL;
	clk_put(dsi->pclk),dsi->pclk=NULL;
}

static int dsi2_get_resources(dw_mipi_dsi2*dsi){
	int r;
	dsi->pclk=clk_get(dsi->dev,"pclk");
	if(!dsi->pclk)return errno?:EPROBE_DEFER;
	dsi->sys_clk=clk_get(dsi->dev,"sys");
	if(!dsi->sys_clk)return errno?:EPROBE_DEFER;
	dsi->apb_reset=reset_control_get_optional(dsi->dev,"apb");
	if(!dsi->apb_reset&&errno)return errno;
	if(!dsi->apb_reset)return 0;
	CHKRET(clk_prepare_enable(dsi->pclk));
	r=reset_control_assert(dsi->apb_reset);
	if(!r){
		usleep(10);
		r=reset_control_deassert(dsi->apb_reset);
	}
	clk_disable_unprepare(dsi->pclk);
	return r;
}

int dw_mipi_dsi2_bind(
	dw_mipi_dsi2**controller,
	display_output*output,
	device*dev,
	void*registers,
	size_t register_length,
	display_pipeline*pipeline,
	display_plane*plane,
	display_crtc*crtc,
	const dw_mipi_dsi2_plat_data*data
){
	dw_mipi_dsi2*dsi;
	const char*name;
	int r;
	if(controller)*controller=NULL;
	if(
		!controller||!output||!dev||dev->data!=output||!registers||
		register_length<DSI2_INT_FORCE_CRI+4U||!pipeline||!plane||!crtc||
		!data||!data->phy_ops||!data->phy_ops->init||
		!data->phy_ops->get_interface||!data->phy_ops->get_lane_mbps||
		!data->phy_ops->get_timing||!data->max_data_lanes||data->max_data_lanes>4U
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
	mutex_init(&dsi->transfer_lock,"dw-mipi-dsi2-transfer");
	if((r=dsi2_get_resources(dsi))!=0)goto fail_resources;
	dsi->host=(display_mipi_dsi_host){
		.dev=dev,
		.ops=&dsi2_host_ops,
		.private=dsi,
	};
	if((r=display_mipi_dsi_host_register(&dsi->host))!=0)goto fail;
	dsi->host_registered=true;
	name=data->output_name?:"DSI-1";
	dsi->encoder=(display_encoder){
		.dev=dev,
		.name=name,
		.ops=&dsi2_encoder_ops,
		.type=DISPLAY_ENCODER_DSI,
		.private=dsi,
	};
	if((r=display_encoder_register(pipeline,&dsi->encoder))!=0)goto fail;
	dsi->encoder_registered=true;
	dsi->encoder.possible_crtcs=BIT(crtc->index);
	crtc->possible_encoders|=BIT(dsi->encoder.index);
	dsi->bridge=(display_bridge){
		.dev=dev,
		.name="dw-mipi-dsi2",
		.ops=&dsi2_bridge_ops,
		.private=dsi,
	};
	if((r=display_bridge_register(pipeline,&dsi->bridge))!=0)goto fail;
	dsi->bridge_registered=true;
	dsi->host.bridge=&dsi->bridge;
	dsi->connector=(display_connector){
		.dev=dev,
		.name=name,
		.ops=&dsi2_connector_ops,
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
		if((r=dsi2_unregister(dsi))!=0)return r;
		r=err;
	}
fail_resources:
	dsi2_put_resources(dsi),free(dsi);
	return r;
}

int dw_mipi_dsi2_unbind(dw_mipi_dsi2*dsi){
	int r;
	if(unlikely(!dsi))RET(EINVAL);
	if((r=dsi2_unregister(dsi))!=0)return r;
	dsi2_put_resources(dsi),free(dsi);
	return 0;
}

display_mipi_dsi_host*dw_mipi_dsi2_get_host(dw_mipi_dsi2*dsi){
	return dsi?&dsi->host:NULL;
}

display_bridge*dw_mipi_dsi2_get_bridge(dw_mipi_dsi2*dsi){
	return dsi?&dsi->bridge:NULL;
}
