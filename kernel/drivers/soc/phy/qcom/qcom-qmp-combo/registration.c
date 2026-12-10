/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-combo-phy"
#include"qcom-qmp-combo.h"
#include"hardware-data.h"

static int qmp_combo_typec_mux_set(
	typec_mux_dev*mux,
	const typec_mux_state*state
){
	struct qmp_combo*qmp=typec_mux_get_drvdata(mux);
	typec_dp_mode dp;
	enum qmpphy_mode mode;
	int r;
	if(unlikely(!qmp||!state))return EINVAL;
	r = typec_dp_mode_decode(state, &dp);
	if (r)
		return r;
	if (dp.active && (state->mode == TYPEC_DP_STATE_A ||
			  state->mode == TYPEC_DP_STATE_B))
		return EINVAL;
	mode = dp.active ?
		       (dp.usb3 ? QMPPHY_MODE_USB3DP : QMPPHY_MODE_DP_ONLY) :
		       QMPPHY_MODE_USB3_ONLY;
	return qmp_combo_typec_set_mode(qmp,mode);
}

const phy_ops qmp_combo_usb_phy_ops={
	.init=qmp_combo_usb_init,
	.exit=qmp_combo_usb_exit,
	.power_on=qmp_combo_usb_power_on,
	.power_off=qmp_combo_usb_power_off,
	.set_mode=qmp_combo_usb_set_mode,
	.apply_usb_config=qmp_combo_apply_usb_config,
	.finish_usb_config=qmp_combo_finish_usb_config,
};

const phy_ops qmp_combo_dp_phy_ops={
	.init=qmp_combo_dp_init,
	.exit=qmp_combo_dp_exit,
	.power_on=qmp_combo_dp_power_on,
	.power_off=qmp_combo_dp_power_off,
	.configure=qmp_combo_dp_configure,
};

static int qmp_combo_region_at(
	struct qmp_combo*qmp,size_t offset,
	qmp_region*region
){
	device_mem*mem=qmp->dev->res;
	if(unlikely(!mem||mem->length>SIZE_MAX||offset>mem->length))return ERANGE;
	region->base=(uint8_t*)(uintptr_t)mem->base+offset;
	region->length=(size_t)mem->length-offset;
	return 0;
}

static int qmp_combo_parse_modern(struct qmp_combo*qmp){
	const struct qmp_combo_offsets*o=qmp->cfg->offsets;
	bool dp;
	int r;
	if(unlikely(!o))return EINVAL;
	/* A downstream node maps only the USB half; its DP PHY belongs to a separate node. */
	dp=!qmp->downstream||o->dp_dp_phy<qmp->dev->res->length;
#define REGION(_field,_offset) do{ \
	if((r=qmp_combo_region_at(qmp,o->_offset,&qmp->_field))!=0)return r; \
}while(0)
	REGION(com,com);REGION(serdes,usb3_serdes);
	if(o->aon_toggle)REGION(aon_toggle,aon_toggle);
	REGION(tx,txa);REGION(rx,rxa);REGION(tx2,txb);REGION(rx2,rxb);
	REGION(pcs,usb3_pcs);REGION(pcs_misc,usb3_pcs_misc);
	REGION(pcs_usb,usb3_pcs_usb);
	if(o->usb3_pcs_aon)REGION(pcs_aon,usb3_pcs_aon);
	if(dp){
		REGION(dp_serdes,dp_serdes);
		REGION(dp_phy,dp_dp_phy);
		if(o->dp_txa){
			REGION(dp_tx,dp_txa);
			REGION(dp_tx2,dp_txb);
		}
		else qmp->dp_tx=qmp->tx,qmp->dp_tx2=qmp->tx2;
	}
#undef REGION
	qmp->usb_node=qmp->dp_node=qmp->dev->of;
	return 0;
}

static device_mem*qmp_combo_resource_index(device*dev,unsigned index){
	device_mem*mem=dev?dev->res:NULL;
	while(mem&&index--)mem=mem->next;
	return mem;
}

