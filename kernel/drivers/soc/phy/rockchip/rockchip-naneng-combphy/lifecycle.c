/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip Naneng combo PHY resource lifecycle and registration. */

#define TAG "rockchip-naneng-combphy"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<platform.h>
#include"combphy.h"

static bool rockchip_combphy_property_present(device*dev,const char*name){
	fdt tree;
	if(!dev||!name)return false;
	tree=of_node_get_fdt(&dev->of);
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL);
}

static void rockchip_combphy_put_clocks(struct rockchip_combphy_priv*priv){
	while(priv->num_clks){
		clk_put(priv->clks[--priv->num_clks]);
		priv->clks[priv->num_clks]=NULL;
	}
	priv->refclk=NULL;
}

static int rockchip_combphy_get_clocks(struct rockchip_combphy_priv*priv){
	char*name;
	int count;
	int r;
	count=of_count_string(&priv->dev->of,"clock-names");
	if(count<1)return EINVAL;
	if((unsigned)count>ROCKCHIP_COMBPHY_MAX_CLOCKS)return E2BIG;
	for(int i=0;i<count;i++){
		name=of_read_string_index(&priv->dev->of,"clock-names",i,NULL);
		if(!name){
			r=ENOMEM;
			goto fail;
		}
		priv->clks[i]=clk_get(priv->dev,name);
		if(!strncmp(name,"ref",3))priv->refclk=priv->clks[i];
		free(name);
		if(!priv->clks[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		priv->num_clks++;
	}
	if(!priv->refclk){
		r=EINVAL;
		goto fail;
	}
	return 0;
fail:
	rockchip_combphy_put_clocks(priv);
	return r;
}

static reset_control*rockchip_combphy_get_reset(device*dev){
	reset_control*reset;
	int saved;
	errno=0;
	reset=reset_control_get(dev,"phy");
	if(reset||errno!=ENOENT)return reset;
	saved=errno;
	errno=0;
	reset=reset_control_get(dev,NULL);
	if(!reset&&!errno)errno=saved;
	return reset;
}

static int rockchip_combphy_release(struct rockchip_combphy_priv*priv){
	int r;
	if(!priv)return 0;
	if(priv->provider_registered){
		if((r=phy_provider_unregister(&priv->provider))!=0)return r;
		priv->provider_registered=false;
	}
	if(priv->initialized)rockchip_combphy_ops.exit(&priv->lane);
	if(priv->supply){
		regulator_put(priv->supply);
		priv->supply=NULL;
	}
	if(priv->phy_rst){
		reset_control_put(priv->phy_rst);
		priv->phy_rst=NULL;
	}
	rockchip_combphy_put_clocks(priv);
	return 0;
}

static int rockchip_combphy_probe(device*dev){
	struct rockchip_combphy_priv*priv;
	const struct rockchip_combphy_cfg*cfg;
	uint32_t cells;
	size_t minimum;
	int r;
	if(!dev||!dev->data||!dev->of.match||!dev->of.match->data||!dev->res)return EINVAL;
	if(dev->res->length>SIZE_MAX)return EINVAL;
	priv=dev->data;
	cfg=dev->of.match->data;
	minimum=rockchip_combphy_minimum_size(cfg);
	if(dev->res->length<minimum)return ERANGE;
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells!=1)return EINVAL;
	priv->dev=dev;
	priv->cfg=cfg;
	priv->mmio=(uint8_t*)(uintptr_t)dev->res->base;
	priv->mmio_length=(size_t)dev->res->length;
	priv->id=-1;
	for(unsigned i=0;i<cfg->num_phys;i++)if(dev->res->real==cfg->phy_ids[i]){
		priv->id=(int)i;
		break;
	}
	if((r=rockchip_combphy_get_clocks(priv))!=0)return r;
	priv->pipe_grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,pipe-grf");
	if(!priv->pipe_grf){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	priv->phy_grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,pipe-phy-grf");
	if(!priv->phy_grf){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	priv->enable_ssc=rockchip_combphy_property_present(dev,"rockchip,enable-ssc");
	priv->ext_refclk=rockchip_combphy_property_present(dev,"rockchip,ext-refclk");
	priv->phy_rst=rockchip_combphy_get_reset(dev);
	if(!priv->phy_rst){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if(rockchip_combphy_property_present(dev,"phy-supply")){
		priv->supply=regulator_get(dev,"phy");
		if(!priv->supply){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	if((r=reset_control_assert(priv->phy_rst))!=0)goto fail;
	priv->lane=(phy){
		.dev=dev,
		.ops=&rockchip_combphy_ops,
		.private=priv,
	};
	priv->lanes[0]=&priv->lane;
	priv->provider=(phy_provider){
		.dev=dev,
		.phys=priv->lanes,
		.count=1,
		.cells=1,
		.xlate=rockchip_combphy_xlate,
	};
	if((r=phy_provider_register(&priv->provider))!=0)goto fail;
	priv->provider_registered=true;
	dev_info(dev,"Rockchip Naneng combo PHY%u at 0x%" FMT_H64,priv->id>=0?(unsigned)priv->id:0U,dev->res->real);
	return 0;
fail:
	{
		int cleanup=rockchip_combphy_release(priv);
		return cleanup?:r;
	}
}

static int rockchip_combphy_remove(device*dev){
	if(unlikely(!dev||!dev->data))return EINVAL;
	return rockchip_combphy_release(dev->data);
}

static driver rockchip_combphy_driver={
	.id="rockchip-naneng-combphy",
	.name="Rockchip Naneng Combo PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(struct rockchip_combphy_priv),
	.probe=rockchip_combphy_probe,
	.remove=rockchip_combphy_remove,
	.of=(of_match*)rockchip_combphy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rockchip_combphy_driver);
