/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm MSM MIPI-DSI device registration and component lifetime. */

#define TAG "qcom-dsi"
#include"qcom-dsi-host.h"
#include<errno.h>
#include<limits.h>
#include<kernel/core/driver.h>
#include<kernel/core/initdata.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/soc/dma.h>

static int dsi_unregister_locked(qcom_dsi *d)
{
	int r;

	d->retiring = true;
	r = dsi_power_off_pair_locked(d, dsi_bond_peer_get(d));
	if (r)
		return r;
	dsi_bond_disconnect(d);
	if (d->dpu_bound) {
		r = qcom_dpu_unbind_output(d->dpu, d->dev, &d->encoder);
		if (r)
			return r;
		d->dpu_bound = false;
	}
	if (d->connector_registered) {
		r = display_connector_unregister(&d->connector);
		if (r)
			return r;
		d->connector_registered = false;
	}
	if (d->bridge_registered) {
		r = display_bridge_unregister(&d->bridge);
		if (r)
			return r;
		d->bridge_registered = false;
		d->host.bridge = NULL;
	}
	if (d->encoder_registered) {
		r = display_encoder_unregister(&d->encoder);
		if (r)
			return r;
		d->encoder_registered = false;
	}
	if (d->host_registered) {
		r = display_mipi_dsi_host_unregister(&d->host);
		if (r)
			return r;
		d->host_registered = false;
	}
	if (d->irq_enabled) {
		irq_disable(d->irq);
		d->irq_enabled = false;
	}
	if (d->irq_registered) {
		r = irq_unregister_handler(d->irq, dsi_irq_handler, d);
		if (r)
			return r;
		d->irq_registered = false;
	}
	return 0;
}

static int dsi_unregister_components(qcom_dsi *d)
{
	bool restore_irq = false;
	int r;

	if (unlikely(!d))
		return EINVAL;
	r = dsi_bond_remove_check(d);
	if (r)
		return r;
	if (d->output_initialized) {
		if (d->irq_enabled) {
			irq_disable(d->irq);
			d->irq_enabled = false;
			restore_irq = true;
		}
		r = display_output_deinit(&d->output);
		if (r) {
			if (restore_irq) {
				irq_enable(d->irq);
				d->irq_enabled = true;
			}
			return r;
		}
		r = dsi_link_lock();
		if (r)
			return r;
		d->output_initialized = false;
		dsi_link_unlock();
	}
	if (d->panel_cleanup_pending) {
		qcom_dsi_bridge_ops.atomic_post_disable(&d->bridge);
		if (d->panel_cleanup_pending)
			return EBUSY;
	}
	/* Output deinit may invoke panel transfers and must precede this lock. */
	r = dsi_link_lock();
	if (r)
		return r;
	r = dsi_unregister_locked(d);
	dsi_link_unlock();
	return r;
}

