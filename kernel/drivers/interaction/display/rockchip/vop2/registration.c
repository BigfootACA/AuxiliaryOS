/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop2"
#include"rockchip-vop2.h"

static const char*const vop2_plane_names[VOP2_MAX_VPS]={
	"vop2-primary-0","vop2-primary-1","vop2-primary-2","vop2-primary-3",
};

static const char*const vop2_crtc_names[VOP2_MAX_VPS]={
	"vop2-vp0","vop2-vp1","vop2-vp2","vop2-vp3",
};

static const char*const vop2_dclk_names[VOP2_MAX_VPS]={
	"dclk_vp0","dclk_vp1","dclk_vp2","dclk_vp3",
};

static int rockchip_vop2_probe(device*dev){
	const rockchip_vop2_variant*variant;
	rockchip_vop2*vop;
	irq_type type;
	unsigned irq;
	uint32_t version;
	int r;
	if(unlikely(!dev||!dev->of.match||!dev->res||dev->res->length<0x2000U))RET(ENODEV);
	vop=dev->data;
	variant=dev->of.match->data;
	if(unlikely(!vop||!variant))RET(ENODEV);
	if(active_vop2&&active_vop2!=vop)RET(EBUSY);
	vop->dev=dev;
	vop->base=(uint8_t*)(uintptr_t)dev->res->base;
	vop->variant=variant;
	spinlock_init(&vop->reg_lock);
	if((r=display_pipeline_init(&vop->pipeline,dev,"rockchip-vop2"))!=0)return r;
	vop->aclk=clk_get(dev,"aclk");
	vop->hclk=clk_get(dev,"hclk");
	if(!vop->aclk||!vop->hclk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(vop->aclk))!=0)goto fail;
	if((r=clk_prepare_enable(vop->hclk))!=0){
		clk_disable_unprepare(vop->aclk);
		goto fail;
	}
	vop->clocks_on=true;
	version=vop2_read(vop,VOP2_VERSION_INFO);
	if(version&&version!=variant->version)
		dev_warn(dev,"VOP2 version 0x%08x, expected 0x%08x",version,variant->version);
	if(variant->soc_id==3566U)vop2_write(vop,VOP2_OTP_WIN_EN,1);
	vop2_update(vop,VOP2_SYS_AUTO_GATING_CTRL,VOP2_AUTO_GATING,0);
	vop2_write(vop,VOP2_REG_CFG_DONE,VOP2_CFG_GLOBAL_EN);
	vop2_setup_overlay(vop);
	for(unsigned i=0;i<variant->nr_vps;i++){
		rockchip_vop2_plane*p=&vop->planes[i];
		rockchip_vop2_vp*vp=&vop->vps[i];
		p->vop=vop;
		p->vp_id=i;
		p->window_base=variant->window_base[i];
		vop2_plane_init_mappings(p);
		p->plane=(display_plane){
			.dev=dev,
			.name=vop2_plane_names[i],
			.ops=&vop2_plane_ops,
			.type=DISPLAY_PLANE_PRIMARY,
			.max_layers=VOP2_MAX_REGIONS,
			.private=p,
		};
		if((r=display_plane_register(&vop->pipeline,&p->plane))!=0)goto fail;
		vp->vop=vop;
		vp->id=i;
		completion_init(&vp->hold_done,"vop2-hold");
		vp->dclk=clk_get(dev,vop2_dclk_names[i]);
		if(!vp->dclk){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		vp->crtc=(display_crtc){
			.dev=dev,
			.name=vop2_crtc_names[i],
			.ops=&vop2_crtc_ops,
			.channel=i,
			.primary=&p->plane,
			.private=vp,
		};
		if((r=display_crtc_register(&vop->pipeline,&vp->crtc))!=0)goto fail;
		p->plane.possible_crtcs=BIT(vp->crtc.index);
		vop2_write(vop,VOP2_VP_BASE(i)+VOP2_VP_DSP_CTRL,VOP2_DSP_STANDBY);
		vop2_write(vop,VOP2_VP_INT_EN(i),0xffff0000U);
		vop2_write(vop,VOP2_VP_INT_CLR(i),UINT32_MAX);
	}
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if((r=irq_register(irq,vop2_irq,vop,"rockchip-vop2"))!=0)goto fail;
	vop->irq=irq;
	vop->irq_registered=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0)goto fail;
	irq_enable(irq);
	vop->irq_enabled=true;
	active_vop2=vop;
	dev_info(dev,"%s VOP2: %u video ports, IRQ %u",variant->name,variant->nr_vps,irq);
	return 0;
