/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Rockchip glue for the Synopsys DW-HDMI transmitter.
 */

#define TAG "rockchip-dw-hdmi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"../bridge/dw-hdmi.h"
#include<kernel/soc/clock.h>
#include<kernel/core/irq.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include"rockchip.h"

#define RK_HDMI_MAX_CLOCKS 8U
#define RK_HDMI_SUPPLY_COUNT 2U
#define RK3288_GRF_SOC_CON6 0x025cU
#define RK3288_HDMI_LCDC_SEL BIT(4)
#define RK3399_GRF_SOC_CON20 0x6250U
#define RK3399_HDMI_LCDC_SEL BIT(6)
#define RK3568_GRF_VO_CON1 0x0364U
#define RK3568_HDMI_SDAIN BIT(15)
#define RK3568_HDMI_SCLIN BIT(14)

#define HDMI_PHY_CPCE_CTRL 0x06U
#define HDMI_PHY_CKSYMTXCTRL 0x09U
#define HDMI_PHY_VLEVCTRL 0x0eU
#define HDMI_PHY_CURRCTRL 0x10U
#define HDMI_PHY_PLLPHBYCTRL 0x13U
#define HDMI_PHY_GMPCTRL 0x15U
#define HDMI_PHY_MSM_CTRL 0x17U
#define HDMI_PHY_TXTERM 0x19U
#define HDMI_PHY_CKCALCTRL 0x05U
#define HDMI_PHY_CKCAL_OVERRIDE BIT(15)
#define HDMI_PHY_MSM_FB_CLK (3U<<1)
#define HDMI_PHY_I2C_ADDRESS 0x69U

typedef struct rockchip_hdmi_variant{
	const char*name;
	uint32_t max_clock_khz;
	int32_t lcdsel_reg;
	uint32_t lcdsel_mask;
	bool rk3568_io;
	bool prefer_external_phy;
}rockchip_hdmi_variant;

typedef struct rockchip_mpll_entry{
	uint32_t max_clock;
	uint16_t cpce;
	uint16_t gmp;
}rockchip_mpll_entry;

typedef struct rockchip_phy_entry{
	uint32_t max_clock;
	uint16_t sym;
	uint16_t term;
	uint16_t vlev;
}rockchip_phy_entry;

typedef struct rockchip_internal_hdmi_phy{
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	void*controller;
	const phy_hdmi_controller_ops*controller_ops;
	uint64_t pixel_clock;
	bool configured;
	bool powered;
}rockchip_internal_hdmi_phy;

typedef struct rockchip_dw_hdmi{
	/* display_output must remain first for display_from_device(). */
	display_output output;
	device*dev;
	const rockchip_hdmi_variant*variant;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	regmap*grf;
	clk*clocks[RK_HDMI_MAX_CLOCKS];
	clk*ref;
	size_t clock_count;
	regulator*supplies[RK_HDMI_SUPPLY_COUNT];
	phy*hdmi_phy;
	rockchip_internal_hdmi_phy internal_phy;
	dw_hdmi*controller;
	unsigned vp_id;
	unsigned port;
	bool clocks_on;
	bool supplies_on[RK_HDMI_SUPPLY_COUNT];
	bool internal_phy_registered;
}rockchip_dw_hdmi;

static const rockchip_mpll_entry rockchip_mpll[]={
	{30666000U,0x00b3,0x0000},{36800000U,0x00b3,0x0000},
	{46000000U,0x00b3,0x0000},{61333000U,0x0072,0x0001},
	{73600000U,0x0072,0x0001},{92000000U,0x0072,0x0001},
	{122666000U,0x0051,0x0002},{147200000U,0x0051,0x0002},
	{184000000U,0x0051,0x0002},{226666000U,0x0040,0x0003},
	{272000000U,0x0040,0x0003},{340000000U,0x0040,0x0003},
	{600000000U,0x1a40,0x0003},
};

static const rockchip_phy_entry rockchip_phy_table[]={
	{74250000U,0x8009,0x0004,0x0272},
	{165000000U,0x802b,0x0004,0x0209},
	{297000000U,0x8039,0x0005,0x028d},
	{594000000U,0x8039,0x0000,0x019d},
};

static int rk_hdmi_phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	(void)submode;
	return lane&&mode==PHY_MODE_HDMI?0:EINVAL;
}