static device_mem*qmp_combo_find_resource(struct qmp_combo*qmp,uint64_t real){
	for(device_mem*mem=qmp->dev->res;mem;mem=mem->next)
		if(mem->real==real)return mem;
	return NULL;
}

static int qmp_combo_map_node_reg(
	struct qmp_combo*qmp,const of_node*node,
	unsigned index,qmp_region*region
){
	device_mem*parent=qmp->dev->res,*mem;
	uint64_t address,size;
	if(
		unlikely(
			!parent||!node||!region||!of_get_reg((of_node*)node,index,&address,&size)||!size||
			size>SIZE_MAX||address>(uint64_t)(uintptr_t)-1
		)
	)return EINVAL;
	for(mem=qmp->dev->res;mem;mem=mem->next)
		if(address>=mem->real&&address-mem->real<mem->length&&size<=mem->length-(address-mem->real)){
			region->base=(uint8_t*)(uintptr_t)mem->base+
				(size_t)(address-mem->real);
			region->length=(size_t)size;
			return 0;
		}
	if(address<parent->length&&size<=parent->length-address){
		region->base=(uint8_t*)(uintptr_t)parent->base+(size_t)address;
		region->length=(size_t)size;
		return 0;
	}
	mem=qmp_combo_find_resource(qmp,address);
	if(!mem)mem=device_mem_add(qmp->dev,(uintptr_t)address,(uintn_t)size);
	if(!mem)return errno?:ENOMEM;
	region->base=(uint8_t*)(uintptr_t)mem->base,region->length=(size_t)size;
	return 0;
}

static int qmp_combo_find_named_child(
	struct qmp_combo*qmp,const char*wanted,
	of_node*out
){
	fdt tree=of_node_get_fdt(&qmp->dev->of);
	size_t length=strlen(wanted);
	int node;
	if(unlikely(!tree||!out))return ENODEV;
	for(node=fdt_first_subnode(tree,qmp->dev->of.node);node>=0;
	node=fdt_next_subnode(tree,node)){
		const char*name=fdt_get_name(tree,node,NULL);
		of_node child={.fdt=qmp->dev->of.fdt,.node=node};
		if(!name||!of_is_enabled(&child)||strncmp(name,wanted,length)||(name[length]&&name[length]!='@'))continue;
		*out=child;
		return 0;
	}
	return ENOENT;
}

static int qmp_combo_parse_legacy(struct qmp_combo*qmp){
	device_mem*mem;
	int r;
	if((r=qmp_combo_find_named_child(qmp,"usb3-phy",&qmp->usb_node))!=0)
		return r;
	if((r=qmp_combo_find_named_child(qmp,"dp-phy",&qmp->dp_node))!=0)
		return r;
	qmp->legacy=true;
	mem=qmp_combo_resource_index(qmp->dev,0);
	if(!mem||mem->length>SIZE_MAX)return EINVAL;
	qmp->serdes=(qmp_region){(uint8_t*)(uintptr_t)mem->base,(size_t)mem->length};
	mem=qmp_combo_resource_index(qmp->dev,1);
	if(!mem||mem->length>SIZE_MAX)return EINVAL;
	qmp->com=(qmp_region){(uint8_t*)(uintptr_t)mem->base,(size_t)mem->length};
	mem=qmp_combo_resource_index(qmp->dev,2);
	if(!mem||mem->length>SIZE_MAX)return EINVAL;
	qmp->dp_serdes=(qmp_region){(uint8_t*)(uintptr_t)mem->base,(size_t)mem->length};
#define MAP_USB(_index,_field) do{ \
	if((r=qmp_combo_map_node_reg(qmp,&qmp->usb_node,_index, \
	&qmp->_field))!=0)return r; \
}while(0)
	MAP_USB(0,tx);MAP_USB(1,rx);MAP_USB(2,pcs);
	MAP_USB(3,tx2);MAP_USB(4,rx2);
	r=qmp_combo_map_node_reg(qmp,&qmp->usb_node,5,&qmp->pcs_misc);
	if(r==EINVAL||r==ENOENT)memzero(&qmp->pcs_misc,sizeof(qmp->pcs_misc));
	else if(r)return r;
