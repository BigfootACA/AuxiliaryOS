/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"
#include<kernel/soc/dma.h>
#include<stdio.h>

static int dp_release(qcom_dp*dp){
	bool restore_irq=false;
	int r;
	if(!dp)return EINVAL;
	if(dp->dma_handoff_registered){
		if((r=device_dma_handoff_unregister(&dp->handoff))!=0)return r;
		dp->dma_handoff_registered=false;
	}
	r = qcom_dp_streams_unregister(dp);
	if (r)
		return r;
	r = qcom_dp_events_stop(dp);
	if (r)
		return r;
	r = qcom_dp_tpg_stop(dp);
	if (r)
		return r;
	if(dp->output_initialized){
		if((r=display_output_deinit(&dp->output))!=0)return r;
		dp->output_initialized=false;
	}
	if(dp->dpu_bound){
		if((r=qcom_dpu_unbind_output(dp->dpu,dp->dev,&dp->encoder))!=0)return r;
		dp->dpu_bound=false;
	}
	if(dp->streaming)qcom_dp_bridge_disable(&dp->bridge);
	r = qcom_dp_mst_shutdown(dp);
	if (r)
		return r;
	if(dp->trained||dp->phy_powered)qcom_dp_bridge_post_disable(&dp->bridge);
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
	if(dp->irq_enabled){
		irq_disable(dp->irq);
		dp->irq_enabled=false;
		restore_irq=true;
	}
	if(dp->irq_registered){
		if((r=irq_unregister_handler(dp->irq,qcom_dp_irq,dp))!=0){
			if(restore_irq){
				irq_enable(dp->irq);
				dp->irq_enabled=true;
			}
			return r;
		}
		dp->irq_registered=false;
	}
	if(dp->aux_enabled)qcom_dp_aux_set_enabled(dp,false);
	if (dp->phy_powered) {
		r = phy_power_off_checked(dp->dp_phy);
		if (r)
			return r;
		dp->phy_powered = false;
	}
	if (dp->phy_initialized) {
		r = phy_exit_checked(dp->dp_phy);
		if (r)
			return r;
		dp->phy_initialized = false;
	}
	if(dp->dp_phy){
		phy_put(dp->dp_phy);
		dp->dp_phy=NULL;
	}
	r = qcom_dp_put_clocks(dp);
	if (r)
		return r;
	dp->link_probed=false;
	return 0;
}

/*
 * The next OS connects the MDSS interrupt before it programs this controller:
 * leave it no event enabled or latched. Tasks are frozen, so registers only.
 */
static int qcom_dp_handoff_stop(device*dev){
	qcom_dp*dp=dev?dev->data:NULL;
	if(!dp||!dp->irq_enabled)return 0;
	qcom_dp_ahb_write(dp,REG_DP_INTR_STATUS,DP_AUX_IRQS<<DP_INTR_ACK_SHIFT);
	qcom_dp_ahb_write(dp,REG_DP_INTR_STATUS2,DP_STREAM_IRQS<<DP_INTR_ACK_SHIFT);
	if(dp->ahb.length>=REG_DP_INTR_STATUS5+sizeof(uint32_t))
		qcom_dp_ahb_write(dp,REG_DP_INTR_STATUS5,DP_MST_VCPF_IRQS<<DP_INTR_ACK_SHIFT);
	qcom_dp_aux_write(dp,REG_DP_HPD_INT_MASK,0);
	qcom_dp_aux_write(dp,REG_DP_HPD_INT_ACK,DP_HPD_IRQS);
	return 0;
}