static int rk_hdmi_phy_write(
	const phy_hdmi_controller_ops*ops,void*controller,uint16_t value,uint8_t reg
){
	if(ops&&ops->i2c_write)return ops->i2c_write(controller,value,reg);
	return ENOTSUP;
}

static int rk_hdmi_phy_program(
	rockchip_internal_hdmi_phy*priv,const rockchip_mpll_entry*mpll,const rockchip_phy_entry*cfg
){
	const phy_hdmi_controller_ops*ops=priv->controller_ops;
	void*controller=priv->controller;
	int r;
	if(ops->gen2_txpwron)ops->gen2_txpwron(controller,false);
	if(ops->gen2_pddq)ops->gen2_pddq(controller,true);
	if(ops->gen2_reset)ops->gen2_reset(controller);
	if((r=ops->i2c_set_addr(controller,HDMI_PHY_I2C_ADDRESS))!=0)return r;
	if((r=rk_hdmi_phy_write(ops,controller,mpll->cpce,HDMI_PHY_CPCE_CTRL))!=0)return r;
	if((r=rk_hdmi_phy_write(ops,controller,mpll->gmp,HDMI_PHY_GMPCTRL))!=0)return r;
	if((r=rk_hdmi_phy_write(ops,controller,0,HDMI_PHY_CURRCTRL))!=0)return r;
	if((r=rk_hdmi_phy_write(ops,controller,0,HDMI_PHY_PLLPHBYCTRL))!=0)return r;
	if((r=rk_hdmi_phy_write(ops,controller,HDMI_PHY_MSM_FB_CLK,HDMI_PHY_MSM_CTRL))!=0)return r;
	if((r=rk_hdmi_phy_write(ops,controller,cfg->term,HDMI_PHY_TXTERM))!=0)return r;
	if((r=rk_hdmi_phy_write(ops,controller,cfg->sym,HDMI_PHY_CKSYMTXCTRL))!=0)return r;
	if((r=rk_hdmi_phy_write(ops,controller,cfg->vlev,HDMI_PHY_VLEVCTRL))!=0)return r;
	return rk_hdmi_phy_write(ops,controller,HDMI_PHY_CKCAL_OVERRIDE,HDMI_PHY_CKCALCTRL);
}

static int rk_hdmi_phy_configure(phy*lane,const void*options){
	rockchip_internal_hdmi_phy*priv=lane?lane->private:NULL;
	const phy_configure_opts_hdmi*opts=options;
	const rockchip_mpll_entry*mpll=NULL;
	const rockchip_phy_entry*cfg=NULL;
	bool invalid=!priv||!opts||!opts->pixel_clock||!opts->controller||!opts->controller_ops;
	if(!invalid)invalid=!opts->controller_ops->i2c_set_addr||!opts->controller_ops->i2c_write;
	if(unlikely(invalid))RET(EINVAL);
	for(size_t i=0;i<ARRAY_SIZE(rockchip_mpll);i++)
		if(opts->pixel_clock<=rockchip_mpll[i].max_clock){
			mpll=&rockchip_mpll[i];
			break;
		}
	for(size_t i=0;i<ARRAY_SIZE(rockchip_phy_table);i++)
		if(opts->pixel_clock<=rockchip_phy_table[i].max_clock){
			cfg=&rockchip_phy_table[i];
			break;
		}
	if(!mpll||!cfg)RET(ERANGE);
	priv->controller=opts->controller,priv->controller_ops=opts->controller_ops;
	/* The Synopsys HDMI PHY initialization sequence is required twice. */
	CHKRET(rk_hdmi_phy_program(priv,mpll,cfg));
	CHKRET(rk_hdmi_phy_program(priv,mpll,cfg));
	priv->pixel_clock=opts->pixel_clock,priv->configured=true;
	return 0;
}

static int rk_hdmi_phy_power_on(phy*lane){
	rockchip_internal_hdmi_phy*priv=lane?lane->private:NULL;
	if(unlikely(!priv||!priv->configured||!priv->controller_ops))RET(EINVAL);
	if(priv->controller_ops->gen2_txpwron)
		priv->controller_ops->gen2_txpwron(priv->controller,true);
	if(priv->controller_ops->gen2_pddq)
		priv->controller_ops->gen2_pddq(priv->controller,false);
	usleep(1000);
	priv->powered=true;
	return 0;
}