#undef MAP_USB
	if(qmp->cfg->pcs_usb_offset){
		if(qmp->cfg->pcs_usb_offset>=qmp->pcs.length)return ERANGE;
		qmp->pcs_usb.base=qmp->pcs.base+qmp->cfg->pcs_usb_offset;
		qmp->pcs_usb.length=qmp->pcs.length-qmp->cfg->pcs_usb_offset;
	}
	if((r=qmp_combo_map_node_reg(qmp,&qmp->dp_node,0,&qmp->dp_tx))!=0)return r;
	if((r=qmp_combo_map_node_reg(qmp,&qmp->dp_node,2,&qmp->dp_phy))!=0)return r;
	if((r=qmp_combo_map_node_reg(qmp,&qmp->dp_node,3,&qmp->dp_tx2))!=0)return r;
	return 0;
}

static int qmp_combo_static_orientation(struct qmp_combo*qmp){
	of_node endpoint;
	bool dp_known=false,usb_known=false,dp_reverse=false,usb_reverse=false;
	int count;
	if(!of_graph_get_endpoint_by_id(&qmp->dev->of,0,0,&endpoint)){
		count=of_count_u32(&endpoint,"data-lanes");
		if(count>0){
			uint32_t first;
			if (count != 1 && count != 2 && count != 4)
				return EINVAL;
			if (of_read_u32_index(&endpoint, "data-lanes", 0,
					      &first) != 0)
				return EINVAL;
			if(first==0)dp_reverse=true,dp_known=true;
			else if(first==3)dp_known=true;
			else return EINVAL;
			for (int i = 0; i < count; i++) {
				uint32_t lane;

				if (of_read_u32_index(&endpoint, "data-lanes",
						      i, &lane) != 0 ||
				    lane != (dp_reverse ? (unsigned int)i :
							  3U - (unsigned int)i))
					return EINVAL;
			}
			qmp->dp_lane_limit = (unsigned int)count;
		}
	}
	if(!of_graph_get_endpoint_by_id(&qmp->dev->of,0,1,&endpoint)){
		count=of_count_u32(&endpoint,"data-lanes");
		if(count>0){
			uint32_t first;
			if (count != 2)
				return EINVAL;
			if (of_read_u32_index(&endpoint, "data-lanes", 0,
					      &first) != 0)
				return EINVAL;
			if(first==2)usb_reverse=true,usb_known=true;
			else if(first==1)usb_known=true;
			else return EINVAL;
			uint32_t second;

			if (of_read_u32_index(&endpoint, "data-lanes", 1,
					      &second) != 0 ||
			    second != (usb_reverse ? 3U : 0U))
				return EINVAL;
		}
	}
	if(dp_known&&usb_known&&dp_reverse!=usb_reverse)return EINVAL;
	if (dp_known && usb_known && qmp->dp_lane_limit > 2)
		return EINVAL;
	qmp->reverse=dp_known?dp_reverse:(usb_known?usb_reverse:false);
	qmp->static_orientation=dp_known||usb_known;
	if(dp_known&&!usb_known)qmp->qmpphy_mode=QMPPHY_MODE_DP_ONLY;
	else if(usb_known&&!dp_known)qmp->qmpphy_mode=QMPPHY_MODE_USB3_ONLY;
	else qmp->qmpphy_mode=QMPPHY_MODE_USB3DP;
	if (qmp->qmpphy_mode == QMPPHY_MODE_USB3_ONLY)
		qmp->dp_lane_limit = 0;
	else if (qmp->qmpphy_mode == QMPPHY_MODE_USB3DP)
		qmp->dp_lane_limit = MIN(qmp->dp_lane_limit, 2U);
	return 0;
}

static uint64_t qmp_dp_link_recalc(clk_hw*hw,uint64_t parent_rate){
	struct qmp_combo*qmp=hw?hw->private:NULL;
	(void)parent_rate;
	return qmp?(uint64_t)qmp->dp_opts.link_rate*100000U:0;
}

