/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Rockchip RK3576/RK3588 glue for Synopsys DW-HDMI-QP.
 */

#define TAG "rockchip-dw-hdmi-qp"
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
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"../bridge/dw-hdmi-qp.h"
#include<kernel/soc/clock.h>
#include<kernel/core/irq.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/reset.h>
#include<kernel/connections/gpio.h>
#include"rockchip.h"

#define RK_QP_CLOCKS 6U
#define RK_QP_RESETS 2U

#define RK3576_IOC_MISC_CON0             0xa400U
#define RK3576_HDMI_HPD_INT_MSK          BIT(2)
#define RK3576_HDMI_HPD_INT_CLR          BIT(1)
#define RK3576_IOC_HDMI_HPD_STATUS       0xa440U
#define RK3576_HDMI_LEVEL_INT            BIT(3)
#define RK3576_VO0_GRF_SOC_CON8          0x0020U
#define RK3576_COLOR_DEPTH_MASK          0x00000f00U
#define RK3576_COLOR_FORMAT_MASK         0x000000f0U
#define RK3576_RGB                       (9U<<4)
#define RK3576_VO0_GRF_SOC_CON14         0x0038U
#define RK3576_I2S_SEL                   BIT(0)
#define RK3576_SCLIN                     BIT(4)
#define RK3576_SDAIN                     BIT(5)
#define RK3576_HDMI_GRANT_SEL            BIT(6)

#define RK3588_GRF_SOC_CON2              0x0308U
#define RK3588_HDMI0_HPD_INT_MSK         BIT(13)
#define RK3588_HDMI0_HPD_INT_CLR         BIT(12)
#define RK3588_HDMI1_HPD_INT_MSK         BIT(15)
#define RK3588_HDMI1_HPD_INT_CLR         BIT(14)
#define RK3588_GRF_SOC_CON7              0x031cU
#define RK3588_HPD_HDMI0_IO_EN           BIT(12)
#define RK3588_HPD_HDMI1_IO_EN           BIT(13)
#define RK3588_GRF_SOC_STATUS1           0x0384U
#define RK3588_HDMI0_LEVEL_INT           BIT(16)
#define RK3588_HDMI1_LEVEL_INT           BIT(24)
#define RK3588_GRF_VO1_CON3              0x000cU
#define RK3588_GRF_VO1_CON6              0x0018U
#define RK3588_COLOR_DEPTH_MASK          0x000000f0U
#define RK3588_COLOR_FORMAT_MASK         0x0000000fU
#define RK3588_SCLIN                     BIT(9)
#define RK3588_SDAIN                     BIT(10)
#define RK3588_MODE                      BIT(11)
#define RK3588_I2S_SEL                   BIT(13)
#define RK3588_GRF_VO1_CON9              0x0024U
#define RK3588_HDMI0_GRANT_SEL           BIT(10)
#define RK3588_HDMI1_GRANT_SEL           BIT(12)

typedef enum rk_qp_soc{
	RK_QP_RK3576,
	RK_QP_RK3588,
}rk_qp_soc;

typedef struct rk_qp_variant{
	const char*name;
	rk_qp_soc soc;
	uint64_t ports[2];
	unsigned port_count;
}rk_qp_variant;

typedef struct rockchip_hdmi_qp{
	/* display_output must remain first for display_from_device(). */
	display_output output;
	device*dev;
	const rk_qp_variant*variant;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	regmap*grf;
	regmap*vo_grf;
	clk*clocks[RK_QP_CLOCKS];
	reset_control*resets[RK_QP_RESETS];
	phy*hdmi_phy;
	gpio_desc*frl_enable;
	dw_hdmi_qp*controller;
	unsigned port;
	unsigned vp_id;
	unsigned main_irq;
	unsigned hpd_irq;
	bool clocks_on;
	bool hpd_registered;
	bool no_hpd;
}rockchip_hdmi_qp;

static uint32_t rk_qp_hiword(uint32_t mask,uint32_t value){
	return mask<<16|(value&mask);
}