static void rk_hdmi_phy_power_off(phy*lane){
	rockchip_internal_hdmi_phy*priv=lane?lane->private:NULL;
	if(!priv||!priv->controller_ops)return;
	if(priv->controller_ops->gen2_txpwron)
		priv->controller_ops->gen2_txpwron(priv->controller,false);
	if(priv->controller_ops->gen2_pddq)
		priv->controller_ops->gen2_pddq(priv->controller,true);
	priv->powered=false;
}

static const phy_ops rk_internal_hdmi_phy_ops={
	.power_on=rk_hdmi_phy_power_on,
	.power_off=rk_hdmi_phy_power_off,
	.set_mode=rk_hdmi_phy_set_mode,
	.configure=rk_hdmi_phy_configure,
};

static int rk_internal_hdmi_phy_register(rockchip_dw_hdmi*hdmi){
	rockchip_internal_hdmi_phy*priv=&hdmi->internal_phy;
	priv->lane=(phy){
		.dev=hdmi->dev,
		.ops=&rk_internal_hdmi_phy_ops,
		.private=priv,
	};
	priv->lanes[0]=&priv->lane;
	priv->provider=(phy_provider){
		.dev=hdmi->dev,
		.phys=priv->lanes,
		.count=1,
		.cells=0,
	};
	CHKRET(phy_provider_register(&priv->provider));
	hdmi->hdmi_phy=&priv->lane,hdmi->internal_phy_registered=true;
	return 0;
}

static int rk_hdmi_mode_valid(void*private,const display_timing*timing){
	rockchip_dw_hdmi*hdmi=private;
	int64_t rounded;
	uint64_t requested;
	bool invalid=!hdmi||!timing||!hdmi->variant;
	if(!invalid)invalid=timing->clock_khz>hdmi->variant->max_clock_khz;
	if(unlikely(invalid))RET(ERANGE);
	requested=(uint64_t)timing->clock_khz*1000U;
	if(hdmi->ref&&(rounded=clk_round_rate(hdmi->ref,requested))>=0){
		uint64_t actual=(uint64_t)rounded;
		if(actual>requested+requested/1000U||actual+requested/1000U<requested)RET(ERANGE);
	}
	return 0;
}

static int rk_hdmi_enable(void*private,const display_timing*timing){
	rockchip_dw_hdmi*hdmi=private;
	uint32_t value;
	int r;
	if(unlikely(!hdmi||!timing))RET(EINVAL);
	CHKRET(rockchip_display_select_output(hdmi->crtc,ROCKCHIP_DISPLAY_OUTPUT_HDMI,hdmi->port));
	if(hdmi->ref){
		r=clk_set_rate(hdmi->ref,(uint64_t)timing->clock_khz*1000U);
		if(r&&r!=ENOTSUP)return r;
	}
	if(hdmi->variant->lcdsel_reg>=0&&hdmi->grf){
		value=hdmi->variant->lcdsel_mask<<16;
		if(hdmi->vp_id)value|=hdmi->variant->lcdsel_mask;
		CHKRET(regmap_write(hdmi->grf,(uint32_t)hdmi->variant->lcdsel_reg,value));
	}
	return 0;
}

static void rk_hdmi_disable(void*private){
	(void)private;
}

static int rk_hdmi_enable_clocks(rockchip_dw_hdmi*hdmi){
	static const char*const names[]={
		"iahb","isfr","cec","ref","vpll","grf","hclk_vo","hclk_vo1",
	};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		clk*clock;
		if(i<2U)clock=clk_get(hdmi->dev,names[i]);
		else clock=clk_get_optional(hdmi->dev,names[i]);
		if(!clock){
			int r=errno;
			if(i>=2U&&!r)continue;
			if(!r)r=EPROBE_DEFER;
			for(size_t j=0;j<hdmi->clock_count;j++){
				clk_put(hdmi->clocks[j]);
				hdmi->clocks[j]=NULL;
			}
			hdmi->clock_count=0,hdmi->ref=NULL;
			return r;
		}
		if(hdmi->clock_count>=ARRAY_SIZE(hdmi->clocks))RET(EOVERFLOW);
		hdmi->clocks[hdmi->clock_count++]=clock;
		if(!strcmp(names[i],"ref")||(!hdmi->ref&&!strcmp(names[i],"vpll")))
			hdmi->ref=clock;
	}
	for(size_t i=0;i<hdmi->clock_count;i++){
		int r=clk_prepare_enable(hdmi->clocks[i]);
		if(r){
			while(i--)clk_disable_unprepare(hdmi->clocks[i]);
			for(size_t j=0;j<hdmi->clock_count;j++){
				clk_put(hdmi->clocks[j]);
				hdmi->clocks[j]=NULL;
			}
			hdmi->clock_count=0,hdmi->ref=NULL;
			return r;
		}
	}
	hdmi->clocks_on=true;
	return 0;
}