static uint64_t qmp_dp_pixel_recalc(clk_hw*hw,uint64_t parent_rate){
	struct qmp_combo*qmp=hw?hw->private:NULL;
	(void)parent_rate;
	if(!qmp)return 0;
	switch(qmp->dp_opts.link_rate){
		case 1620:return 810000000U;
		case 2700:return 1350000000U;
		case 5400:return 1350000000U;
		case 8100:return 1350000000U;
		default:return 0;
	}
}

static const clk_ops qmp_dp_link_clk_ops={.recalc_rate=qmp_dp_link_recalc};
static const clk_ops qmp_dp_pixel_clk_ops={.recalc_rate=qmp_dp_pixel_recalc};

static void qmp_combo_unregister_clocks(struct qmp_combo*qmp){
	while(qmp->clock_provider_count){
		qmp->clock_provider_count--;
		(void)clk_provider_unregister(&qmp->clock_providers[
			qmp->clock_provider_count]);
	}
	while(qmp->clock_hw_count){
		clk_hw*hw=qmp->clock_hws[--qmp->clock_hw_count];
		(void)clk_hw_unregister(hw);
	}
}

static int qmp_combo_register_clock_provider(
	struct qmp_combo*qmp,
	clk_provider*provider,const of_node*node,clk_hw**hws,unsigned count,
	unsigned cells
){
	fdt tree=of_node_get_fdt((of_node*)node);
	int r;
	if(unlikely(!tree))return ENODEV;
	*provider=(clk_provider){
		.dev=qmp->dev,
		.of_fdt=tree,
		.of_node=node->node,
		.clocks=hws,
		.num_clocks=count,
		.clock_cells=cells,
		.of_node_valid=true,
	};
	if((r=clk_provider_register(provider))!=0)return r;
	qmp->clock_provider_count++;
	return 0;
}

static int qmp_combo_register_clocks(struct qmp_combo*qmp){
	uint32_t cells;
	int r;
	if(qmp->downstream)return 0;
	snprintf(qmp->clock_names[0],sizeof(qmp->clock_names[0]),"%s::pipe_clk",qmp->dev->id);
	snprintf(qmp->clock_names[1],sizeof(qmp->clock_names[1]),"%s::dp_link_clk",qmp->dev->id);
	snprintf(qmp->clock_names[2],sizeof(qmp->clock_names[2]),"%s::dp_vco_div_clk",qmp->dev->id);
	qmp->pipe_hw=clk_fixed_rate_init(&qmp->pipe_fixed,qmp->clock_names[0],125000000U);
	if(!qmp->pipe_hw)return errno?:EINVAL;
	qmp->dp_link_hw=(clk_hw){
		.name=qmp->clock_names[1],
		.ops=&qmp_dp_link_clk_ops,
		.private=qmp,
	};
	qmp->dp_pixel_hw=(clk_hw){
		.name=qmp->clock_names[2],
		.ops=&qmp_dp_pixel_clk_ops,
		.private=qmp,
	};
	qmp->clock_hws[0]=qmp->pipe_hw;
	qmp->clock_hws[1]=&qmp->dp_link_hw;
	qmp->clock_hws[2]=&qmp->dp_pixel_hw;
	for(;qmp->clock_hw_count<3;qmp->clock_hw_count++)
		if((r=clk_hw_register(qmp->clock_hws[qmp->clock_hw_count]))!=0)
			goto fail;
	if(!qmp->legacy){
		if(of_read_u32(&qmp->dev->of,"#clock-cells",&cells)<0||cells!=1){
			r=EINVAL;goto fail;
		}
		r=qmp_combo_register_clock_provider(qmp,&qmp->clock_providers[0],&qmp->dev->of,qmp->clock_hws,3,1);
	}else{
		qmp->legacy_usb_clock_hws[0]=qmp->pipe_hw;
		qmp->legacy_dp_clock_hws[0]=&qmp->dp_link_hw;
		qmp->legacy_dp_clock_hws[1]=&qmp->dp_pixel_hw;
		r=qmp_combo_register_clock_provider(qmp,&qmp->clock_providers[0],&qmp->usb_node,qmp->legacy_usb_clock_hws,1,0);
		if(r)goto fail;
		r=qmp_combo_register_clock_provider(qmp,&qmp->clock_providers[1],&qmp->dp_node,qmp->legacy_dp_clock_hws,2,1);
	}
	if(r)goto fail;
	return 0;
fail:
	qmp_combo_unregister_clocks(qmp);
	return r;
}

