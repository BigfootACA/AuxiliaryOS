/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Rockchip Innosilicon USB2 PHY support, adapted from Linux mainline.
 *
 * The GRF uses the upper half of each write as a write-enable mask.  Keep
 * those writes intact rather than using a read/modify/write regmap helper.
 */

#include"rockchip-usb2phy.h"

static uint32_t rockchip_usb2phy_mask(const struct usb2phy_reg*reg){
	if(unlikely(!reg||reg->bitend>=16||reg->bitstart>reg->bitend))return 0;
	return RK_GENMASK(reg->bitend,reg->bitstart);
}

static int rockchip_usb2phy_property_write(regmap*base,const struct usb2phy_reg*reg,bool enable){
	uint32_t mask,value;
	if(unlikely(!base||!reg))return EINVAL;
	if(unlikely(!(mask=rockchip_usb2phy_mask(reg))))return ERANGE;
	value=(enable?reg->enable:reg->disable)<<reg->bitstart;
	return regmap_write(base,reg->offset,(mask<<BIT_WRITEABLE_SHIFT)|(value&mask));
}

static int rockchip_usb2phy_property_enabled(regmap*base,const struct usb2phy_reg*reg){
	uint32_t mask,value;
	int r;
	if(unlikely(!(mask=rockchip_usb2phy_mask(reg))))return EINVAL;
	if((r=regmap_read(base,reg->offset,&value))!=0)return r;
	return ((value&mask)>>reg->bitstart)!=reg->disable;
}

static int rockchip_usb2phy_reset(rockchip_usb2phy*rphy){
	int r;
	if(!rphy->reset)return 0;
	if((r=reset_control_assert(rphy->reset))!=0)return r;
	usleep(10);
	if((r=reset_control_deassert(rphy->reset))!=0)return r;
	usleep(150);
	return 0;
}

int rk3128_usb2phy_tuning(rockchip_usb2phy*rphy){
	/* Disable the differential receiver while the PHY is suspended. */
	return regmap_write(rphy->grf,0x298,BIT(2)<<BIT_WRITEABLE_SHIFT);
}

int rk3576_usb2phy_tuning(rockchip_usb2phy*rphy){
	uint32_t reg=rphy->cfg->reg;
	int r;
	if((r=regmap_write(rphy->grf,reg+0x0010,RK_GENMASK(29,29)))!=0)
		return r;
	if((r=rockchip_usb2phy_reset(rphy))!=0)return r;
	if((r=regmap_write(rphy->grf,reg+0x000c,RK_GENMASK(27,24)|0x0900))!=0)return r;
	return regmap_write(rphy->grf,reg+0x0010,RK_GENMASK(20,19)|0x0010);
}

int rk3588_usb2phy_tuning(rockchip_usb2phy*rphy){
	uint32_t suspend_cfg=0x14;
	bool usb3_otg;
	int r;
	usb3_otg=rphy->cfg->reg==0||rphy->cfg->reg==0x4000;
	if(!usb3_otg&&rphy->cfg->reg!=0x8000&&rphy->cfg->reg!=0xc000)
		return EINVAL;
	if(usb3_otg)suspend_cfg|=1;
	if((r=regmap_write(rphy->grf,0x0008,RK_GENMASK(29,29)))!=0)
		return r;
	if((r=rockchip_usb2phy_reset(rphy))!=0)return r;
	if((r=regmap_write(rphy->grf,0x000c,RK_GENMASK(20,16)|suspend_cfg))!=0)return r;
	if((r=regmap_write(rphy->grf,0x0004,RK_GENMASK(27,24)|0x0900))!=0)return r;
	if((r=regmap_write(rphy->grf,0x0008,RK_GENMASK(20,19)|0x0010))!=0)return r;
	if(usb3_otg)
		return regmap_write(rphy->grf,0x0010,RK_GENMASK(17,16)|0x0003);
	return 0;
}

static int rockchip_usb2phy_clk_prepare(clk_hw*hw){
	rockchip_usb2phy*rphy=hw?hw->private:NULL;
	int r;
	if(unlikely(!rphy||!rphy->cfg))return EINVAL;
	r=rockchip_usb2phy_property_enabled(rphy->grf,&rphy->cfg->clkout_ctl);
	if(r<0)return r;
	if(!r){
		if((r=rockchip_usb2phy_property_write(rphy->grf,&rphy->cfg->clkout_ctl,true))!=0)return r;
		usleep(1250);
	}
	return 0;
}

