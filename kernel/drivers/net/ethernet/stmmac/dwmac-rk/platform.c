/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rockchip GMAC platform lifecycle, clock, PHY and driver registration. */

#define TAG "dwmac-rk"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<linux/mii.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<platform.h>
#include"../stmmac.h"
#include"dwmac-rk.h"

static int rk_identify_controller(rk_dwmac*dwmac){
	if(!dwmac->variant->regs_valid){
		dwmac->id=0;
		return 0;
	}
	for(unsigned i=0;i<ARRAYLEN(dwmac->variant->regs);i++){
		uint64_t address=dwmac->variant->regs[i];
		if(!address)break;
		if(dwmac->dev->res->real==address){
			dwmac->id=(int)i;
			return 0;
		}
	}
	return ENODEV;
}

static int rk_validate_interface(rk_dwmac*dwmac){
	if(rk_is_rgmii(dwmac->interface))
		return dwmac->supports_rgmii?0:ENOTSUP;
	switch(dwmac->interface){
		case PHY_INTERFACE_MODE_RMII:
			return dwmac->supports_rmii?0:ENOTSUP;
		case PHY_INTERFACE_MODE_SGMII:
			return dwmac->variant->set_to_sgmii?0:ENOTSUP;
		case PHY_INTERFACE_MODE_QSGMII:
			return dwmac->variant->set_to_qsgmii?0:ENOTSUP;
		default:return ENOTSUP;
	}
}

static int rk_get_clocks(rk_dwmac*dwmac){
	int r;
	dwmac->clock_count=dwmac->interface==PHY_INTERFACE_MODE_RMII?
		RK_MAX_CLOCKS:RK_CLK_MAC_RX;
	for(unsigned i=0;i<dwmac->clock_count;i++){
		errno=0;
		dwmac->clocks[i]=clk_get_optional(dwmac->dev,rk_clock_names[i]);
		if(!dwmac->clocks[i]&&errno)return errno;
	}
	if(dwmac->variant->set_speed&&!dwmac->clocks[RK_CLK_MAC_SPEED])
		return ENODEV;
	if(
		!dwmac->clock_input&&dwmac->interface==PHY_INTERFACE_MODE_RMII&&dwmac->stmmac->clock&&
		(r=clk_set_rate(dwmac->stmmac->clock,50000000))!=0
	)return r;
	return 0;
}

static int rk_get_integrated_phy(rk_dwmac*dwmac){
	of_node node;
	int r;
	r=rk_find_phy_node(dwmac->dev,&node);
	if(r==ENOENT)return 0;
	if(r)return r;
	dwmac->integrated_phy=rk_property_present(&node,"phy-is-integrated");
	if(!dwmac->integrated_phy)return 0;
	if(!dwmac->variant->integrated_phy_powerup)return ENOTSUP;
	memzero(&dwmac->phy_consumer,sizeof(dwmac->phy_consumer));
	dwmac->phy_consumer.of=node;
	dwmac->phy_consumer.parent=dwmac->dev;
	dwmac->phy_consumer.status=DEVICE_STARTED;
	strlcpy(dwmac->phy_consumer.id,"rockchip-gmac-phy",sizeof(dwmac->phy_consumer.id));
	errno=0;
	dwmac->phy_clock=clk_get(&dwmac->phy_consumer,NULL);
	if(!dwmac->phy_clock)return errno?:ENODEV;
	if((r=clk_set_rate(dwmac->phy_clock,50000000))!=0)return r;
	errno=0;
	dwmac->phy_reset=reset_control_get_optional(&dwmac->phy_consumer,NULL);
	if(!dwmac->phy_reset&&errno)return errno;
	if(dwmac->variant->integrated_reset_required&&!dwmac->phy_reset)
		return ENODEV;
	return 0;
}

static int rk_get_supply(rk_dwmac*dwmac){
	errno=0;
	dwmac->phy_supply=regulator_get_optional(dwmac->dev,"phy");
	if(dwmac->phy_supply)return 0;
	if(errno==ENODEV){
		errno=0;
		return 0;
	}
	return errno?:EPROBE_DEFER;
}