fail:
	vop2_probe_cleanup(vop);
	return r;
}

static int vop2_restore_irq(rockchip_vop2*vop){
	int r;
	if((r=irq_register(vop->irq,vop2_irq,vop,"rockchip-vop2"))!=0)return r;
	vop->irq_registered=true;
	irq_enable(vop->irq);
	vop->irq_enabled=true;
	return 0;
}

static int rockchip_vop2_remove(device*dev){
	rockchip_vop2*vop=dev?dev->data:NULL;
	uintn_t flags;
	int restore;
	int r;
	if(unlikely(!vop||!vop->variant))return EINVAL;
	flags=spinlock_lock_irqsave(&vop->pipeline.lock);
	if(vop->pipeline.output_count||vop->pipeline.encoder_count||vop->pipeline.connector_count||vop->pipeline.bridge_count)r=EBUSY;
	else r=0;
	spinlock_unlock_irqrestore(&vop->pipeline.lock,flags);
	if(r)return r;
	for(unsigned i=0;i<vop->variant->nr_vps;i++)
		if(vop->vps[i].crtc.enabled||(vop->vps[i].clock_on&&!vop->vps[i].stopped))return EBUSY;
	if(vop->irq_enabled){
		irq_disable(vop->irq);
		vop->irq_enabled=false;
	}
	if(vop->irq_registered){
		if((r=irq_unregister_handler(vop->irq,vop2_irq,vop))!=0){
			irq_enable(vop->irq);
			vop->irq_enabled=true;
			return r;
		}
		vop->irq_registered=false;
	}
	if((r=vop2_unregister_pipeline(vop))!=0){
		restore=vop2_restore_irq(vop);
		return restore?:r;
	}
	if(active_vop2==vop)active_vop2=NULL;
	vop2_put_clocks(vop);
	return 0;
}

static const rockchip_vop2_variant rk3566_vop2={
	.name="RK3566",
	.version=0x40158023U,
	.soc_id=3566,
	.nr_vps=3,
	.max_width={4096,2048,1920},
	.max_height={2304,1536,1080},
	.window_base={0x1c00,0x1e00,0x1800},
	.layer_sel={3,7,2},
	.axi_yrgb={1,2,3},
	.axi_uv={4,5,6},
	.bg_delay={42,40,40},
};

static const rockchip_vop2_variant rk3568_vop2={
	.name="RK3568",
	.version=0x40158023U,
	.soc_id=3568,
	.nr_vps=3,
	.max_width={4096,2048,1920},
	.max_height={2304,1536,1080},
	.window_base={0x1c00,0x1e00,0x1800},
	.layer_sel={3,7,2},
	.axi_yrgb={1,2,3},
	.axi_uv={4,5,6},
	.bg_delay={42,40,40},
};

static const rockchip_vop2_variant rk3576_vop2={
	.name="RK3576",
	.version=0x50199765U,
	.soc_id=3576,
	.nr_vps=3,
	.max_width={4096,2560,1920},
	.max_height={2304,1600,1080},
	.window_base={0x1800,0x1a00,0x1c00},
	.layer_sel={2,2,2},
	.axi_bus={0,0,1},
	.axi_yrgb={0x10,0x12,0x0a},
	.axi_uv={0x11,0x13,0x0b},
	.bg_delay={20,16,16},
	.direct_window_mux=true,
};

static const rockchip_vop2_variant rk3588_vop2={
	.name="RK3588",
	.version=0x40176786U,
	.soc_id=3588,
	.nr_vps=4,
	.max_width={4096,4096,4096,2048},
	.max_height={2304,2304,2304,1536},
	.window_base={0x1800,0x1a00,0x1c00,0x1e00},
	.layer_sel={2,3,6,7},
	.axi_bus={0,0,1,1},
	.axi_yrgb={0x0a,0x0c,0x0a,0x0c},
	.axi_uv={0x0b,0x01,0x0b,0x0d},
	.bg_delay={54,54,52,52},
};

static const of_match rockchip_vop2_of_match[]={
	{"rockchip,rk3566-vop",&rk3566_vop2},
	{"rockchip,rk3568-vop",&rk3568_vop2},
	{"rockchip,rk3576-vop",&rk3576_vop2},
	{"rockchip,rk3588-vop",&rk3588_vop2},
	{NULL,NULL},
};

static driver rockchip_vop2_driver={
	.id="rockchip-vop2",
	.name="Rockchip VOP2 display controller",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_vop2),
	.probe=rockchip_vop2_probe,
	.remove=rockchip_vop2_remove,
	.of=(of_match*)rockchip_vop2_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rockchip_vop2_driver);