static void rk_hdmi_put_clocks(rockchip_dw_hdmi*hdmi){
	if(!hdmi)return;
	if(hdmi->clocks_on){
		for(size_t i=hdmi->clock_count;i;i--)
			clk_disable_unprepare(hdmi->clocks[i-1U]);
		hdmi->clocks_on=false;
	}
	for(size_t i=0;i<hdmi->clock_count;i++){
		clk_put(hdmi->clocks[i]);
		hdmi->clocks[i]=NULL;
	}
	hdmi->clock_count=0,hdmi->ref=NULL;
}

static int rk_hdmi_enable_supplies(rockchip_dw_hdmi*hdmi){
	static const char*const names[]={"avdd-0v9","avdd-1v8"};
	int r;
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		errno=0;
		hdmi->supplies[i]=regulator_get_optional(hdmi->dev,names[i]);
		if(!hdmi->supplies[i]){
			r=errno;
			if(!r||r==ENODEV)continue;
			return r;
		}
		if((r=regulator_enable(hdmi->supplies[i]))!=0)return r;
		hdmi->supplies_on[i]=true;
	}
	return 0;
}

static int rk_hdmi_put_supplies(rockchip_dw_hdmi*hdmi){
	int r;
	if(!hdmi)return EINVAL;
	for(size_t i=RK_HDMI_SUPPLY_COUNT;i;i--){
		if(hdmi->supplies_on[i-1U]){
			if((r=regulator_disable(hdmi->supplies[i-1U]))!=0)return r;
			hdmi->supplies_on[i-1U]=false;
		}
		if(hdmi->supplies[i-1U]){
			regulator_put(hdmi->supplies[i-1U]);
			hdmi->supplies[i-1U]=NULL;
		}
	}
	return 0;
}

static int rk_hdmi_put_phy(rockchip_dw_hdmi*hdmi){
	int r;
	if(!hdmi)return EINVAL;
	if(hdmi->internal_phy_registered){
		if((r=phy_provider_unregister(&hdmi->internal_phy.provider))!=0)return r;
		hdmi->internal_phy_registered=false;
	}
	if(hdmi->hdmi_phy)phy_put(hdmi->hdmi_phy),hdmi->hdmi_phy=NULL;
	return 0;
}