static int rk_enable_clocks(rk_dwmac*dwmac){
	unsigned enabled=0;
	int r;
	for(;enabled<dwmac->clock_count;enabled++){
		if(!dwmac->clocks[enabled])continue;
		if((r=clk_prepare_enable(dwmac->clocks[enabled]))!=0)goto fail;
	}
	dwmac->clocks_enabled=true;
	if(dwmac->phy_clock){
		if((r=clk_prepare_enable(dwmac->phy_clock))!=0)goto fail_all;
		dwmac->phy_clock_enabled=true;
	}
	return 0;
fail_all:
	dwmac->clocks_enabled=false;
	enabled=dwmac->clock_count;
fail:
	while(enabled)if(dwmac->clocks[--enabled])
		clk_disable_unprepare(dwmac->clocks[enabled]);
	return r;
}

static void rk_disable_clocks(rk_dwmac*dwmac){
	if(dwmac->phy_clock_enabled){
		clk_disable_unprepare(dwmac->phy_clock);
		dwmac->phy_clock_enabled=false;
	}
	if(!dwmac->clocks_enabled)return;
	for(unsigned i=dwmac->clock_count;i;i--)if(dwmac->clocks[i-1])
		clk_disable_unprepare(dwmac->clocks[i-1]);
	dwmac->clocks_enabled=false;
}

static int rk_enable_serdes(rk_dwmac*dwmac){
	int r;
	if(dwmac->interface!=PHY_INTERFACE_MODE_SGMII&&dwmac->interface!=PHY_INTERFACE_MODE_QSGMII)return 0;
	if(!dwmac->xpcs)return ENODEV;
	errno=0;
	dwmac->serdes=phy_get_optional(dwmac->dev,NULL);
	if(!dwmac->serdes)return errno?:ENODEV;
	if((r=phy_init(dwmac->serdes))!=0)return r;
	dwmac->serdes_initialized=true;
	if((r=phy_power_on(dwmac->serdes))!=0)return r;
	dwmac->serdes_powered=true;
	return 0;
}

static int rk_configure_interface(rk_dwmac*dwmac){
	uint32_t value;
	unsigned tx=dwmac->tx_delay,rx=dwmac->rx_delay;
	int r;
	if(rk_is_rgmii(dwmac->interface)||dwmac->interface==PHY_INTERFACE_MODE_RMII){
		unsigned intf=rk_is_rgmii(dwmac->interface)?
			RK_PHY_INTF_SEL_RGMII:RK_PHY_INTF_SEL_RMII;
		if(dwmac->gmac_phy_intf_sel_mask||dwmac->gmac_rmii_mode_mask){
			value=rk_encode_hiword((uint16_t)intf,dwmac->gmac_phy_intf_sel_mask);
			value|=rk_encode_hiword(intf==RK_PHY_INTF_SEL_RMII,dwmac->gmac_rmii_mode_mask);
			if((r=rk_write_gmac(dwmac,value))!=0)return r;
		}
		if(dwmac->clock.rmii_mode_mask){
			value=rk_encode_hiword(intf==RK_PHY_INTF_SEL_RMII,dwmac->clock.rmii_mode_mask);
			if((r=rk_write_clock(dwmac,value))!=0)return r;
		}
	}
	switch(dwmac->interface){
		case PHY_INTERFACE_MODE_RGMII_ID:
			tx=0;
			rx=0;
			break;
		case PHY_INTERFACE_MODE_RGMII_RXID:rx=0;break;
		case PHY_INTERFACE_MODE_RGMII_TXID:tx=0;break;
		default:break;
	}
	if(rk_is_rgmii(dwmac->interface)){
		if(dwmac->variant->set_to_rgmii)
			return dwmac->variant->set_to_rgmii(dwmac,tx,rx);
		return 0;
	}
	switch(dwmac->interface){
		case PHY_INTERFACE_MODE_RMII:
			if(dwmac->variant->set_to_rmii)
				return dwmac->variant->set_to_rmii(dwmac);
			return 0;
		case PHY_INTERFACE_MODE_SGMII:
			return dwmac->variant->set_to_sgmii(dwmac);
		case PHY_INTERFACE_MODE_QSGMII:
			return dwmac->variant->set_to_qsgmii(dwmac);
		default:return ENOTSUP;
	}
}

