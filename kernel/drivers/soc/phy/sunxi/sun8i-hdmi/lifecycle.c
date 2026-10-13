/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sun8i-hdmi-internal.h"

#define PHY_REXT_CTRL 0x0004
#define PHY_ANA_CFG1  0x0020
#define PHY_PLL_CFG1  0x002c
#define REXT_ENABLE   BIT(31)
#define ANA1_LDOEN    BIT(2)
#define ANA1_ENVBS    BIT(1)
#define ANA1_ENBI     BIT(0)

static void sun8i_phy_power_off(phy*lane){
	sun8i_hdmi_phy*p=lane?lane->private:NULL;
	if(!p||!p->variant)return;
	if(p->variant->kind==SUN8I_PHY_H3){
		sun8i_phy_write(p,PHY_ANA_CFG1,ANA1_LDOEN|ANA1_ENVBS|ANA1_ENBI);
		sun8i_phy_write(p,PHY_PLL_CFG1,0);
	}else if(p->controller_ops){
		if(!p->controller_ops->gen2_txpwron||!p->controller_ops->gen2_pddq)return;
		p->controller_ops->gen2_txpwron(p->controller,false);
		p->controller_ops->gen2_pddq(p->controller,true);
		if(p->variant->kind==SUN8I_PHY_A83T)
			sun8i_phy_update(p,PHY_REXT_CTRL,REXT_ENABLE,0);
	}
}

static void sun8i_hdmi_phy_release(sun8i_hdmi_phy*p){
	if(!p)return;
	if(p->clocks_on)sun8i_phy_exit(&p->lane);
	reset_control_put(p->reset),p->reset=NULL;
	clk_put(p->pll[1]),p->pll[1]=NULL;
	clk_put(p->pll[0]),p->pll[0]=NULL;
	clk_put(p->mod),p->mod=NULL;
	clk_put(p->bus),p->bus=NULL;
}

static int sun8i_phy_mode(phy*lane,phy_mode mode,unsigned submode){
	(void)lane;
	(void)submode;
	return mode==PHY_MODE_HDMI?0:ENOTSUP;
}

static const phy_ops sun8i_hdmi_phy_ops={
	.init=sun8i_phy_init,
	.exit=sun8i_phy_exit,
	.power_on=sun8i_phy_power_on,
	.power_off=sun8i_phy_power_off,
	.set_mode=sun8i_phy_mode,
	.configure=sun8i_phy_configure,
};

static int sun8i_hdmi_phy_probe(device*dev){
	sun8i_hdmi_phy*p;
	const sun8i_hdmi_phy_variant*variant;
	uint32_t cells;
	int r;
	if(unlikely(!dev||!(p=dev->data)||!dev->of.match||!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x40))
		RET(ENODEV);
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells)RET(EINVAL);
	p->dev=dev;
	p->base=(uint8_t*)(uintptr_t)dev->res->base;
	p->variant=variant;
	p->bus=clk_get(dev,"bus");
	p->mod=clk_get(dev,"mod");
	if(!p->bus||!p->mod){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(variant->has_phy_clock){
		p->pll[0]=clk_get(dev,"pll-0");
		if(!p->pll[0]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if(variant->has_second_pll){
			p->pll[1]=clk_get(dev,"pll-1");
			if(!p->pll[1]){
				r=errno?:EPROBE_DEFER;
				goto fail;
			}
		}
	}
	p->reset=reset_control_get(dev,"phy");
	if(!p->reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	p->lane=(phy){
		.dev=dev,
		.ops=&sun8i_hdmi_phy_ops,
		.private=p,
	};
	p->lanes[0]=&p->lane;
	p->provider=(phy_provider){
		.dev=dev,
		.phys=p->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&p->provider))!=0)goto fail;
	dev_info(dev,"%s HDMI PHY provider",variant->name);
	return 0;
fail:
	sun8i_hdmi_phy_release(p);
	return r;
}

static int sun8i_hdmi_phy_remove(device*dev){
	sun8i_hdmi_phy*p=dev?dev->data:NULL;
	int r;
	if(unlikely(!p))RET(EINVAL);
	if(p->provider.registered&&(r=phy_provider_unregister(&p->provider))!=0)return r;
	sun8i_hdmi_phy_release(p);
	return 0;
}

static const sun8i_hdmi_phy_variant sun8i_a83t_phy={.kind=SUN8I_PHY_A83T,.max_pixel_clock=297000000,.name="A83T"};
static const sun8i_hdmi_phy_variant sun8i_h3_phy={.kind=SUN8I_PHY_H3,.max_pixel_clock=297000000,.name="H3",.has_phy_clock=true};
static const sun8i_hdmi_phy_variant sun8i_r40_phy={.kind=SUN8I_PHY_H3,.max_pixel_clock=297000000,.name="R40",.has_phy_clock=true,.has_second_pll=true};
static const sun8i_hdmi_phy_variant sun50i_a64_phy={.kind=SUN8I_PHY_H3,.max_pixel_clock=297000000,.name="A64",.has_phy_clock=true};
static const sun8i_hdmi_phy_variant sun50i_h6_phy={.kind=SUN8I_PHY_H6,.max_pixel_clock=594000000,.name="H6"};
static const sun8i_hdmi_phy_variant sun50i_h616_phy={.kind=SUN8I_PHY_H616,.max_pixel_clock=594000000,.name="H616"};

static const of_match sun8i_hdmi_phy_of_match[]={
	{"allwinner,sun8i-a83t-hdmi-phy",&sun8i_a83t_phy},
	{"allwinner,sun8i-h3-hdmi-phy",&sun8i_h3_phy},
	{"allwinner,sun8i-r40-hdmi-phy",&sun8i_r40_phy},
	{"allwinner,sun50i-a64-hdmi-phy",&sun50i_a64_phy},
	{"allwinner,sun50i-h6-hdmi-phy",&sun50i_h6_phy},
	{"allwinner,sun50i-h616-hdmi-phy",&sun50i_h616_phy},
	{NULL,NULL},
};

static driver sun8i_hdmi_phy_driver={
	.id="sun8i-hdmi-phy",
	.name="Allwinner HDMI PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sun8i_hdmi_phy),
	.probe=sun8i_hdmi_phy_probe,
	.remove=sun8i_hdmi_phy_remove,
	.of=(of_match*)sun8i_hdmi_phy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(sun8i_hdmi_phy_driver);