static bool rk_qp_of_bool(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static int rk_qp_irq_by_name(
	device*dev,const char*name,unsigned*irq,irq_type*type
){
	fdt tree=of_node_get_fdt(&dev->of);
	int index;
	if(!tree)return ENOENT;
	index=fdt_stringlist_search(tree,dev->of.node,"interrupt-names",name);
	if(index<0)return ENOENT;
	return of_irq_get(&dev->of,index,irq,type);
}

static int rk_qp_identify_port(rockchip_hdmi_qp*hdmi){
	uint64_t base=hdmi->dev->res->real?:hdmi->dev->res->base;
	for(unsigned i=0;i<hdmi->variant->port_count;i++)
		if(base==hdmi->variant->ports[i]){
			hdmi->port=i;
			return 0;
		}
	RET(ENODEV);
}

static int rk_qp_io_init(rockchip_hdmi_qp*hdmi){
	uint32_t mask,value;
	if(hdmi->variant->soc==RK_QP_RK3576){
		mask=RK3576_SCLIN|RK3576_SDAIN|RK3576_HDMI_GRANT_SEL|
			RK3576_I2S_SEL;
		CHKRET(regmap_write(hdmi->vo_grf,RK3576_VO0_GRF_SOC_CON14,rk_qp_hiword(mask,mask)));
		return regmap_write(hdmi->grf,RK3576_IOC_MISC_CON0,rk_qp_hiword(RK3576_HDMI_HPD_INT_MSK,RK3576_HDMI_HPD_INT_MSK));
	}
	mask=RK3588_SCLIN|RK3588_SDAIN|RK3588_MODE|RK3588_I2S_SEL;
	CHKRET(regmap_write(hdmi->vo_grf,hdmi->port?RK3588_GRF_VO1_CON6:RK3588_GRF_VO1_CON3,rk_qp_hiword(mask,mask)));
	mask=RK3588_HPD_HDMI0_IO_EN|RK3588_HPD_HDMI1_IO_EN;
	CHKRET(regmap_write(hdmi->grf,RK3588_GRF_SOC_CON7,rk_qp_hiword(mask,mask)));
	value=hdmi->port?RK3588_HDMI1_GRANT_SEL:RK3588_HDMI0_GRANT_SEL;
	CHKRET(regmap_write(hdmi->vo_grf,RK3588_GRF_VO1_CON9,rk_qp_hiword(value,value)));
	mask=hdmi->port?RK3588_HDMI1_HPD_INT_MSK:
		RK3588_HDMI0_HPD_INT_MSK;
	return regmap_write(hdmi->grf,RK3588_GRF_SOC_CON2,rk_qp_hiword(mask,mask));
}

static int rk_qp_setup_hpd(rockchip_hdmi_qp*hdmi){
	uint32_t clear,mask;
	if(hdmi->variant->soc==RK_QP_RK3576){
		clear=RK3576_HDMI_HPD_INT_CLR,mask=RK3576_HDMI_HPD_INT_MSK;
		CHKRET(regmap_write(hdmi->grf,RK3576_IOC_MISC_CON0,rk_qp_hiword(clear|mask,clear)));
		return regmap_write(hdmi->grf,0xa404U,0xffff0102U);
	}
	clear=hdmi->port?RK3588_HDMI1_HPD_INT_CLR:
		RK3588_HDMI0_HPD_INT_CLR;
	mask=hdmi->port?RK3588_HDMI1_HPD_INT_MSK:
		RK3588_HDMI0_HPD_INT_MSK;
	return regmap_write(hdmi->grf,RK3588_GRF_SOC_CON2,rk_qp_hiword(clear|mask,clear));
}

static display_connector_status rk_qp_read_hpd(void*private){
	rockchip_hdmi_qp*hdmi=private;
	uint32_t reg;
	uint32_t status;
	if(!hdmi||!hdmi->grf)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	reg=hdmi->variant->soc==RK_QP_RK3576?RK3576_IOC_HDMI_HPD_STATUS:RK3588_GRF_SOC_STATUS1;
	if(regmap_read(hdmi->grf,reg,&status)!=0)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	if(hdmi->variant->soc==RK_QP_RK3576)
		return status&RK3576_HDMI_LEVEL_INT?
			DISPLAY_CONNECTOR_STATUS_CONNECTED:
			DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	return status&(hdmi->port?RK3588_HDMI1_LEVEL_INT:RK3588_HDMI0_LEVEL_INT)?DISPLAY_CONNECTOR_STATUS_CONNECTED:
		DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
}

static bool rk_qp_hpd_irq(unsigned irq,void*arg){
	rockchip_hdmi_qp*hdmi=arg;
	(void)irq;
	if(unlikely(!hdmi))return false;
	(void)rk_qp_setup_hpd(hdmi);
	if(hdmi->controller)
		dev_dbg(hdmi->dev,"HDMI%u hotplug: %s",hdmi->port,rk_qp_read_hpd(hdmi)==DISPLAY_CONNECTOR_STATUS_CONNECTED?"connected":"disconnected");
	return true;
}

static int rk_qp_set_color(rockchip_hdmi_qp*hdmi){
	uint32_t mask,value=0,reg;
	if(hdmi->variant->soc==RK_QP_RK3576){
		mask=RK3576_COLOR_DEPTH_MASK|RK3576_COLOR_FORMAT_MASK;
		value=RK3576_RGB,reg=RK3576_VO0_GRF_SOC_CON8;
	}else{
		mask=RK3588_COLOR_DEPTH_MASK|RK3588_COLOR_FORMAT_MASK;
		reg=hdmi->port?RK3588_GRF_VO1_CON6:RK3588_GRF_VO1_CON3;
	}
	return regmap_write(hdmi->vo_grf,reg,rk_qp_hiword(mask,value));
}

static int rk_qp_mode_valid(void*private,const display_timing*timing){
	rockchip_hdmi_qp*hdmi=private;
	if(unlikely(!hdmi||!timing||timing->clock_khz>594000U))RET(ERANGE);
	return 0;
}

static int rk_qp_enable(void*private,const display_timing*timing){
	rockchip_hdmi_qp*hdmi=private;
	if(unlikely(!hdmi||!timing))RET(EINVAL);
	if(hdmi->frl_enable)CHKRET(gpiod_set_value(hdmi->frl_enable,false));
	CHKRET(rk_qp_set_color(hdmi));
	return rockchip_display_select_output(hdmi->crtc,ROCKCHIP_DISPLAY_OUTPUT_HDMI,hdmi->port);
}

static void rk_qp_disable(void*private){
	rockchip_hdmi_qp*hdmi=private;
	if(hdmi&&hdmi->frl_enable)(void)gpiod_set_value(hdmi->frl_enable,false);
}

static int rk_qp_enable_clocks(rockchip_hdmi_qp*hdmi){
	static const char*const names[]={
		"pclk","earc","ref","aud","hdp","hclk_vo1",
	};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		hdmi->clocks[i]=clk_get(hdmi->dev,names[i]);
		if(!hdmi->clocks[i])return errno?:EPROBE_DEFER;
	}
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		int r=clk_prepare_enable(hdmi->clocks[i]);
		if(r){
			while(i--)clk_disable_unprepare(hdmi->clocks[i]);
			return r;
		}
	}
	hdmi->clocks_on=true;
	return 0;
}