static int qcom_dp_probe(device*dev){
	qcom_dp*dp;
	display_pipeline*pipeline;
	display_connector_type connector_type;
	const char *stage = "resources";
	irq_type type;
	unsigned irq;
	int r;
	if(unlikely(!dev||!dev->data))return EINVAL;
	if(unlikely(!dev->of.match||!dev->of.match->data))return ENODEV;
	dp=dev->data;
	dp->variant=dev->of.match->data;
	dp->dev = dev;
	dp->mst_only = fdt_getprop(of_node_get_fdt(&dev->of), dev->of.node,
				  "qcom,mst-only", NULL) != NULL;
	r = qcom_dp_diagnostic_probe(dp);
	if (r) {
		dev_error(dev, "DP diagnostic configuration failed: %s", strerror(r));
		return r;
	}
	dp->mdss=qcom_mdss_from_child(dev);
	if(!dp->mdss)return EPROBE_DEFER;
	dp->dpu=qcom_dpu_from_mdss(dp->mdss);
	if(!dp->dpu)return EPROBE_DEFER;
	dp->dev=dev;
	/* Scanout framebuffers are addressed by the 32-bit DPU pipeline. */
	if((r=dma_set_mask_and_coherent(dev,UINT32_MAX))!=0)return r;
	if((r=qcom_dp_map_resources(dp))!=0)goto fail;
	if((r=qcom_dp_parse_lanes(dp))!=0)goto fail;
	stage = "link event subscription";
	r = qcom_dp_events_init(dp);
	if (r)
		goto fail;
	stage = "clocks";
	if((r=qcom_dp_get_clocks(dp))!=0)goto fail;
	stage = "PHY lookup";
	dp->dp_phy=phy_get(dev,"dp");
	if(!dp->dp_phy){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	stage = "PHY mode";
	if((r=phy_set_mode(dp->dp_phy,PHY_MODE_DP,dp->variant->edp?PHY_SUBMODE_EDP:PHY_SUBMODE_DP))!=0)goto fail;
	stage = "PHY initialization";
	if (!dp->virtual_hpd || qcom_dp_events_connected(dp)) {
		r = phy_init(dp->dp_phy);
		if (r)
			goto fail;
		dp->phy_initialized = true;
	}
	mutex_init(&dp->aux_lock,"qcom-dp-aux");
	qcom_dp_hardware_init(dp);
	stage = "IRQ registration";
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,qcom_dp_irq,dp,"qcom-dp"))!=0)goto fail;
	dp->irq=irq;
	dp->irq_registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0&&r!=ENOTSUP)goto fail;
	irq_enable(irq);
	dp->irq_enabled=true;
	dp->aux=(display_dp_aux){
		.dev=dev,
		.name="qcom-dp-aux",
		.ops=&qcom_dp_aux_ops,
		.private=dp,
	};
	stage = "AUX registration";
	if((r=display_dp_aux_register(&dp->aux))!=0)goto fail;
	dp->aux_registered=true;
	display_dp_mst_init(&dp->mst, &dp->aux);
	pipeline=qcom_mdss_pipeline(dp->mdss);
	if(!pipeline){
		r=EPROBE_DEFER;
		goto fail;
	}
	dp->encoder=(display_encoder){
		.dev=dev,
		.name=dp->variant->edp?"eDP-1":"DP-1",
		.ops=&qcom_dp_encoder_ops,
		.type=DISPLAY_ENCODER_DP,
		.private=dp,
	};
	stage = "encoder registration";
	if((r=display_encoder_register(pipeline,&dp->encoder))!=0)goto fail;
	dp->encoder_registered=true;
	stage = "DPU route";
	if((r=qcom_dpu_bind_output_graph(dp->dpu,dev,0,QCOM_DPU_INTF_DP,&dp->encoder,&dp->plane,&dp->crtc))!=0)goto fail;
	dp->dpu_bound=true;
	stage = "DPU bus width";
	r = qcom_dpu_configure_output_bus(dp->dpu, dev, &dp->encoder,
					  qcom_dp_pixels_per_clock(dp));
	if (r)
		goto fail;
	dp->bridge=(display_bridge){
		.dev=dev,
		.name="qcom-dp",
		.ops=&qcom_dp_bridge_ops,
		.private=dp,
	};
	stage = "bridge registration";
	if((r=display_bridge_register(pipeline,&dp->bridge))!=0)goto fail;
	dp->bridge_registered=true;
	connector_type=dp->variant->edp?DISPLAY_CONNECTOR_EDP:DISPLAY_CONNECTOR_DISPLAYPORT;
	dp->connector=(display_connector){
		.dev=dev,
		.name=dp->variant->edp?"eDP-1":"DP-1",
		.ops=&qcom_dp_connector_ops,
		.type=connector_type,
		.require_modes = dp->mst_only,
		.bridge=&dp->bridge,
		.private=dp,
	};
	stage = "connector registration";
	if((r=display_connector_register(pipeline,&dp->connector))!=0)goto fail;
	dp->connector_registered=true;
	stage = "output initialization";
	{
		char connector_key[DISPLAY_RECORD_CONNECTOR_KEY_MAX];
		int written=snprintf(connector_key,sizeof(connector_key),
			"qcom-dp:%s#connector=%s",dev->id,dp->connector.name);
		if(written<0||(size_t)written>=sizeof(connector_key)){
			r=ENAMETOOLONG;
			goto fail;
		}
		r = display_device_set_identity(&dp->output.display, connector_key,
			dp->variant->edp ? DISPLAY_ENDPOINT_ROLE_INTERNAL :
			DISPLAY_ENDPOINT_ROLE_EXTERNAL,
			DISPLAY_ENDPOINT_SCANOUT_INDEPENDENT);
		if (r)
			goto fail;
	}
	r=display_output_init(
		&dp->output,
		dev,
		pipeline,
		dp->plane,
		dp->crtc,
		&dp->encoder,
		&dp->connector,
		NULL,
		0
	);
	if(r)goto fail;
	dp->output_initialized=true;
	r = qcom_dp_streams_register(dp);
	if (r)
		dev_warn(dev, "MST stream outputs unavailable: %s", strerror(r));
	stage = "link event worker";
	r = qcom_dp_events_start(dp);
	if (r)
		goto fail;
	stage = "DMA handoff";
	if((r=device_dma_handoff_register(&dp->handoff,dev,qcom_dp_handoff_stop))!=0)goto fail;
	dp->dma_handoff_registered=true;
	dev_info(
		dev,
		"%s %s controller v%u.%u, %u lane%s",
		dp->variant->name,
		dp->variant->edp?"eDP":"DP",
		qcom_dp_ahb_read(dp,REG_DP_HW_VERSION)>>28,
		(qcom_dp_ahb_read(dp,REG_DP_HW_VERSION)>>16)&0xfffU,
		dp->source_lanes,
		dp->source_lanes==1?"":"s"
	);
	return 0;