static int rockchip_dw_hdmi_probe(device*dev){
	const rockchip_hdmi_variant*variant;
	rockchip_dw_hdmi*hdmi;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	irq_type type;
	uint32_t stride=1;
	unsigned irq;
	unsigned vp_id;
	int r;
	bool invalid=!dev||!(hdmi=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x5000U;
	if(unlikely(invalid))RET(ENODEV);
	if(!(pipeline=rockchip_display_pipeline()))RET(EPROBE_DEFER);
	if((r=rockchip_display_find_endpoint(dev,0,&plane,&crtc,&vp_id))!=0)
		return r==ENODEV?EPROBE_DEFER:r;
	hdmi->dev=dev,hdmi->variant=variant,hdmi->pipeline=pipeline;
	hdmi->plane=plane,hdmi->crtc=crtc,hdmi->vp_id=vp_id,hdmi->port=0;
	if((r=rk_hdmi_enable_clocks(hdmi))!=0)return r;
	if((r=rk_hdmi_enable_supplies(hdmi))!=0)goto fail;
	hdmi->grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,grf");
	if(!hdmi->grf){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(variant->rk3568_io){
		uint32_t bits=RK3568_HDMI_SDAIN|RK3568_HDMI_SCLIN;
		if((r=regmap_write(hdmi->grf,RK3568_GRF_VO_CON1,bits<<16|bits))!=0)
			goto fail;
	}
	if(variant->prefer_external_phy)hdmi->hdmi_phy=phy_get(dev,NULL);
	else hdmi->hdmi_phy=phy_get_optional(dev,NULL);
	if(!hdmi->hdmi_phy){
		if(errno){
			r=errno;
			goto fail;
		}
		if((r=rk_internal_hdmi_phy_register(hdmi))!=0)goto fail;
	}
	if((r=of_irq_get(&dev->of,0,&irq,&type))!=0)goto fail;
	if(type!=IRQ_TYPE_NONE)(void)irq_set_type(irq,type);
	if(of_read_u32(&dev->of,"reg-io-width",&stride))stride=1;
	if(stride!=1U&&stride!=4U){
		r=EINVAL;
		goto fail;
	}
	r=dw_hdmi_bind(
		&hdmi->controller,&hdmi->output,dev,(void*)(uintptr_t)dev->res->base,dev->res->length,irq,pipeline,plane,crtc,
		&(dw_hdmi_plat_data){
			.output_name="HDMI-A",
			.max_pixel_clock_khz=variant->max_clock_khz,
			.reg_stride=(uint8_t)stride,
			.private=hdmi,
			.hdmi_phy=hdmi->hdmi_phy,
			.mode_valid=rk_hdmi_mode_valid,
			.enable=rk_hdmi_enable,
			.disable=rk_hdmi_disable,
		}
	);
	if(r)goto fail;
	dev_info(dev,"%s DW-HDMI on VP%u, register stride %u, IRQ %u",variant->name,vp_id,stride,irq);
	return 0;
fail:
	{
		int probe_error=r;
		int cleanup=rk_hdmi_put_phy(hdmi);
		if(!cleanup)cleanup=rk_hdmi_put_supplies(hdmi);
		if(cleanup){
			dev->remove_pending=true;
			return cleanup;
		}
		rk_hdmi_put_clocks(hdmi);
		return probe_error;
	}
}

static int rockchip_dw_hdmi_remove(device*dev){
	rockchip_dw_hdmi*hdmi=dev?dev->data:NULL;
	int r;
	if(unlikely(!hdmi))return EINVAL;
	if(hdmi->controller){
		if((r=dw_hdmi_unbind(hdmi->controller))!=0)return r;
		hdmi->controller=NULL;
	}
	if((r=rk_hdmi_put_phy(hdmi))!=0)return r;
	if((r=rk_hdmi_put_supplies(hdmi))!=0)return r;
	rk_hdmi_put_clocks(hdmi);
	return 0;
}

static const rockchip_hdmi_variant rk3228_hdmi={.name="RK3228",.max_clock_khz=594000,.lcdsel_reg=-1,.prefer_external_phy=true};
static const rockchip_hdmi_variant rk3288_hdmi={.name="RK3288",.max_clock_khz=340000,.lcdsel_reg=RK3288_GRF_SOC_CON6,.lcdsel_mask=RK3288_HDMI_LCDC_SEL};
static const rockchip_hdmi_variant rk3328_hdmi={.name="RK3328",.max_clock_khz=594000,.lcdsel_reg=-1,.prefer_external_phy=true};
static const rockchip_hdmi_variant rk3368_hdmi={.name="RK3368",.max_clock_khz=340000,.lcdsel_reg=-1};
static const rockchip_hdmi_variant rk3399_hdmi={.name="RK3399",.max_clock_khz=594000,.lcdsel_reg=RK3399_GRF_SOC_CON20,.lcdsel_mask=RK3399_HDMI_LCDC_SEL};
static const rockchip_hdmi_variant rk3568_hdmi={.name="RK3568",.max_clock_khz=594000,.lcdsel_reg=-1,.rk3568_io=true};

static const of_match rockchip_dw_hdmi_of_match[]={
	{"rockchip,rk3228-dw-hdmi",&rk3228_hdmi},
	{"rockchip,rk3288-dw-hdmi",&rk3288_hdmi},
	{"rockchip,rk3328-dw-hdmi",&rk3328_hdmi},
	{"rockchip,rk3368-dw-hdmi",&rk3368_hdmi},
	{"rockchip,rk3399-dw-hdmi",&rk3399_hdmi},
	{"rockchip,rk3568-dw-hdmi",&rk3568_hdmi},
	{NULL,NULL},
};

static display_driver rockchip_dw_hdmi_driver={
	.driver={
		.id="rockchip-dw-hdmi",
		.name="Rockchip DW-HDMI transmitter",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(rockchip_dw_hdmi),
		.probe=rockchip_dw_hdmi_probe,
		.remove=rockchip_dw_hdmi_remove,
		.of=(of_match*)rockchip_dw_hdmi_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
			.console=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(rockchip_dw_hdmi_driver);