static void rk_qp_disable_clocks(rockchip_hdmi_qp*hdmi){
	if(!hdmi||!hdmi->clocks_on)return;
	for(size_t i=RK_QP_CLOCKS;i;i--)
		clk_disable_unprepare(hdmi->clocks[i-1U]);
	hdmi->clocks_on=false;
}

static void rk_qp_put_clocks(rockchip_hdmi_qp*hdmi){
	if(!hdmi)return;
	rk_qp_disable_clocks(hdmi);
	for(size_t i=0;i<RK_QP_CLOCKS;i++){
		clk_put(hdmi->clocks[i]);
		hdmi->clocks[i]=NULL;
	}
}

static int rk_qp_deassert_resets(rockchip_hdmi_qp*hdmi){
	static const char*const names[]={"ref","hdp"};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		hdmi->resets[i]=reset_control_get(hdmi->dev,names[i]);
		if(!hdmi->resets[i])return errno?:EPROBE_DEFER;
	}
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		int r=reset_control_deassert(hdmi->resets[i]);
		if(r){
			while(i--)reset_control_assert(hdmi->resets[i]);
			return r;
		}
	}
	return 0;
}

static void rk_qp_put_resets(rockchip_hdmi_qp*hdmi){
	if(!hdmi)return;
	for(size_t i=RK_QP_RESETS;i;i--)if(hdmi->resets[i-1U]){
		(void)reset_control_assert(hdmi->resets[i-1U]);
		reset_control_put(hdmi->resets[i-1U]);
		hdmi->resets[i-1U]=NULL;
	}
}

