/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip Synopsys PCIe 3.0 PHY, adapted from Linux mainline. */

#define TAG "rockchip-pcie3-phy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>

#define ROCKCHIP_P3PHY_MAX_CLOCKS 4U
#define ROCKCHIP_P3PHY_MAX_LANES  4U

#define P3_GENMASK(_high,_low) \
	((uint32_t)BITMASK_SHIFT((_high)-(_low)+1,(_low)))

/* RK3568 PHY GRF registers. */
#define GRF_PCIE30PHY_CON1             0x004U
#define GRF_PCIE30PHY_CON6             0x018U
#define GRF_PCIE30PHY_CON9             0x024U
#define GRF_PCIE30PHY_DA_OCM           ((uint32_t)(BIT(15)|BIT(31)))
#define GRF_PCIE30PHY_STATUS0          0x080U
#define GRF_PCIE30PHY_WR_EN            (0x0fU<<16)
#define RK3568_BIFURCATION_LANE_0_1    BIT(0)

/* RK3588 PHY and PHP GRF registers. */
#define PHP_GRF_PCIESEL_CON                    0x100U
#define RK3588_PCIE3PHY_GRF_CMN_CON0           0x000U
#define RK3588_PCIE3PHY_GRF_PHY0_STATUS1       0x904U
#define RK3588_PCIE3PHY_GRF_PHY1_STATUS1       0xa04U
#define RK3588_PCIE3PHY_GRF_PHY0_LN0_CON1      0x1004U
#define RK3588_PCIE3PHY_GRF_PHY0_LN1_CON1      0x1104U
#define RK3588_PCIE3PHY_GRF_PHY1_LN0_CON1      0x2004U
#define RK3588_PCIE3PHY_GRF_PHY1_LN1_CON1      0x2104U
#define RK3588_BIFURCATION_LANE_0_1            BIT(0)
#define RK3588_BIFURCATION_LANE_2_3            BIT(1)
#define RK3588_LANE_AGGREGATION                 BIT(2)
#define RK3588_RX_CMN_REFCLK_MODE_EN \
	((uint32_t)((BIT(7)<<16)|BIT(7)))
#define RK3588_RX_CMN_REFCLK_MODE_DIS ((uint32_t)(BIT(7)<<16))
#define RK3588_PCIE1LN_SEL_EN          (P3_GENMASK(1,0)<<16)
#define RK3588_PCIE30_PHY_MODE_EN      (P3_GENMASK(2,0)<<16)

typedef struct rockchip_p3phy_priv rockchip_p3phy_priv;

typedef struct rockchip_p3phy_ops{
	int(*phy_init)(rockchip_p3phy_priv*priv);
	bool rk3588;
}rockchip_p3phy_ops;

struct rockchip_p3phy_priv{
	device*dev;
	const rockchip_p3phy_ops*ops;
	uint8_t*mmio;
	size_t mmio_length;
	unsigned mode;
	regmap*phy_grf;
	regmap*pipe_grf;
	reset_control*p30phy;
	regulator*supply;
	clk*clks[ROCKCHIP_P3PHY_MAX_CLOCKS];
	unsigned num_clks;
	unsigned num_lanes;
	uint32_t lanes[ROCKCHIP_P3PHY_MAX_LANES];
	uint32_t rx_cmn_refclk_mode[ROCKCHIP_P3PHY_MAX_LANES];
	phy lane;
	phy*lanes_provider[1];
	phy_provider provider;
	bool initialized;
};

static bool rockchip_p3phy_property_present(device*dev,const char*name){
	fdt tree;
	return dev&&name&&(tree=of_node_get_fdt(&dev->of))&&
		fdt_getprop(tree,dev->of.node,name,NULL);
}

static int rockchip_p3phy_reset_assert(rockchip_p3phy_priv*priv){
	if(priv->p30phy)return reset_control_assert(priv->p30phy);
	return 0;
}

static int rockchip_p3phy_reset_deassert(rockchip_p3phy_priv*priv){
	if(priv->p30phy)return reset_control_deassert(priv->p30phy);
	return 0;
}

static int rockchip_p3phy_enable_clocks(rockchip_p3phy_priv*priv){
	unsigned i;
	int r;
	for(i=0;i<priv->num_clks;i++)if(
	(r=clk_prepare_enable(priv->clks[i]))!=0){
		while(i)clk_disable_unprepare(priv->clks[--i]);
		return r;
	}
	return 0;
}

