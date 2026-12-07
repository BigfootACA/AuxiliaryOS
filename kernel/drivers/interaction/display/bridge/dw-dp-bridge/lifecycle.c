/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "dw-dp"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include"dw-dp-internal.h"

static void dp_init_hw(dw_dp*dp){
	dp_mod(dp,DW_DP_SOFT_RESET_CTRL,DP_CONTROLLER_RESET,DP_CONTROLLER_RESET);
	usleep(10);
	dp_mod(dp,DW_DP_SOFT_RESET_CTRL,DP_CONTROLLER_RESET,0);
	dp_mod(dp,DW_DP_CCTL,DP_FORCE_HPD|DP_SCRAMBLE_DISABLE,0);
	dp_write(dp,DW_DP_HPD_STATUS,DP_HPD_HOT_UNPLUG|DP_HPD_HOT_PLUG|DP_HPD_IRQ);
	dp_write(dp,DW_DP_GENERAL_INTERRUPT,DP_HPD_EVENT|DP_AUX_REPLY_EVENT|DP_AUX_COMMAND_INVALID);
	dp_write(dp,DW_DP_HPD_INTERRUPT_ENABLE,DP_HPD_UNPLUG_ENABLE|DP_HPD_PLUG_ENABLE|DP_HPD_IRQ_ENABLE);
	dp_write(dp,DW_DP_GENERAL_INTERRUPT_ENABLE,DP_HPD_EVENT_ENABLE|DP_AUX_REPLY_ENABLE);
}

int dw_dp_bind(
	dw_dp**controller,display_output*output,device*dev,void*registers,
	size_t register_length,unsigned irq,display_pipeline*pipeline,
	display_plane*plane,display_crtc*crtc,const dw_dp_plat_data*data
){
	dw_dp*dp;
	const char*name;
	bool invalid;
	int r;
	if(controller)*controller=NULL;
	invalid=!controller||!output||!dev||dev->data!=output||!registers||
		register_length<=DW_DP_HPD_INTERRUPT_ENABLE||!pipeline||!plane||!crtc||
		!data||!data->dp_phy||!data->max_link_rate_khz||
		(data->max_lanes!=1U&&data->max_lanes!=2U&&data->max_lanes!=4U)||data->pixel_mode>DW_DP_QUAD_PIXEL;
	if(unlikely(invalid))return EINVAL;
	if(unlikely(!(dp=zalloc(sizeof(*dp)))))return ENOMEM;
	dp->dev=dev,dp->base=registers,dp->register_length=register_length;
	dp->irq=irq,dp->data=*data,dp->output=output;
	dp->selected_rate_khz=data->max_link_rate_khz;
	dp->selected_lanes=data->max_lanes;
	mutex_init(&dp->aux_lock,"dw-dp-aux");
	if((r=phy_init(data->dp_phy))!=0)goto fail;
	dp->phy_initialized=true;
	if((r=phy_set_mode(data->dp_phy,PHY_MODE_DP,PHY_SUBMODE_DP))!=0)goto fail;
	dp_init_hw(dp);
	if((r=irq_register(irq,dw_dp_irq,dp,"dw-dp"))!=0)goto fail;
	dp->irq_registered=true,irq_enable(irq);
	dp->aux=(display_dp_aux){
		.dev=dev,
		.name="dw-dp-aux",
		.ops=&dw_dp_aux_ops,
		.private=dp,
	};
	if((r=display_dp_aux_register(&dp->aux))!=0)goto fail;
	dp->aux_registered=true;
	name=data->output_name?:"DP-1";
	dp->encoder=(display_encoder){
		.dev=dev,
		.name=name,
		.ops=&dw_dp_encoder_ops,
		.type=DISPLAY_ENCODER_DP,
		.private=dp,
	};
	if((r=display_encoder_register(pipeline,&dp->encoder))!=0)goto fail;
	dp->encoder_registered=true;
	dp->encoder.possible_crtcs=BIT(crtc->index);
	crtc->possible_encoders|=BIT(dp->encoder.index);
	dp->bridge=(display_bridge){
		.dev=dev,
		.name="dw-dp",
		.ops=&dw_dp_bridge_ops,
		.private=dp,
	};
	if((r=display_bridge_register(pipeline,&dp->bridge))!=0)goto fail;
	dp->bridge_registered=true;
	dp->connector=(display_connector){
		.dev=dev,
		.name=name,
		.ops=&dw_dp_connector_ops,
		.type=DISPLAY_CONNECTOR_DISPLAYPORT,
		.bridge=&dp->bridge,
		.private=dp,
	};
	if((r=display_connector_register(pipeline,&dp->connector))!=0)goto fail;
	dp->connector_registered=true;
	r=display_output_init(output,dev,pipeline,plane,crtc,&dp->encoder,&dp->connector,NULL,0);
	if(r)goto fail;
	dp->output_initialized=true;
	*controller=dp;
	dev_info(dev,"DW-DP core: up to %u lanes at %u kHz, IRQ %u",data->max_lanes,data->max_link_rate_khz,irq);
	return 0;
fail:
	/* display_output_init can populate output before reporting an error. */
	{
		int err=r;
		if(output->pipeline){
			int cleanup=display_output_deinit(output);
			if(cleanup)return cleanup;
		}
		dp->output_initialized=false;
		if(dp->connector_registered)(void)display_connector_unregister(&dp->connector);
		if(dp->bridge_registered)(void)display_bridge_unregister(&dp->bridge);
		if(dp->encoder_registered)(void)display_encoder_unregister(&dp->encoder);
		if(dp->aux_registered)(void)display_dp_aux_unregister(&dp->aux);
		if(dp->irq_registered){
			irq_disable(irq);
			(void)irq_unregister_handler(irq,dw_dp_irq,dp);
		}
		dp_power_off(dp);
		if(dp->phy_initialized)phy_exit(data->dp_phy);
		free(dp);
		return err;
	}
}

int dw_dp_unbind(dw_dp*dp){
	int r;
	if(unlikely(!dp))return EINVAL;
	if(dp->output_initialized){
		if((r=display_output_deinit(dp->output))!=0)return r;
		dp->output_initialized=false;
	}
	if(dp->connector_registered){
		if((r=display_connector_unregister(&dp->connector))!=0)return r;
		dp->connector_registered=false;
	}
	if(dp->bridge_registered){
		if((r=display_bridge_unregister(&dp->bridge))!=0)return r;
		dp->bridge_registered=false;
	}
	if(dp->encoder_registered){
		if((r=display_encoder_unregister(&dp->encoder))!=0)return r;
		dp->encoder_registered=false;
	}
	if(dp->aux_registered){
		if((r=display_dp_aux_unregister(&dp->aux))!=0)return r;
		dp->aux_registered=false;
	}
	if(dp->irq_registered){
		irq_disable(dp->irq);
		if((r=irq_unregister_handler(dp->irq,dw_dp_irq,dp))!=0){
			irq_enable(dp->irq);
			return r;
		}
		dp->irq_registered=false;
	}
	dp_power_off(dp);
	if(dp->phy_initialized)phy_exit(dp->data.dp_phy);
	free(dp);
	return 0;
}