static int qcom_dsi_probe(device *dev)
{
	qcom_dsi *d;
	device_mem *resource;
	of_node peer_node;
	irq_type type;
	unsigned irq;
	int cleanup;
	int r;
	if (!dev || !dev->data || !dev->of.match || !dev->of.match->data || !dev->res)
		return ENODEV;
	d = dev->data;
	d->variant = dev->of.match->data;
	resource = dev->res;
	if (resource->length > SIZE_MAX ||
	    resource->length < DSI_VERSION + DSI_6G_REG_SHIFT + sizeof(uint32_t))
		return ENODEV;
	d->dev = dev;
	if((r=dma_set_mask_and_coherent(dev,UINT32_MAX))!=0)return r;
	d->raw_base=(uint8_t*)(uintptr_t)resource->base;
	d->raw_length=(size_t)resource->length;
	d->tx_dma=UINT64_MAX;
	d->format=0;
	d->mode_flags=MIPI_DSI_MODE_VIDEO|MIPI_DSI_MODE_VIDEO_SYNC_PULSE;
	d->dma_trigger=DSI_TRIG_DMA_SW;
	d->channel=0;
	d->bonded=dsi_property_present(&dev->of,"qcom,dual-dsi-mode");
	d->bond_master=dsi_property_present(&dev->of,"qcom,master-dsi");
	d->sync_dual = dsi_property_present(&dev->of, "qcom,sync-dual-dsi");
	if ((d->bond_master || d->sync_dual) && !d->bonded)
		return EINVAL;
	if(d->variant->downstream&&(r=dsi_downstream_resolve(d))!=0)return r;
	spinlock_init(&d->irq_lock);
	completion_init(&d->transfer_done,"qcom-dsi-command");
	if(!d->bonded||d->bond_master){
		d->mdss=qcom_mdss_from_child(dev);
		if(!d->mdss)return EPROBE_DEFER;
		d->pipeline=qcom_mdss_pipeline(d->mdss);
		if(!d->pipeline)return EPROBE_DEFER;
		d->dpu=qcom_dpu_from_mdss(d->mdss);
		if(!d->dpu)return EPROBE_DEFER;
	}
	if((r=dsi_acquire_resources(d))!=0)goto fail_resources;
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail_resources;
	d->tx_buffer=dma_alloc_coherent(dev,DSI_TX_BUFFER_SIZE,&d->tx_dma);
	if(!d->tx_buffer){
		r=ENOMEM;
		goto fail_resources;
	}
	if(d->tx_dma>UINT32_MAX){
		r=EOVERFLOW;
		goto fail_resources;
	}
	if((r=irq_register(irq,dsi_irq_handler,d,"qcom-dsi"))!=0)goto fail_resources;
	d->irq=irq;
	d->irq_registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0&&r!=ENOTSUP)goto fail_components;
	dsi_write(d,DSI_INTR_CTRL,UINT32_MAX);
	dsi_write(d,DSI_INTR_CTRL,DSI_IRQ_MASK_ERROR);
	irq_enable(irq);
	d->irq_enabled=true;
	d->host=(display_mipi_dsi_host){
		.dev=dev,
		.ops=&qcom_dsi_host_ops,
		.private=d,
	};
	if((r=display_mipi_dsi_host_register(&d->host))!=0)goto fail_components;
	d->host_registered=true;
	if(d->downstream&&!d->downstream_active){
		dev_info(dev,"%s inactive downstream DSI host, version 0x%08x, IRQ %u",d->variant->name,d->hw_version,irq);
		return 0;
	}
	if(d->bonded&&!d->bond_master){
		dev_info(dev,"%s bonded DSI slave host, version 0x%08x, IRQ %u",d->variant->name,d->hw_version,irq);
		return 0;
	}
	d->encoder=(display_encoder){
		.dev=dev,
		.name="DSI-1",
		.ops=&qcom_dsi_encoder_ops,
		.type=DISPLAY_ENCODER_DSI,
		.private=d,
	};
	if((r=display_encoder_register(d->pipeline,&d->encoder))!=0)goto fail_components;
	d->encoder_registered=true;
	if(d->bonded){
		if((r=dsi_bond_peer_node(d,&peer_node))!=0)goto fail_components;
		r=qcom_dpu_bind_bonded_output_graph(
			d->dpu,
			dev,
			&peer_node,
			0,
			QCOM_DPU_INTF_DSI,
			&d->encoder,
			&d->plane,
			&d->crtc
		);
		if(r)goto fail_components;
	}else if(d->downstream){
		r=qcom_dpu_bind_output_topology(
			d->dpu,dev,QCOM_DPU_INTF_DSI,d->downstream_intf_id,d->downstream_mixers,&d->encoder,&d->plane,&d->crtc
		);
		if(r)goto fail_components;
	}else{
		r=qcom_dpu_bind_output_graph(d->dpu,dev,0,QCOM_DPU_INTF_DSI,&d->encoder,&d->plane,&d->crtc);
		if(r)goto fail_components;
	}
	d->dpu_bound=true;
	r=qcom_dpu_configure_output_mode(d->dpu,dev,&d->encoder,!!(d->mode_flags&MIPI_DSI_MODE_VIDEO));
	if(r)goto fail_components;
	if(d->downstream_dsc_valid){
		r=qcom_dpu_configure_output_dsc(d->dpu,dev,&d->encoder,&d->downstream_dsc,!!(d->mode_flags&MIPI_DSI_MODE_VIDEO));
		if(r)goto fail_components;
	}
	d->bridge=(display_bridge){
		.dev=dev,
		.name="qcom-dsi",
		.ops=&qcom_dsi_bridge_ops,
		.private=d,
	};
	if((r=display_bridge_register(d->pipeline,&d->bridge))!=0)goto fail_components;
	d->bridge_registered=true;
	d->host.bridge=&d->bridge;
	d->connector=(display_connector){
		.dev=dev,
		.name="DSI-1",
		.ops=&qcom_dsi_connector_ops,
		.type=DISPLAY_CONNECTOR_DSI,
		.bridge=&d->bridge,
		.private=d,
	};
	if((r=display_connector_register(d->pipeline,&d->connector))!=0)goto fail_components;
	d->connector_registered=true;
	r=display_output_init(
		&d->output,
		dev,
		d->pipeline,
		d->plane,
		d->crtc,
		&d->encoder,
		&d->connector,
		NULL,
		0
	);
	if(r)goto fail_components;
	d->output_initialized=true;
	{
		screen*output=display_get_screen(dev);
		if(!output)r=ENODEV;
		else{
			r=screen_flush(output);
			display_put_screen(output);
		}
	}
	if(r!=0){
		dev_warn(dev,"initial display flush failed: %s",strerror(r));
		goto fail_components;
	}
	dev_info(
		dev,
		"%s DSI%u %s%s host, version 0x%08x, IRQ %u",
		d->variant->name,
		(unsigned)((resource->base>>13)&1U),
		d->is_6g?"6G":"v2",
		d->bonded?" bonded master":"",
		d->hw_version,
		irq
	);
	return 0;