int rk_dwmac_fix_mac_speed(stmmac_priv*priv,int speed){
	rk_dwmac*dwmac=priv?priv->glue:NULL;
	uint32_t value;
	int r;
	if(unlikely(!dwmac))return ENODEV;
	if(rk_is_rgmii(dwmac->interface)){
		if(speed!=SPEED_10&&speed!=SPEED_100&&speed!=SPEED_1000)
			return EINVAL;
	}else if(dwmac->interface==PHY_INTERFACE_MODE_RMII&&speed!=SPEED_10&&speed!=SPEED_100)return EINVAL;
	if(dwmac->variant->set_speed&&(r=dwmac->variant->set_speed(dwmac,speed))!=0)return r;
	if(rk_is_rgmii(dwmac->interface)&&dwmac->clock.gmii_clk_sel_mask){
		value=rk_encode_hiword((uint16_t)rk_rgmii_divider(speed),dwmac->clock.gmii_clk_sel_mask);
		return rk_write_clock(dwmac,value);
	}
	if(dwmac->interface==PHY_INTERFACE_MODE_RMII&&(dwmac->clock.rmii_clk_sel_mask||dwmac->clock.mac_speed_mask)){
		bool speed100;
		speed100=speed==SPEED_100;
		value=rk_encode_hiword(speed100,dwmac->clock.mac_speed_mask)|
			rk_encode_hiword(speed100,dwmac->clock.rmii_clk_sel_mask);
		return rk_write_clock(dwmac,value);
	}
	return 0;
}

int rk_dwmac_teardown(stmmac_priv*priv){
	rk_dwmac*dwmac=priv?priv->glue:NULL;
	int first=0,r;
	if(!dwmac)return 0;
	if(dwmac->integrated_powered&&dwmac->variant->integrated_phy_powerdown){
		r=dwmac->variant->integrated_phy_powerdown(dwmac);
		if(r){
			first=r;
		}else dwmac->integrated_powered=false;
	}
	if(dwmac->supply_enabled){
		r=regulator_disable(dwmac->phy_supply);
		if(r){
			if(!first)first=r;
		}else dwmac->supply_enabled=false;
	}
	if(dwmac->clocks_enabled&&(r=rk_set_rmii_gate(dwmac,true))!=0&&!first)first=r;
	return first;
}

void rk_dwmac_cleanup(stmmac_priv*priv){
	rk_dwmac*dwmac=priv?priv->glue:NULL;
	if(!dwmac)return;
	if(dwmac->serdes_powered){
		phy_power_off(dwmac->serdes);
		dwmac->serdes_powered=false;
	}
	if(dwmac->serdes_initialized){
		phy_exit(dwmac->serdes);
		dwmac->serdes_initialized=false;
	}
	rk_disable_clocks(dwmac);
	phy_put(dwmac->serdes);
	dwmac->serdes=NULL;
	reset_control_put(dwmac->phy_reset);
	dwmac->phy_reset=NULL;
	clk_put(dwmac->phy_clock);
	dwmac->phy_clock=NULL;
	for(unsigned i=0;i<dwmac->clock_count;i++){
		clk_put(dwmac->clocks[i]);
		dwmac->clocks[i]=NULL;
	}
	regulator_put(dwmac->phy_supply);
	dwmac->phy_supply=NULL;
	free(dwmac);
	priv->glue=NULL;
}