static void rockchip_usb2phy_clk_unprepare(clk_hw*hw){
	rockchip_usb2phy*rphy=hw?hw->private:NULL;
	if(rphy&&rphy->cfg)(void)rockchip_usb2phy_property_write(rphy->grf,&rphy->cfg->clkout_ctl,false);
}

static int rockchip_usb2phy_clk_is_enabled(clk_hw*hw){
	rockchip_usb2phy*rphy=hw?hw->private:NULL;
	if(rphy)
		return rockchip_usb2phy_property_enabled(rphy->grf,&rphy->cfg->clkout_ctl);
	return EINVAL;
}

static uint64_t rockchip_usb2phy_clk_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;(void)parent_rate;
	return 480000000;
}

static const clk_ops rockchip_usb2phy_clk_ops={
	.prepare=rockchip_usb2phy_clk_prepare,
	.unprepare=rockchip_usb2phy_clk_unprepare,
	.is_enabled=rockchip_usb2phy_clk_is_enabled,
	.recalc_rate=rockchip_usb2phy_clk_rate,
};

static int rockchip_usb2phy_lane_init(phy*lane){
	rockchip_usb2phy_port*port=lane?lane->private:NULL;
	if(unlikely(!port||!port->rphy||!port->cfg))return EINVAL;
	return 0;
}

static int rockchip_usb2phy_lane_power_on(phy*lane){
	rockchip_usb2phy_port*port=lane?lane->private:NULL;
	rockchip_usb2phy*rphy;
	int r;
	if(unlikely(!port||!(rphy=port->rphy)||!port->cfg))return EINVAL;
	if(!port->suspended)return 0;
	if(port->supply&&(r=regulator_enable(port->supply))!=0)return r;
	if((r=clk_prepare_enable(&rphy->internal_clk))!=0)goto fail_supply;
	if((r=rockchip_usb2phy_property_write(rphy->grf,&port->cfg->phy_sus,false))!=0)goto fail_clock;
	if((r=rockchip_usb2phy_reset(rphy))!=0){
		(void)rockchip_usb2phy_property_write(rphy->grf,&port->cfg->phy_sus,true);
		goto fail_clock;
	}
	usleep(1750);
	port->suspended=false;
	return 0;
fail_clock:
	clk_disable_unprepare(&rphy->internal_clk);

fail_supply:
	if(port->supply)(void)regulator_disable(port->supply);
	return r;
}

static void rockchip_usb2phy_lane_power_off(phy*lane){
	rockchip_usb2phy_port*port=lane?lane->private:NULL;
	rockchip_usb2phy*rphy;
	if(!port||(rphy=port->rphy)==NULL||port->suspended)return;
	if(rockchip_usb2phy_property_write(rphy->grf,&port->cfg->phy_sus,true)!=0)return;
	port->suspended=true;
	clk_disable_unprepare(&rphy->internal_clk);
	if(port->supply)(void)regulator_disable(port->supply);
}

static int rockchip_usb2phy_lane_set_mode(phy*lane,phy_mode mode,unsigned submode){
	rockchip_usb2phy_port*port=lane?lane->private:NULL;
	(void)submode;
	if(unlikely(!port))return EINVAL;
	if(port->id==USB2PHY_PORT_HOST)
		return mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_HOST_SS?
			0:ENOTSUP;
	if((mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_OTG))return 0;
	return ENOTSUP;
}

static const phy_ops rockchip_usb2phy_ops={
	.init=rockchip_usb2phy_lane_init,
	.power_on=rockchip_usb2phy_lane_power_on,
	.power_off=rockchip_usb2phy_lane_power_off,
	.set_mode=rockchip_usb2phy_lane_set_mode,
};

static int rockchip_usb2phy_raw_reg(device*dev,uint32_t*reg){
	int count;
	if(unlikely(!dev||!reg))return EINVAL;
	count=of_count_u32(&dev->of,"reg");
	if(count<=0||of_read_u32_index(&dev->of,"reg",0,reg)<0)
		return ENOENT;
	if(count>2&&!*reg&&of_read_u32_index(&dev->of,"reg",1,reg)<0)
		return ENOENT;
	return 0;
}