fail_components:
	cleanup=dsi_unregister_components(d);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
fail_resources:
	cleanup = dsi_release_resources(d);
	if (cleanup)
		dev->remove_pending = true;
	return cleanup ? cleanup : r;
}

static int qcom_dsi_remove(device*dev){
	qcom_dsi*d=dev?dev->data:NULL;
	int r;
	if(unlikely(!d))return EINVAL;
	if((r=dsi_unregister_components(d))!=0)return r;
	return dsi_release_resources(d);
}

static const qcom_dsi_variant dsi_generic={.name="Qualcomm MDSS",.force_6g=false};
static const qcom_dsi_variant dsi_6g={.name="Qualcomm MDSS",.force_6g=true};
static const qcom_dsi_variant dsi_downstream={.name="Qualcomm downstream MDSS",.downstream=true};

/* Linux matches the generic fallbacks; aliases keep standalone DT matching. */
static const of_match qcom_dsi_of_match[]={
	{"qcom,dsi-ctrl-hw-v2.2",&dsi_downstream},
	{"qcom,mdss-dsi-ctrl",&dsi_generic},
	{"qcom,dsi-ctrl-6g-qcm2290",&dsi_6g},
	{"qcom,apq8064-dsi-ctrl",&dsi_generic},
	{"qcom,eliza-dsi-ctrl",&dsi_6g},
	{"qcom,kaanapali-dsi-ctrl",&dsi_6g},
	{"qcom,msm8226-dsi-ctrl",&dsi_6g},
	{"qcom,msm8916-dsi-ctrl",&dsi_6g},
	{"qcom,msm8953-dsi-ctrl",&dsi_6g},
	{"qcom,msm8974-dsi-ctrl",&dsi_6g},
	{"qcom,msm8976-dsi-ctrl",&dsi_6g},
	{"qcom,msm8996-dsi-ctrl",&dsi_6g},
	{"qcom,msm8998-dsi-ctrl",&dsi_6g},
	{"qcom,qcm2290-dsi-ctrl",&dsi_6g},
	{"qcom,qcs8300-dsi-ctrl",&dsi_6g},
	{"qcom,sa8775p-dsi-ctrl",&dsi_6g},
	{"qcom,sar2130p-dsi-ctrl",&dsi_6g},
	{"qcom,sc7180-dsi-ctrl",&dsi_6g},
	{"qcom,sc7280-dsi-ctrl",&dsi_6g},
	{"qcom,sc8180x-dsi-ctrl",&dsi_6g},
	{"qcom,sc8280xp-dsi-ctrl",&dsi_6g},
	{"qcom,sdm660-dsi-ctrl",&dsi_6g},
	{"qcom,sdm670-dsi-ctrl",&dsi_6g},
	{"qcom,sdm845-dsi-ctrl",&dsi_6g},
	{"qcom,sm6115-dsi-ctrl",&dsi_6g},
	{"qcom,sm6125-dsi-ctrl",&dsi_6g},
	{"qcom,sm6150-dsi-ctrl",&dsi_6g},
	{"qcom,sm6350-dsi-ctrl",&dsi_6g},
	{"qcom,sm6375-dsi-ctrl",&dsi_6g},
	{"qcom,sm7150-dsi-ctrl",&dsi_6g},
	{"qcom,sm8150-dsi-ctrl",&dsi_6g},
	{"qcom,sm8250-dsi-ctrl",&dsi_6g},
	{"qcom,sm8350-dsi-ctrl",&dsi_6g},
	{"qcom,sm8450-dsi-ctrl",&dsi_6g},
	{"qcom,sm8550-dsi-ctrl",&dsi_6g},
	{"qcom,sm8650-dsi-ctrl",&dsi_6g},
	{"qcom,sm8750-dsi-ctrl",&dsi_6g},
	{NULL,NULL},
};

static display_driver qcom_dsi_driver={
	.driver={
		.id="qcom-dsi",
		.name="Qualcomm MSM MIPI-DSI",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(qcom_dsi),
		.probe=qcom_dsi_probe,
		.remove=qcom_dsi_remove,
		.of=(of_match*)qcom_dsi_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
			.console=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(qcom_dsi_driver);