static void rockchip_p3phy_disable_clocks(rockchip_p3phy_priv*priv){
	for(unsigned i=priv->num_clks;i;i--)
		clk_disable_unprepare(priv->clks[i-1]);
}

static int rockchip_p3phy_poll(rockchip_p3phy_priv*priv,unsigned offset,uint32_t done,uint32_t*last){
	uint32_t value=0;
	int r;
	for(unsigned elapsed=0;elapsed<=500;elapsed++){
		if((r=regmap_read(priv->phy_grf,offset,&value))!=0)return r;
		if(value&done){
			if(last)*last=value;
			return 0;
		}
		if(elapsed!=500)usleep(1);
	}
	if(last)*last=value;
	return ETIMEDOUT;
}

static int rockchip_p3phy_rk3568_init(rockchip_p3phy_priv*priv){
	bool bifurcation=false;
	uint32_t value=0;
	int r;
	if((r=regmap_write(priv->phy_grf,GRF_PCIE30PHY_CON9,GRF_PCIE30PHY_DA_OCM))!=0)return r;
	for(unsigned i=0;i<priv->num_lanes;i++){
		dev_info(priv->dev,"lane %u is assigned to controller %u",i,priv->lanes[i]);
		if(priv->lanes[i]>1)bifurcation=true;
	}
	if(bifurcation){
		if((r=regmap_write(priv->phy_grf,GRF_PCIE30PHY_CON6,GRF_PCIE30PHY_WR_EN|RK3568_BIFURCATION_LANE_0_1))!=0)
			return r;
		if((r=regmap_write(priv->phy_grf,GRF_PCIE30PHY_CON1,GRF_PCIE30PHY_DA_OCM))!=0)return r;
	}else if((r=regmap_write(priv->phy_grf,GRF_PCIE30PHY_CON6,GRF_PCIE30PHY_WR_EN&~RK3568_BIFURCATION_LANE_0_1))!=0)return r;
	if((r=rockchip_p3phy_reset_deassert(priv))!=0)return r;
	r=rockchip_p3phy_poll(priv,GRF_PCIE30PHY_STATUS0,BIT(14),&value);
	if(r)dev_err(priv->dev,"RK3568 SRAM initialization failed (status 0x%08x)",value);
	return r;
}

static int rockchip_p3phy_rk3588_init(rockchip_p3phy_priv*priv){
	static const unsigned lane_regs[ROCKCHIP_P3PHY_MAX_LANES]={
		RK3588_PCIE3PHY_GRF_PHY0_LN0_CON1,
		RK3588_PCIE3PHY_GRF_PHY0_LN1_CON1,
		RK3588_PCIE3PHY_GRF_PHY1_LN0_CON1,
		RK3588_PCIE3PHY_GRF_PHY1_LN1_CON1,
	};
	uint32_t status0=0,status1=0,value;
	uint8_t mode=RK3588_LANE_AGGREGATION;
	int r,r2;
	for(unsigned i=0;i<ROCKCHIP_P3PHY_MAX_LANES;i++){
		value=priv->rx_cmn_refclk_mode[i]?RK3588_RX_CMN_REFCLK_MODE_EN:RK3588_RX_CMN_REFCLK_MODE_DIS;
		if((r=regmap_write(priv->phy_grf,lane_regs[i],value))!=0)return r;
	}
	if((r=regmap_write(priv->phy_grf,RK3588_PCIE3PHY_GRF_CMN_CON0,(uint32_t)(BIT(8)|BIT(24))))!=0)return r;
	for(unsigned i=0;i<priv->num_lanes;i++){
		if(priv->lanes[i]>1)mode&=~RK3588_LANE_AGGREGATION;
		if(priv->lanes[i]==3)mode|=RK3588_BIFURCATION_LANE_0_1;
		if(priv->lanes[i]==4)mode|=RK3588_BIFURCATION_LANE_2_3;
	}
	if((r=regmap_write(priv->phy_grf,RK3588_PCIE3PHY_GRF_CMN_CON0,RK3588_PCIE30_PHY_MODE_EN|mode))!=0)return r;
	value=mode&(RK3588_BIFURCATION_LANE_0_1|
		RK3588_BIFURCATION_LANE_2_3);
	if(priv->pipe_grf&&value&&(r=regmap_write(priv->pipe_grf,PHP_GRF_PCIESEL_CON,RK3588_PCIE1LN_SEL_EN|value))!=0)return r;
	if((r=rockchip_p3phy_reset_deassert(priv))!=0)return r;
	r=rockchip_p3phy_poll(priv,RK3588_PCIE3PHY_GRF_PHY0_STATUS1,BIT(0),&status0);
	r2=rockchip_p3phy_poll(priv,RK3588_PCIE3PHY_GRF_PHY1_STATUS1,BIT(0),&status1);
	if(r||r2)dev_err(priv->dev,"RK3588 SRAM initialization failed (status 0x%08x/0x%08x)",status0,status1);
	return r?:r2;
}