static regmap*rockchip_usb2phy_get_grf(device*dev){
	regmap*map;
	map=syscon_regmap_lookup_by_phandle(dev,"rockchip,usbgrf");
	if(map)return map;
	if(errno!=ENOENT&&errno!=ENODEV)return NULL;
	errno=0;
	if(dev->parent&&of_node_get_fdt(&dev->parent->of)){
		map=syscon_node_to_regmap(&dev->parent->of);
		if(map)return map;
	}
	if(errno==ENOENT||errno==ENODEV)errno=EPROBE_DEFER;
	return NULL;
}

static void rockchip_usb2phy_put_clocks(rockchip_usb2phy*rphy){
	while(rphy->input_clock_count){
		clk*clock=rphy->input_clocks[--rphy->input_clock_count];
		clk_disable_unprepare(clock);
		clk_put(clock);
		rphy->input_clocks[rphy->input_clock_count]=NULL;
	}
}

static int rockchip_usb2phy_get_clocks(rockchip_usb2phy*rphy){
	int count=of_count_string(&rphy->dev->of,"clock-names"),r;
	char*name;
	if(count<0)return 0;
	if(count>ROCKCHIP_USB2PHY_MAX_CLOCKS)return E2BIG;
	for(int i=0;i<count;i++){
		name=of_read_string_index(&rphy->dev->of,"clock-names",i,NULL);
		if(!name){
			r=EINVAL;
			goto fail;
		}
		rphy->input_clocks[i]=clk_get(rphy->dev,name);
		free(name);
		if(!rphy->input_clocks[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		if((r=clk_prepare_enable(rphy->input_clocks[i]))!=0){
			clk_put(rphy->input_clocks[i]);
			rphy->input_clocks[i]=NULL;
			goto fail;
		}
		rphy->input_clock_count++;
	}
	return 0;
fail:
	rockchip_usb2phy_put_clocks(rphy);
	return r;
}

static void rockchip_usb2phy_unregister_clock(rockchip_usb2phy*rphy){
	if(rphy->clock_provider_registered){
		(void)clk_provider_unregister(&rphy->clock_provider);
		rphy->clock_provider_registered=false;
	}
	if(rphy->clock_hw_registered){
		(void)clk_hw_unregister(&rphy->clk480m_hw);
		rphy->clock_hw_registered=false;
	}
}

static int rockchip_usb2phy_register_clock(rockchip_usb2phy*rphy){
	uint32_t cells;
	char*name;
	int r;
	if(of_read_u32(&rphy->dev->of,"#clock-cells",&cells)<0)return 0;
	if(cells!=0)return EINVAL;
	strlcpy(rphy->clk_name,"clk_usbphy_480m",sizeof(rphy->clk_name));
	name=of_read_string(&rphy->dev->of,"clock-output-names",NULL);
	if(name){
		strlcpy(rphy->clk_name,name,sizeof(rphy->clk_name));
		free(name);
	}
	rphy->clk480m_hw=(clk_hw){
		.name=rphy->clk_name,
		.ops=&rockchip_usb2phy_clk_ops,
		.private=rphy,
	};
	if(rphy->input_clock_count){
		rphy->clk480m_parent[0]=rphy->input_clocks[0]->hw;
		rphy->clk480m_hw.parents=rphy->clk480m_parent;
		rphy->clk480m_hw.num_parents=1;
	}
	if((r=clk_hw_register(&rphy->clk480m_hw))!=0)return r;
	rphy->clock_hw_registered=true;
	rphy->clock_hws[0]=&rphy->clk480m_hw;
	rphy->clock_provider=(clk_provider){
		.dev=rphy->dev,
		.clocks=rphy->clock_hws,
		.num_clocks=1,
		.clock_cells=0,
	};
	if((r=clk_provider_register(&rphy->clock_provider))!=0){
		rockchip_usb2phy_unregister_clock(rphy);
		return r;
	}
	rphy->clock_provider_registered=true;
	rphy->internal_clk=(clk){
		.hw=&rphy->clk480m_hw,
		.consumer=rphy->dev,
	};
	return 0;
}

static int rockchip_usb2phy_register_lanes(rockchip_usb2phy*rphy){
	fdt tree=of_node_get_fdt(&rphy->dev->of);
	unsigned count=0;
	int node,r;
	if(unlikely(!tree))return ENODEV;
	for(node=fdt_first_subnode(tree,rphy->dev->of.node);node>=0;
	node=fdt_next_subnode(tree,node)){
		const char*name;
		of_node child={
			.fdt=rphy->dev->of.fdt,
			.node=node,
		};
		rockchip_usb2phy_port*port;
		unsigned id;
		if(!of_is_enabled(&child))continue;
		name=fdt_get_name(tree,node,NULL);
		if(!name)continue;
		if(!strcmp(name,"host-port"))id=USB2PHY_PORT_HOST;
		else if(!strcmp(name,"otg-port"))id=USB2PHY_PORT_OTG;
		else continue;
		if(id>=rphy->cfg->num_ports||rphy->lanes[id]){
			r=EINVAL;
			goto fail;
		}
		port=&rphy->ports[id];
		port->rphy=rphy,port->cfg=&rphy->cfg->port_cfgs[id];
		port->id=id,port->suspended=true;
		port->supply_consumer.of=child;
		port->supply_consumer.parent=rphy->dev;
		if(fdt_getprop(tree,node,"phy-supply",NULL)){
			port->supply=regulator_get(&port->supply_consumer,"phy");
			if(!port->supply){
				r=errno?:EPROBE_DEFER;
				goto fail;
			}
		}
		port->lane=(phy){
			.dev=rphy->dev,
			.ops=&rockchip_usb2phy_ops,
			.private=port,
			.of_node=node,
			.of_node_valid=true,
		};
		rphy->lanes[id]=&port->lane;
		count++;
	}
	if(!count){
		r=ENODEV;
		goto fail;
	}
	rphy->provider=(phy_provider){
		.dev=rphy->dev,
		.phys=rphy->lanes,
		.count=USB2PHY_NUM_PORTS,
		.cells=0,
	};
	if((r=phy_provider_register(&rphy->provider))!=0)goto fail;
	return 0;
fail:
	for(unsigned i=0;i<USB2PHY_NUM_PORTS;i++){
		regulator_put(rphy->ports[i].supply);
		rphy->ports[i].supply=NULL;
		rphy->lanes[i]=NULL;
	}
	return r;
}

int rockchip_usb2phy_probe(device*dev){
	const rockchip_usb2phy_cfg_set*set;
	rockchip_usb2phy*rphy;
	uint32_t raw_reg;
	int r;
	if(unlikely(!dev||!(rphy=dev->data)||!dev->of.match||!(set=dev->of.match->data)))return EINVAL;
	if((r=rockchip_usb2phy_raw_reg(dev,&raw_reg))!=0)return r;
	rphy->dev=dev;
	for(unsigned i=0;i<set->count;i++)if(set->cfgs[i].reg==raw_reg){
		rphy->cfg=&set->cfgs[i];
		break;
	}
	if(!rphy->cfg)r_dev_printf(EINVAL,dev,LOG_ERROR,"no PHY configuration for reg 0x%08x",raw_reg);
	rphy->grf=rockchip_usb2phy_get_grf(dev);
	if(!rphy->grf)return errno?:EPROBE_DEFER;
	rphy->reset=reset_control_get_optional(dev,"phy");
	if(!rphy->reset&&errno)return errno;
	if((r=rockchip_usb2phy_get_clocks(rphy))!=0)goto fail_reset;
	if(rphy->cfg->phy_tuning&&(r=rphy->cfg->phy_tuning(rphy))!=0)goto fail_clocks;
	if((r=rockchip_usb2phy_register_clock(rphy))!=0)goto fail_clocks;
	if((r=rockchip_usb2phy_register_lanes(rphy))!=0)goto fail_clock;
	dev_info(dev,"Rockchip USB2 PHY reg=0x%08x, %u lane(s)",raw_reg,rphy->cfg->num_ports);
	return 0;
fail_clock:
	rockchip_usb2phy_unregister_clock(rphy);
fail_clocks:
	rockchip_usb2phy_put_clocks(rphy);
fail_reset:
	reset_control_put(rphy->reset),rphy->reset=NULL;
	return r;
}