int rk_dwmac_setup(stmmac_priv*priv){
	const rk_dwmac_variant*variant;
	rk_dwmac*dwmac;
	int r;
	if(unlikely(!priv||!priv->plat||!priv->dev||!priv->dev->res))return EINVAL;
	/* platform is the first member of every immutable match-data object. */
	variant=(const rk_dwmac_variant*)priv->plat;
	dwmac=zalloc(sizeof(*dwmac));
	if(unlikely(!dwmac))return ENOMEM;
	dwmac->dev=priv->dev;
	dwmac->stmmac=priv;
	dwmac->variant=variant;
	dwmac->gmac_grf_reg=variant->gmac_grf_reg;
	dwmac->gmac_phy_intf_sel_mask=variant->gmac_phy_intf_sel_mask;
	dwmac->gmac_rmii_mode_mask=variant->gmac_rmii_mode_mask;
	dwmac->clock_grf_reg=variant->clock_grf_reg;
	dwmac->clock=variant->clock;
	dwmac->supports_rgmii=variant->supports_rgmii||variant->set_to_rgmii;
	dwmac->supports_rmii=variant->supports_rmii||variant->set_to_rmii;
	priv->glue=dwmac;
	if((r=rk_parse_properties(dwmac))!=0)goto fail;
	if((r=rk_identify_controller(dwmac))!=0)goto fail;
	if((r=rk_optional_syscon(dwmac->dev,"rockchip,grf",true,&dwmac->grf))!=0)goto fail;
	if((r=rk_optional_syscon(dwmac->dev,"rockchip,php-grf",variant->php_grf_required,&dwmac->php_grf))!=0)goto fail;
	if((r=rk_optional_syscon(dwmac->dev,"rockchip,xpcs",false,&dwmac->xpcs))!=0)goto fail;
	if(variant->init&&(r=variant->init(dwmac))!=0)goto fail;
	if(dwmac->clock.io_clksel_cru_mask&&dwmac->clock.io_clksel_io_mask){
		r=EINVAL;
		goto fail;
	}
	if((r=rk_validate_interface(dwmac))!=0)goto fail;
	if((r=rk_get_integrated_phy(dwmac))!=0)goto fail;
	if((r=rk_get_supply(dwmac))!=0)goto fail;
	if((r=rk_get_clocks(dwmac))!=0)goto fail;
	if((r=rk_enable_clocks(dwmac))!=0)goto fail;
	if((r=rk_configure_clock_source(dwmac))!=0)goto fail;
	if((r=rk_set_rmii_gate(dwmac,false))!=0)goto fail;
	usleep(5000);
	if((r=rk_enable_serdes(dwmac))!=0)goto fail;
	if((r=rk_configure_interface(dwmac))!=0)goto fail;
	if(dwmac->phy_supply){
		if((r=regulator_enable(dwmac->phy_supply))!=0)goto fail;
		dwmac->supply_enabled=true;
	}
	if(dwmac->integrated_phy){
		dwmac->integrated_powered=true;
		if((r=variant->integrated_phy_powerup(dwmac))!=0)goto fail;
	}
	dev_info(
		dwmac->dev,
		"Rockchip GMAC%d configured for %s clock %s",
		dwmac->id,
		phy_interface_name(dwmac->interface),
		dwmac->clock_input?"input":"output"
	);
	return 0;
fail:
	{
		int cleanup=rk_dwmac_teardown(priv);
		if(cleanup)return cleanup;
	}
	rk_dwmac_cleanup(priv);
	return r;
}

static int rk_dwmac_probe(device*dev){
	const stmmac_platform_data*platform=dev&&dev->of.match?
		dev->of.match->data:NULL;
	return stmmac_probe(dev,platform);
}

static of_match rk_dwmac_of_match[]={
	{"rockchip,px30-gmac",&px30_variant.platform},
	{"rockchip,rk3128-gmac",&rk3128_variant.platform},
	{"rockchip,rk3228-gmac",&rk3228_variant.platform},
	{"rockchip,rk3288-gmac",&rk3288_variant.platform},
	{"rockchip,rk3308-gmac",&rk3308_variant.platform},
	{"rockchip,rk3328-gmac",&rk3328_variant.platform},
	{"rockchip,rk3366-gmac",&rk3366_variant.platform},
	{"rockchip,rk3368-gmac",&rk3368_variant.platform},
	{"rockchip,rk3399-gmac",&rk3399_variant.platform},
	{"rockchip,rk3506-gmac",&rk3506_variant.platform},
	{"rockchip,rk3528-gmac",&rk3528_variant.platform},
	{"rockchip,rk3568-gmac",&rk3568_variant.platform},
	{"rockchip,rk3576-gmac",&rk3576_variant.platform},
	{"rockchip,rk3588-gmac",&rk3588_variant.platform},
	{"rockchip,rv1108-gmac",&rv1108_variant.platform},
	{"rockchip,rv1126-gmac",&rv1126_variant.platform},
	{NULL,NULL},
};

static driver rk_dwmac_driver={
	.id="dwmac-rk",
	.name="Rockchip DesignWare Ethernet MAC",
	.type=DRIVER_NET,
	.data_size=sizeof(stmmac_priv),
	.probe=rk_dwmac_probe,
	.remove=stmmac_remove,
	.of=rk_dwmac_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(rk_dwmac_driver);