static const rockchip_p3phy_ops rk3568_p3phy_ops={
	.phy_init=rockchip_p3phy_rk3568_init,
};

static const rockchip_p3phy_ops rk3588_p3phy_ops={
	.phy_init=rockchip_p3phy_rk3588_init,
	.rk3588=true,
};

static int rockchip_p3phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	rockchip_p3phy_priv*priv=lane?lane->private:NULL;
	if(unlikely(!priv))return EINVAL;
	if(mode!=PHY_MODE_PCIE)return ENOTSUP;
	switch(submode){
	case PHY_MODE_PCIE_RC:
	case PHY_MODE_PCIE_EP:
		priv->mode=submode;
		return 0;
	default:return EINVAL;
	}
}

static int rockchip_p3phy_init(phy*lane){
	rockchip_p3phy_priv*priv=lane?lane->private:NULL;
	int r;
	if(unlikely(!priv||!priv->ops||!priv->ops->phy_init))return EINVAL;
	if((r=rockchip_p3phy_enable_clocks(priv))!=0)return r;
	if((r=rockchip_p3phy_reset_assert(priv))!=0)goto fail_clocks;
	usleep(1);
	if((r=priv->ops->phy_init(priv))!=0)goto fail_reset;
	priv->initialized=true;
	return 0;
fail_reset:
	(void)rockchip_p3phy_reset_assert(priv);
fail_clocks:
	rockchip_p3phy_disable_clocks(priv);
	return r;
}

static void rockchip_p3phy_exit(phy*lane){
	rockchip_p3phy_priv*priv=lane?lane->private:NULL;
	if(!priv||!priv->initialized)return;
	rockchip_p3phy_disable_clocks(priv);
	(void)rockchip_p3phy_reset_assert(priv);
	priv->initialized=false;
}

static int rockchip_p3phy_power_on(phy*lane){
	rockchip_p3phy_priv*priv=lane?lane->private:NULL;
	if(!priv)return EINVAL;
	if(priv->supply)return regulator_enable(priv->supply);
	return 0;
}

static void rockchip_p3phy_power_off(phy*lane){
	rockchip_p3phy_priv*priv=lane?lane->private:NULL;
	if(priv&&priv->supply)(void)regulator_disable(priv->supply);
}

static const phy_ops rockchip_p3phy_phy_ops={
	.init=rockchip_p3phy_init,
	.exit=rockchip_p3phy_exit,
	.power_on=rockchip_p3phy_power_on,
	.power_off=rockchip_p3phy_power_off,
	.set_mode=rockchip_p3phy_set_mode,
};

static int rockchip_p3phy_read_array(rockchip_p3phy_priv*priv,const char*property,uint32_t*values,unsigned minimum,unsigned maximum,unsigned*count){
	int cells;
	if(!rockchip_p3phy_property_present(priv->dev,property))return ENOENT;
	cells=of_count_u32(&priv->dev->of,property);
	if(cells<(int)minimum||cells>(int)maximum)return EINVAL;
	for(int i=0;i<cells;i++)
		if(of_read_u32_index(&priv->dev->of,property,i,&values[i])<0)
			return EINVAL;
	*count=(unsigned)cells;
	return 0;
}