fail:
	/* A deferral is retried once its supplier probes; it is not a failure. */
	if (r != EPROBE_DEFER)
		dev_error(dev, "DP %s failed: %s", stage, strerror(r));
	{
		int cleanup=dp_release(dp);
		if(cleanup){
			dev->remove_pending=true;
			return cleanup;
		}
	}
	return r;
}

static int qcom_dp_remove(device*dev){
	qcom_dp*dp=dev?dev->data:NULL;
	if(dp)return dp_release(dp);
	return EINVAL;
}

static const qcom_dp_variant dp_generic={
	.name="Qualcomm",
	.max_rate_khz=810000,
	.wide_bus=true,
};

static const qcom_dp_variant dp_sdm845={
	.name="SDM845",
	.max_rate_khz=810000,
};

static const qcom_dp_variant dp_mst = {
	.name = "Qualcomm",
	.max_rate_khz = 810000,
	.wide_bus = true,
	.mst = true,
};

static const qcom_dp_variant edp_generic={
	.name="Qualcomm",
	.max_rate_khz=810000,
	.edp=true,
	.wide_bus=true,
};

static const of_match qcom_dp_of_match[]={
	{"qcom,glymur-dp",&dp_generic},
	{"qcom,sa8775p-dp",&dp_generic},
	{"qcom,sc7180-dp",&dp_generic},
	{"qcom,sc7280-dp",&dp_generic},
	{"qcom,sc7280-edp",&edp_generic},
	{"qcom,sc8180x-dp",&dp_generic},
	{"qcom,sc8180x-edp",&edp_generic},
	{"qcom,sc8280xp-dp",&dp_generic},
	{"qcom,sc8280xp-edp",&edp_generic},
	{"qcom,sdm845-dp",&dp_sdm845},
	{"qcom,sm8350-dp",&dp_generic},
	{ "qcom,sm8650-dp", &dp_mst },
	{"qcom,x1e80100-dp",&dp_generic},
	{"qcom,qcs8300-dp",&dp_generic},
	{"qcom,sm6350-dp",&dp_generic},
	{"qcom,sar2130p-dp",&dp_generic},
	{"qcom,sm7150-dp",&dp_generic},
	{"qcom,sm8150-dp",&dp_generic},
	{"qcom,sm8250-dp",&dp_generic},
	{"qcom,sm8450-dp",&dp_generic},
	{"qcom,sm8550-dp",&dp_generic},
	{"qcom,sm6150-dp",&dp_generic},
	{"qcom,eliza-dp",&dp_generic},
	{ "qcom,sm8750-dp", &dp_mst },
	{NULL,NULL},
};

static display_driver qcom_dp_driver = {
	.driver = {
		.id = "qcom-dp",
		.name = "Qualcomm DisplayPort controller",
		.type = DRIVER_DISPLAY,
		.data_size = sizeof(qcom_dp),
		.probe = qcom_dp_probe,
		.remove = qcom_dp_remove,
		.of = (of_match *)qcom_dp_of_match,
		.features = {
			.mmio = true,
			.translatable = true,
			.irq = true,
		},
	},
	.ops = &display_pipeline_ops,
};

REGISTER_DRIVER(qcom_dp_driver);