static int qmp_combo_register_phys(struct qmp_combo*qmp){
	uint32_t cells;
	int r;
	if(!qmp->legacy&&!qmp->downstream&&(of_read_u32(&qmp->dev->of,"#phy-cells",&cells)<0||cells!=1))
		return EINVAL;
	qmp->usb_lane=(phy){.dev=qmp->dev,.ops=&qmp_combo_usb_phy_ops,.private=qmp};
	qmp->dp_lane=(phy){.dev=qmp->dev,.ops=&qmp_combo_dp_phy_ops,.private=qmp};
	if(qmp->legacy){
		qmp->usb_lane.of_node=qmp->usb_node.node;
		qmp->usb_lane.of_node_valid=true;
		qmp->dp_lane.of_node=qmp->dp_node.node;
		qmp->dp_lane.of_node_valid=true;
	}
	qmp->phys[QMP_COMBO_USB3_PHY]=&qmp->usb_lane;
	qmp->phys[QMP_COMBO_DP_PHY]=&qmp->dp_lane;
	qmp->phy_provider=(phy_provider){
		.dev=qmp->dev,
		.phys=qmp->phys,
		.count=2,
		.cells=qmp->legacy||qmp->downstream?0:1,
	};
	if((r=phy_provider_register(&qmp->phy_provider))!=0)return r;
	return 0;
}

static bool qmp_combo_property_present(struct qmp_combo*qmp,const char*name){
	fdt tree=qmp?of_node_get_fdt(&qmp->dev->of):NULL;
	return tree&&fdt_getprop(tree,qmp->dev->of.node,name,NULL)!=NULL;
}

static bool qmp_combo_pins_select_portselect(of_node*node,unsigned depth){
	fdt tree=of_node_get_fdt(node);
	char*function=of_read_string(node,"function",NULL);
	bool found=false;
	int child;
	if(function){
		found=!strcmp(function,"usb_phy")||!strcmp(function,"usb_phy_ps")||
			!strcmp(function,"usb0_phy_ps");
		free(function);
	}
	if(found||!tree||depth>=2)return found;
	fdt_for_each_subnode(child,tree,node->node){
		of_node sub={.fdt=node->fdt,.node=child};
		if(qmp_combo_pins_select_portselect(&sub,depth+1))return true;
	}
	return false;
}

/* True only when the default pinctrl state explicitly muxes the USB PHY port-select pin. */
static bool qmp_combo_default_state_has_portselect(struct qmp_combo*qmp){
	of_node*node=&qmp->dev->of;
	fdt tree=of_node_get_fdt(node);
	char prop[32];
	int index,count;
	if(!tree)return false;
	/* The state pinctrl_select_state_from_node() applies as "default": the
	 * named one, or an unnamed pinctrl-0 when the node names no states. */
	index=fdt_stringlist_search(tree,node->node,"pinctrl-names","default");
	if(index<0&&!fdt_getprop(tree,node->node,"pinctrl-names",NULL))index=0;
	if(index<0||snprintf(prop,sizeof(prop),"pinctrl-%d",index)>=(int)sizeof(prop))return false;
	count=of_count_u32(node,prop);
	for(int i=0;i<count;i++){
		of_phandle_args args;
		if(of_parse_phandle_with_fixed_args(node,prop,0,i,&args))continue;
		if(qmp_combo_pins_select_portselect(&args.node,0))return true;
	}
	return false;
}

static void qmp_combo_unregister_typec(struct qmp_combo*qmp){
	if(qmp->typec_mux)typec_mux_unregister(qmp->typec_mux),qmp->typec_mux=NULL;
	if(qmp->typec_sw)typec_switch_unregister(qmp->typec_sw),qmp->typec_sw=NULL;
}