static int rockchip_p3phy_parse_lanes(rockchip_p3phy_priv*priv){
	unsigned count=0;
	int r;
	r=rockchip_p3phy_read_array(priv,"data-lanes",priv->lanes,2,ROCKCHIP_P3PHY_MAX_LANES,&count);
	if(r==ENOENT)priv->num_lanes=1,priv->lanes[0]=1;
	else if(r)return r;
	else priv->num_lanes=count;
	for(unsigned i=0;i<priv->num_lanes;i++)
		if(priv->lanes[i]>16)return ERANGE;

	count=0;
	r=rockchip_p3phy_read_array(priv,"rockchip,rx-common-refclk-mode",priv->rx_cmn_refclk_mode,1,ROCKCHIP_P3PHY_MAX_LANES,&count);
	if(r==ENOENT){
		for(unsigned i=0;i<ROCKCHIP_P3PHY_MAX_LANES;i++)
			priv->rx_cmn_refclk_mode[i]=1;
		return 0;
	}
	if(r)return r;
	for(unsigned i=0;i<count;i++)
		if(priv->rx_cmn_refclk_mode[i]>1)return ERANGE;
	return 0;
}

static void rockchip_p3phy_put_clocks(rockchip_p3phy_priv*priv){
	while(priv->num_clks){
		clk_put(priv->clks[--priv->num_clks]);
		priv->clks[priv->num_clks]=NULL;
	}
}

static int rockchip_p3phy_get_clocks(rockchip_p3phy_priv*priv){
	int count,r;
	char*name;
	count=of_count_string(&priv->dev->of,"clock-names");
	if(count<1)return ENODEV;
	if((unsigned)count>ROCKCHIP_P3PHY_MAX_CLOCKS)return E2BIG;
	for(int i=0;i<count;i++){
		name=of_read_string_index(&priv->dev->of,"clock-names",i,NULL);
		if(!name){
			r=ENOMEM;
			goto fail;
		}
		priv->clks[i]=clk_get(priv->dev,name);
		free(name);
		if(!priv->clks[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		priv->num_clks++;
	}
	return 0;
fail:
	rockchip_p3phy_put_clocks(priv);
	return r;
}

static void rockchip_p3phy_put_resources(rockchip_p3phy_priv*priv){
	regulator_put(priv->supply),priv->supply=NULL;
	reset_control_put(priv->p30phy),priv->p30phy=NULL;
	rockchip_p3phy_put_clocks(priv);
}

static int rockchip_p3phy_probe(device*dev){
	rockchip_p3phy_priv*priv;
	uint32_t cells;
	int r;
	if(unlikely(!dev||!(priv=dev->data)||!dev->of.match||!(priv->ops=dev->of.match->data)))return EINVAL;
	if(unlikely(!dev->res||!dev->res->length||dev->res->length>SIZE_MAX))return EINVAL;
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells!=0)return EINVAL;
	priv->dev=dev,priv->mmio=(uint8_t*)(uintptr_t)dev->res->base;
	priv->mmio_length=(size_t)dev->res->length;
	priv->phy_grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,phy-grf");
	if(!priv->phy_grf)return errno?:EPROBE_DEFER;
	if(priv->ops->rk3588&&rockchip_p3phy_property_present(dev,"rockchip,pipe-grf")){
		priv->pipe_grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,pipe-grf");
		if(!priv->pipe_grf)return errno?:EPROBE_DEFER;
	}
	if((r=rockchip_p3phy_parse_lanes(priv))!=0)return r;
	priv->p30phy=reset_control_get_optional(dev,"phy");
	if(!priv->p30phy&&errno)return errno;
	if((r=rockchip_p3phy_get_clocks(priv))!=0)goto fail;
	if(rockchip_p3phy_property_present(dev,"phy-supply")){
		priv->supply=regulator_get(dev,"phy");
		if(!priv->supply){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	priv->lane=(phy){
		.dev=dev,
		.ops=&rockchip_p3phy_phy_ops,
		.private=priv,
	};
	priv->lanes_provider[0]=&priv->lane;
	priv->provider=(phy_provider){
		.dev=dev,
		.phys=priv->lanes_provider,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&priv->provider))!=0)goto fail;
	dev_info(dev,"Rockchip Synopsys PCIe 3.0 PHY registered");
	return 0;
fail:
	rockchip_p3phy_put_resources(priv);
	return r;
}

static const of_match rockchip_p3phy_of_match[]={
	{"rockchip,rk3568-pcie3-phy",&rk3568_p3phy_ops},
	{"rockchip,rk3588-pcie3-phy",&rk3588_p3phy_ops},
	{NULL,NULL},
};

static driver rockchip_p3phy_driver={
	.id="rockchip-snps-pcie3-phy",
	.name="Rockchip Synopsys PCIe 3.0 PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_p3phy_priv),
	.probe=rockchip_p3phy_probe,
	.of=(of_match*)rockchip_p3phy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rockchip_p3phy_driver);
