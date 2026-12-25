/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Device registration and display binding for Rockchip DW-MIPI-DSI. */

#define TAG "rockchip-dw-mipi-dsi"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include"rockchip-dsi.h"
#include"rockchip-dsi-registers.h"
#include"../rockchip.h"

static int rockchip_dw_dsi_probe(device*dev){
	rockchip_dw_dsi*dsi;
	const rk_dsi_variant*variant;
	dw_mipi_dsi_plat_data platform;
	const char*name;
	bool phy_only=false;
	of_node endpoint,remote;
	int r;
	if(
		!dev||!(dsi=dev->data)||!dev->of.match||!(variant=dev->of.match->data)||!dev->res||
		dev->res->length<RK_DSI_PHY_TST_CTRL1+4U
	)return ENODEV;
	dsi->dev=dev;
	dsi->variant=variant;
	mutex_init(&dsi->usage_lock,"rockchip-dsi-usage");
	dsi->base=(uint8_t*)(uintptr_t)dev->res->base;
	for(size_t i=0;variant->chips[i].reg;i++)if(variant->chips[i].reg==dev->res->base){
		dsi->chip=&variant->chips[i];
		dsi->port=(unsigned)i;
		break;
	}
	if(!dsi->chip)return ENODEV;
	if((r=rockchip_dsi_get_resources(dsi)))goto fail;
	if((r=rockchip_dsi_register_rx_provider(dsi)))goto fail;
	phy_only=dsi->rx_provider_registered&&(
		of_graph_get_endpoint_by_id(&dev->of,1,0,&endpoint)||
		of_graph_get_remote_endpoint(&endpoint,&remote)
	);
	if(phy_only){
		dev_info(dev,"%s DSI%u registered as MIPI D-PHY receiver",variant->name,dsi->port);
		return 0;
	}
	if(!(dsi->pipeline=rockchip_display_pipeline())){
		r=EPROBE_DEFER;
		goto fail;
	}
	r=rockchip_display_find_endpoint(dev,0,&dsi->plane,&dsi->crtc,&dsi->vp_id);
	if(r){
		if(r==ENODEV)r=EPROBE_DEFER;
		goto fail;
	}
	name=dsi->port?"DSI-2":"DSI-1";
	platform=(dw_mipi_dsi_plat_data){
		.output_name=name,
		.max_data_lanes=dsi->chip->max_data_lanes,
		.private=dsi,
		.phy_ops=&rockchip_dsi_phy_ops,
		.mode_valid=rockchip_dsi_mode_valid,
		.enable=rockchip_dsi_platform_enable,
		.disable=rockchip_dsi_platform_disable,
		.host_attach=rockchip_dsi_host_attach,
		.host_detach=rockchip_dsi_host_detach,
	};
	r=dw_mipi_dsi_bind(
		&dsi->controller,
		&dsi->output,
		dev,
		dsi->base,
		(size_t)dev->res->length,
		dsi->pipeline,
		dsi->plane,
		dsi->crtc,
		&platform
	);
	if(r)goto fail;
	dev_info(dev,"%s DW-MIPI-DSI%u on VP%u (%s PHY)",variant->name,dsi->port,dsi->vp_id,dsi->dphy?"external":"internal");
	return 0;
fail:
	if(dsi->rx_provider_registered){
		(void)phy_provider_unregister(&dsi->rx_provider);
		dsi->rx_provider_registered=false;
	}
	rockchip_dsi_release_resources(dsi);
	return r;
}

static int rockchip_dw_dsi_remove(device*dev){
	rockchip_dw_dsi*dsi=dev?dev->data:NULL;
	int r;
	if(!dsi)return EINVAL;
	if(dsi->rx_provider_registered&&(dsi->rx_phy.init_count||dsi->rx_phy.power_count))return EBUSY;
	if(dsi->controller){
		if((r=dw_mipi_dsi_unbind(dsi->controller)))return r;
		dsi->controller=NULL;
	}
	if(dsi->rx_provider_registered){
		if((r=phy_provider_unregister(&dsi->rx_provider)))return r;
		dsi->rx_provider_registered=false;
	}
	rockchip_dsi_release_resources(dsi);
	return 0;
}

static const of_match rockchip_dw_dsi_of_match[]={
	{"rockchip,px30-mipi-dsi",&rockchip_dsi_px30_variant},
	{"rockchip,rk3128-mipi-dsi",&rockchip_dsi_rk3128_variant},
	{"rockchip,rk3288-mipi-dsi",&rockchip_dsi_rk3288_variant},
	{"rockchip,rk3368-mipi-dsi",&rockchip_dsi_rk3368_variant},
	{"rockchip,rk3399-mipi-dsi",&rockchip_dsi_rk3399_variant},
	{"rockchip,rk3506-mipi-dsi",&rockchip_dsi_rk3506_variant},
	{"rockchip,rk3568-mipi-dsi",&rockchip_dsi_rk3568_variant},
	{"rockchip,rv1126-mipi-dsi",&rockchip_dsi_rv1126_variant},
	{NULL,NULL},
};

static display_driver rockchip_dw_dsi_driver={
	.driver={
		.id="rockchip-dw-mipi-dsi",
		.name="Rockchip DW-MIPI-DSI",
		.type=DRIVER_DISPLAY,
		.data_size=sizeof(rockchip_dw_dsi),
		.probe=rockchip_dw_dsi_probe,
		.remove=rockchip_dw_dsi_remove,
		.of=(of_match*)rockchip_dw_dsi_of_match,
		.features={
			.mmio=true,
			.translatable=true,
			.irq=true,
		},
	},
	.ops=&display_pipeline_ops,
};

REGISTER_DRIVER(rockchip_dw_dsi_driver);