static int rockchip_hdmi_qp_probe(device*dev){
	const rk_qp_variant*variant;
	rockchip_hdmi_qp*hdmi;
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	irq_type main_type;
	irq_type hpd_type;
	unsigned vp_id;
	int r;
	bool invalid=!dev||!(hdmi=dev->data)||!dev->of.match;
	if(!invalid)invalid=!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x20000U;
	if(unlikely(invalid))RET(ENODEV);
	if(!(pipeline=rockchip_display_pipeline()))RET(EPROBE_DEFER);
	if((r=rockchip_display_find_endpoint(dev,0,&plane,&crtc,&vp_id))!=0)
		return r==ENODEV?EPROBE_DEFER:r;
	hdmi->dev=dev,hdmi->variant=variant,hdmi->pipeline=pipeline;
	hdmi->plane=plane,hdmi->crtc=crtc,hdmi->vp_id=vp_id;
	CHKRET(rk_qp_identify_port(hdmi));
	if((r=rk_qp_enable_clocks(hdmi))!=0)goto fail_clocks;
	if((r=rk_qp_deassert_resets(hdmi))!=0)goto fail_reset;
	hdmi->grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,grf");
	if(!hdmi->grf){
		r=errno?:EPROBE_DEFER;
		goto fail_reset;
	}
	hdmi->vo_grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,vo-grf");
	if(!hdmi->vo_grf){
		r=errno?:EPROBE_DEFER;
		goto fail_reset;
	}
	hdmi->hdmi_phy=phy_get(dev,NULL);
	if(!hdmi->hdmi_phy){
		r=errno?:EPROBE_DEFER;
		goto fail_reset;
	}
	errno=0,hdmi->frl_enable=gpiod_get_optional(dev,"frl-enable",0);
	if(!hdmi->frl_enable&&errno!=ENODEV){
		r=errno?:EPROBE_DEFER;
		goto fail_phy;
	}
	if(hdmi->frl_enable){
		if((r=gpiod_request(hdmi->frl_enable,"hdmi-frl-enable"))!=0)goto fail_gpio;
		if((r=gpiod_direction_output(hdmi->frl_enable,false))!=0)goto fail_gpio;
	}
	hdmi->no_hpd=rk_qp_of_bool(dev,"no-hpd");
	if((r=rk_qp_io_init(hdmi))!=0)goto fail_gpio;
	if((r=rk_qp_irq_by_name(dev,"main",&hdmi->main_irq,&main_type))!=0)goto fail_gpio;
	if(main_type!=IRQ_TYPE_NONE)(void)irq_set_type(hdmi->main_irq,main_type);
	if(!hdmi->no_hpd){
		if((r=rk_qp_irq_by_name(dev,"hpd",&hdmi->hpd_irq,&hpd_type))!=0)goto fail_gpio;
		if(hpd_type!=IRQ_TYPE_NONE)(void)irq_set_type(hdmi->hpd_irq,hpd_type);
		if((r=irq_register(hdmi->hpd_irq,rk_qp_hpd_irq,hdmi,"rockchip-hdmi-qp-hpd"))!=0)goto fail_gpio;
		hdmi->hpd_registered=true;
		if((r=rk_qp_setup_hpd(hdmi))!=0)goto fail_hpd;
	}
	r=dw_hdmi_qp_bind(
		&hdmi->controller,&hdmi->output,dev,(void*)(uintptr_t)dev->res->base,dev->res->length,hdmi->main_irq,pipeline,plane,crtc,
		&(dw_hdmi_qp_plat_data){
			.output_name=hdmi->port?"HDMI-A-2":"HDMI-A-1",
			.max_pixel_clock_khz=594000,
			.ref_clk_rate=clk_get_rate(hdmi->clocks[2]),
			.private=hdmi,
			.hdmi_phy=hdmi->hdmi_phy,
			.no_hpd=hdmi->no_hpd,
			.read_hpd=rk_qp_read_hpd,
			.mode_valid=rk_qp_mode_valid,
			.enable=rk_qp_enable,
			.disable=rk_qp_disable,
		}
	);
	if(r)goto fail_hpd;
	if(hdmi->hpd_registered)irq_enable(hdmi->hpd_irq);
	dev_info(dev,"%s HDMI-QP port %u on VP%u, main IRQ %u",variant->name,hdmi->port,vp_id,hdmi->main_irq);
	return 0;
fail_hpd:
	if(hdmi->hpd_registered){
		irq_unregister_handler(hdmi->hpd_irq,rk_qp_hpd_irq,hdmi);
		hdmi->hpd_registered=false;
	}
fail_gpio:
	if(hdmi->frl_enable){
		gpiod_put(hdmi->frl_enable);
		hdmi->frl_enable=NULL;
	}
fail_phy:
	if(hdmi->hdmi_phy){
		phy_put(hdmi->hdmi_phy);
		hdmi->hdmi_phy=NULL;
	}
fail_reset:
	rk_qp_put_resets(hdmi);
fail_clocks:
	rk_qp_put_clocks(hdmi);
	return r;
}