static int qmp_combo_register_typec(struct qmp_combo*qmp,bool mux){
	typec_switch_desc sw_desc={
		.name="qmp-combo-orientation",
		.set=qmp_combo_typec_switch_set,
		.set_port=qmp_combo_typec_switch_set_port,
		.driver_data=qmp,
	};
	typec_mux_desc mux_desc={
		.name="qmp-combo-mode",
		.set=qmp_combo_typec_mux_set,
		.driver_data=qmp,
	};
	qmp->typec_sw=typec_switch_register(qmp->dev,&sw_desc);
	if(!qmp->typec_sw)return errno?:EIO;
	if(!mux)return 0;
	qmp->typec_mux=typec_mux_register(qmp->dev,&mux_desc);
	if(!qmp->typec_mux){
		int r=errno?:EIO;
		qmp_combo_unregister_typec(qmp);
		return r;
	}
	return 0;
}

int qmp_combo_probe(device*dev){
	struct qmp_combo*qmp;
	bool dynamic,legacy_switch;
	int r;
	if(unlikely(!dev||!(qmp=dev->data)||!dev->res))return EINVAL;
	memzero(qmp,sizeof(*qmp)),qmp->dev=dev;
	if((r=qmp_combo_select_match(dev,qmp))!=0)return r;
	mutex_init(&qmp->lock,"qmp-combo");
	qmp->config_wait=(wait_queue)wait_queue_initiator("qmp-combo-config");
	if(qmp_combo_find_named_child(qmp,"usb3-phy",&qmp->usb_node)==0)
		r=qmp_combo_parse_legacy(qmp);
	else r=qmp_combo_parse_modern(qmp);
	if(r||(r=qmp_combo_validate(qmp))!=0)return r;
	dynamic=qmp_combo_property_present(qmp,"mode-switch")||
		qmp_combo_property_present(qmp,"orientation-switch");
	qmp->qmpphy_mode=QMPPHY_MODE_USB3DP,qmp->reverse=false;
	qmp->dp_lane_limit = 2;
	if(!dynamic&&(r=qmp_combo_static_orientation(qmp))!=0)return r;
	r=pinctrl_select_state(dev,"default");
	if(r&&r!=ENOENT&&r!=ENODEV)return r;
	qmp->hw_portselect=qmp->downstream&&r==0&&qmp_combo_default_state_has_portselect(qmp);
	qmp->hw_portselect_active=qmp->hw_portselect&&!qmp->static_orientation;
	qmp->requested_mode=qmp->qmpphy_mode;
	if((r=qmp_combo_get_resources(qmp))!=0)goto fail_resources;
	legacy_switch=(qmp->legacy||qmp->downstream)&&
		qmp->qmpphy_mode==QMPPHY_MODE_USB3DP;
	if((r=qmp_combo_register_clocks(qmp))!=0)goto fail_resources;
	if((r=qmp_combo_register_phys(qmp))!=0)goto fail_clocks;
	if((dynamic||legacy_switch)&&(r=qmp_combo_register_typec(qmp,dynamic))!=0)goto fail_phys;
	qmp->usb_lane.usb_orientation_events=qmp->typec_sw!=NULL;
	dev_info(dev,"Qualcomm QMP USB3/DP combo PHY registered%s",qmp->legacy||qmp->downstream?" (legacy DT)":"");
	return 0;
fail_phys:
	(void)phy_provider_unregister(&qmp->phy_provider);
fail_clocks:
	qmp_combo_unregister_clocks(qmp);
fail_resources:
	qmp_combo_put_resources(qmp);
	return r;
}

int qmp_combo_remove(device*dev){
	struct qmp_combo*qmp=dev?dev->data:NULL;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	if(qmp->common_users||qmp->usb_powered||qmp->dp_powered)r=EBUSY;
	else r=0;
	mutex_unlock(&qmp->lock);
	if(r)return r;
	if(qmp->phy_provider.registered&&(r=phy_provider_unregister(&qmp->phy_provider))!=0)return r;
	qmp_combo_unregister_typec(qmp);
	qmp_combo_unregister_clocks(qmp);
	qmp_combo_put_resources(qmp);
	return 0;
}
