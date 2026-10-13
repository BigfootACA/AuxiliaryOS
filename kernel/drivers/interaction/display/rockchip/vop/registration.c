/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop"
#include"rockchip-vop.h"

static int rockchip_vop_assign_pipe_id(rockchip_vop*vop){
	uint8_t requested=vop->variant->pipe_id;
	if(requested!=UINT8_MAX){
		for(size_t i=0;i<rockchip_vop_instance_count;i++)
			if(rockchip_vop_instances[i]&&rockchip_vop_instances[i]->pipe_id==requested)RET(EBUSY);
		vop->pipe_id=requested;
		return 0;
	}
	for(uint8_t candidate=0;candidate<RK_VOP_MAX_DEVICES;candidate++){
		bool used=false;
		for(size_t i=0;i<rockchip_vop_instance_count;i++)
			if(rockchip_vop_instances[i]&&rockchip_vop_instances[i]->pipe_id==candidate)used=true;
		if(!used){
			vop->pipe_id=candidate;
			return 0;
		}
	}
	RET(ENOSPC);
}

static int rockchip_vop_probe(device*dev){
	const rockchip_vop_variant*variant;
	rockchip_vop*vop;
	irq_type type;
	unsigned irq;
	uint32_t version;
	bool pipeline_created=false;
	bool plane_registered=false;
	bool crtc_registered=false;
	int r;
	if(unlikely(!dev||!dev->of.match||!dev->res))RET(ENODEV);
	vop=dev->data;
	variant=dev->of.match->data;
	if(unlikely(!vop||!variant||dev->res->length<variant->resource_length))RET(ENODEV);
	if(rockchip_vop_instance_count>=RK_VOP_MAX_DEVICES)RET(ENOSPC);
	vop->dev=dev;
	vop->base=(uint8_t*)(uintptr_t)dev->res->base;
	vop->variant=variant;
	if((r=rockchip_vop_assign_pipe_id(vop))!=0)return r;
	spinlock_init(&vop->reg_lock);
	if(!rockchip_vop_legacy_pipeline.initialized){
		if((r=display_pipeline_init(&rockchip_vop_legacy_pipeline,dev,"rockchip-vop"))!=0)return r;
		pipeline_created=true;
	}
	if((r=vop_get_resources(vop))!=0)goto fail;
	version=variant->version_offset?vop_read(vop,variant->version_offset)&0xffffU:0;
	if(variant->version&&version&&version!=variant->version)
		dev_warn(dev,"VOP version 0x%04x, expected 0x%04x",version,variant->version);
	vop_field_write(vop,&variant->irq.enable,0);
	vop_field_write(vop,&variant->irq.clear,variant->irq.clear.mask);
	vop_field_write(vop,&variant->global_regdone,1);
	vop_field_write(vop,&variant->standby,1);
	vop_disable_windows(vop);
	vop_cfg_done(vop);
	if((r=vop_pulse_reset(vop->dclk_reset,&vop->dclk_deasserted))!=0)goto fail;
	vop->primary.vop=vop;
	vop->primary.plane=(display_plane){
		.dev=dev,
		.name=vop->pipe_id?"vop-lit-primary":"vop-big-primary",
		.ops=&vop_plane_ops,
		.type=DISPLAY_PLANE_PRIMARY,
		.max_layers=variant->windows,
		.private=&vop->primary,
	};
	if((r=display_plane_register(&rockchip_vop_legacy_pipeline,&vop->primary.plane))!=0)goto fail;
	plane_registered=true;
	vop->crtc=(display_crtc){
		.dev=dev,
		.name=vop->pipe_id?"vop-lit":"vop-big",
		.ops=&vop_crtc_ops,
		.channel=vop->pipe_id,
		.primary=&vop->primary.plane,
		.private=vop,
	};
	if((r=display_crtc_register(&rockchip_vop_legacy_pipeline,&vop->crtc))!=0)goto fail;
	crtc_registered=true;
	vop->primary.plane.possible_crtcs=BIT(vop->crtc.index);
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,vop_irq,vop,"rockchip-vop"))!=0)goto fail;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	vop->irq=irq;
	vop->irq_registered=true;
	irq_enable(irq);
	rockchip_vop_instances[rockchip_vop_instance_count++]=vop;
	dev_info(dev,"%s legacy VOP: %u window(s), pipeline %u, IRQ %u",variant->name,variant->windows,vop->pipe_id,irq);
	return 0;
fail:
	if(vop->irq_registered){
		irq_disable(vop->irq);
		(void)irq_unregister_handler(vop->irq,vop_irq,vop);
		vop->irq_registered=false;
	}
	if(crtc_registered)(void)display_crtc_unregister(&vop->crtc);
	if(plane_registered)(void)display_plane_unregister(&vop->primary.plane);
	vop_put_resources(vop);
	if(pipeline_created)(void)display_pipeline_deinit(&rockchip_vop_legacy_pipeline);
	return r;
}

static int rockchip_vop_remove(device*dev){
	rockchip_vop*vop=dev?dev->data:NULL;
	size_t index;
	int restore;
	int r;
	if(unlikely(!vop||!vop->variant))RET(EINVAL);
	if(vop_pipeline_busy_for(vop))RET(EBUSY);
	if(vop->irq_registered){
		irq_disable(vop->irq);
		if((r=irq_unregister_handler(vop->irq,vop_irq,vop))!=0){
			irq_enable(vop->irq);
			return r;
		}
		vop->irq_registered=false;
	}
	if((r=display_crtc_unregister(&vop->crtc))!=0)goto restore_irq;
	if((r=display_plane_unregister(&vop->primary.plane))!=0)goto restore_irq;
	for(index=0;index<rockchip_vop_instance_count&&rockchip_vop_instances[index]!=vop;index++);
	if(index==rockchip_vop_instance_count){
		r=ENOENT;
		goto restore_irq;
	}
	for(size_t i=index+1U;i<rockchip_vop_instance_count;i++)rockchip_vop_instances[i-1U]=rockchip_vop_instances[i];
	rockchip_vop_instances[--rockchip_vop_instance_count]=NULL;
	vop_put_resources(vop);
	if(!rockchip_vop_instance_count){
		r=display_pipeline_deinit(&rockchip_vop_legacy_pipeline);
		if(r)return r;
	}
	return 0;
restore_irq:
	if(!vop->irq_registered){
		restore=irq_register(vop->irq,vop_irq,vop,"rockchip-vop");
		if(!restore){
			vop->irq_registered=true;
			irq_enable(vop->irq);
		}
	}
	return r;
}

static driver rockchip_vop_driver={
	.id="rockchip-vop",
	.name="Rockchip legacy VOP display controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_vop),
	.probe=rockchip_vop_probe,
	.remove=rockchip_vop_remove,
	.of=(of_match*)rockchip_vop_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rockchip_vop_driver);