static int rockchip_hdmi_qp_remove(device*dev){
	rockchip_hdmi_qp*hdmi=dev?dev->data:NULL;
	int r;
	if(unlikely(!hdmi))return EINVAL;
	if(hdmi->controller){
		if((r=dw_hdmi_qp_unbind(hdmi->controller))!=0)return r;
		hdmi->controller=NULL;
	}
	if(hdmi->hpd_registered){
		irq_disable(hdmi->hpd_irq);
		if((r=irq_unregister_handler(hdmi->hpd_irq,rk_qp_hpd_irq,hdmi))!=0){
			irq_enable(hdmi->hpd_irq);
			return r;
		}
		hdmi->hpd_registered=false;
	}
	if(hdmi->frl_enable){
		(void)gpiod_set_value(hdmi->frl_enable,false);
		gpiod_put(hdmi->frl_enable);
		hdmi->frl_enable=NULL;
	}
	if(hdmi->hdmi_phy){
		phy_put(hdmi->hdmi_phy);
		hdmi->hdmi_phy=NULL;
	}
	rk_qp_put_resets(hdmi);
	rk_qp_put_clocks(hdmi);
	return 0;
}

static const rk_qp_variant rk3576_qp={.name="RK3576",.soc=RK_QP_RK3576,.ports={0x27da0000ULL},.port_count=1};
static const rk_qp_variant rk3588_qp={.name="RK3588",.soc=RK_QP_RK3588,.ports={0xfde80000ULL,0xfdea0000ULL},.port_count=2};

static const of_match rockchip_hdmi_qp_of_match[]={
	{"rockchip,rk3576-dw-hdmi-qp",&rk3576_qp},
	{"rockchip,rk3588-dw-hdmi-qp",&rk3588_qp},
	{NULL,NULL},
};

static display_driver rockchip_hdmi_qp_driver={
	.driver={
		.id="rockchip-dw-hdmi-qp",
		.name="Rockchip DW-HDMI-QP transmitter",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(rockchip_hdmi_qp),
		.probe=rockchip_hdmi_qp_probe,
		.remove=rockchip_hdmi_qp_remove,
		.of=(of_match*)rockchip_hdmi_qp_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
			.console=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(rockchip_hdmi_qp_driver);
