/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-dsi-phy"
#include"qcom-dsi-phy.h"
#include<kernel/power/qcom-supply-entries.h>

static int qcom_dsi_phy_cleanup(qcom_dsi_phy*d){
	int r;
	if(d->phy_registered){
		if((r=phy_provider_unregister(&d->phy_provider))!=0)return r;
		d->phy_registered=false;
	}
	if((r=dsi_phy_unregister_clocks(d))!=0)return r;
	dsi_phy_put_resources(d);
	return 0;
}

static int qcom_dsi_phy_probe(device*dev){
	qcom_dsi_phy*d;
	of_node clock_node;
	int cleanup,r;
	if(unlikely(!dev||!(d=dev->data)||!dev->of.match||!(d->variant=dev->of.match->data)))return ENODEV;
	d->dev=dev;
	spinlock_init(&d->lock);
	if((r=dsi_phy_map_resources(d))!=0)return r;
	if((r=dsi_phy_parse_tuning(d))!=0)return r;
	clock_node=dev->of;
	if(d->variant->downstream_pll_provider&&(r=dsi_phy_downstream_pll_node(d,&clock_node))!=0)return r;
	if(d->variant->iface_clk_optional)d->iface_clk=clk_get_optional_from_node(dev,&clock_node,"iface");
	else d->iface_clk=clk_get_from_node(dev,&clock_node,"iface");
	if(!d->iface_clk&&errno)return errno;
	d->ref_clk=clk_get_optional_from_node(dev,&clock_node,"ref");
	if(!d->ref_clk&&errno){
		r=errno;
		goto fail;
	}
	for(unsigned i=0;i<d->variant->supply_count;i++){
		d->supplies[i]=regulator_get(dev,d->variant->supplies[i]);
		if(!d->supplies[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		d->supply_count++;
		r=qcom_supply_entry_set_voltage(dev,"qcom,phy-supply-entries",d->variant->supplies[i],d->supplies[i]);
		if(r&&r!=ENOTSUP)goto fail;
		if(d->variant->supply_loads[i]>0){
			r=regulator_set_load(d->supplies[i],d->variant->supply_loads[i]);
			if(r&&r!=ENOTSUP)goto fail;
		}
	}
	if((r=dsi_phy_register_clocks(d))!=0)goto fail;
	d->lane=(phy){
		.dev=dev,
		.ops=&qcom_dsi_phy_ops,
		.private=d,
	};
	d->lanes[0]=&d->lane;
	d->phy_provider=(phy_provider){
		.dev=dev,
		.phys=d->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&d->phy_provider))!=0)goto fail;
	d->phy_registered=true;
	dev_info(dev,"%s DSI PHY%u registered",d->variant->name,d->id);
	return 0;
fail:
	cleanup=qcom_dsi_phy_cleanup(d);
	if(cleanup){
		dev->remove_pending=true;
		return cleanup;
	}
	return r;
}

static int qcom_dsi_phy_remove(device*dev){
	qcom_dsi_phy*d=dev?dev->data:NULL;
	if(unlikely(!d))return EINVAL;
	if(d->lane.init_count||d->lane.power_count)return EBUSY;
	return qcom_dsi_phy_cleanup(d);
}

static driver qcom_dsi_phy_driver={
	.id="qcom-dsi-phy",
	.name="Qualcomm MSM DSI PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_dsi_phy),
	.probe=qcom_dsi_phy_probe,
	.remove=qcom_dsi_phy_remove,
	.of=(of_match*)qcom_dsi_phy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_dsi_phy_driver);
