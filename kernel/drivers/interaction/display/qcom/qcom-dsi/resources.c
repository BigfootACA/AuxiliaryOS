/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm MSM DSI clocks, regulators, PHY and DMA resource lifetime. */

#include"qcom-dsi-host.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/power/qcom-supply-entries.h>

static const char*const dsi_supply_candidates[]={
	"vdd",
	"vdda",
	"avdd",
	"vddio",
	"vcca",
	"lab_reg",
	"ibb_reg",
	"refgen",
	"vdda-1p2",
};

static const char*const dsi_panel_supply_candidates[]={
	"vddio",
	"lab",
	"ibb",
};

static int dsi_parse_lane_map(qcom_dsi*d){
	static const uint8_t supported[][4]={
		{0,1,2,3},
		{3,0,1,2},
		{2,3,0,1},
		{1,2,3,0},
		{0,3,2,1},
		{1,0,3,2},
		{2,1,0,3},
		{3,2,1,0},
	};
	of_node endpoint;
	uint32_t lanes[4]={0,1,2,3};
	int count;
	int r;
	if(d->downstream&&d->downstream_active)return 0;
	d->max_data_lanes=4;
	d->lanes=4;
	d->lane_swap=0;
	if((r=of_graph_get_endpoint_by_id(&d->dev->of,1,0,&endpoint))!=0)return r==ENOENT?0:r;
	count=of_count_u32(&endpoint,"data-lanes");
	if(count==-FDT_ERR_NOTFOUND||count==ENOENT)return 0;
	if(count<1||count>4)return EINVAL;
	for(int i=0;i<count;i++)if(of_read_u32_index(&endpoint,"data-lanes",i,&lanes[i])||lanes[i]>3)return EINVAL;
	for(unsigned swap=0;swap<ARRAY_SIZE(supported);swap++){
		unsigned lane;
		for(lane=0;lane<(unsigned)count;lane++)if(supported[swap][lanes[lane]]!=lane)break;
		if(lane==(unsigned)count){
			d->max_data_lanes=(unsigned)count;
			d->lanes=(unsigned)count;
			d->lane_swap=swap;
			return 0;
		}
	}
	return EINVAL;
}

static int dsi_detect_phy_mode(qcom_dsi*d){
	of_phandle_args args;
	uint32_t type;
	int r;
	if(d->downstream&&d->downstream_active)return 0;
	r=of_parse_phandle_with_args(
		&d->dev->of,
		"phys",
		"#phy-cells",
		0,
		&args
	);
	if(r)return d->downstream&&(r==ENOENT||r==ENODEV)?0:r;
	if(!of_read_u32(&args.node,"phy-type",&type))d->cphy=type==11;
	return 0;
}

/*
 * The downstream display node lists the PLL outputs of both PHYs plus the
 * esync RCG; a single-link controller must not enable the other PHY's PLL,
 * which stays unpowered after a cold start.
 */
static bool dsi_skip_display_clock(qcom_dsi*d,const char*name){
	size_t length=strlen(name);
	if(!strcmp(name,"esync_clk_rcg"))return true;
	if(strncmp(name,"pll_",4)||!length)return false;
	if(name[length-1]<'0'||name[length-1]>'9')return false;
	if(d->bonded)return false;
	return (unsigned)(name[length-1]-'0')!=d->downstream_controller_index;
}

static int dsi_get_clocks_from_node(qcom_dsi*d,of_node*node,bool display){
	unsigned base=d->clock_count;
	int count=of_count_string(node,"clock-names");
	if(count<0)return count==-FDT_ERR_NOTFOUND?0:EINVAL;
	if((unsigned)count>ARRAY_SIZE(d->clocks)-base)return E2BIG;
	for(int i=0;i<count;i++){
		unsigned index=d->clock_count;
		d->clock_names[index]=of_read_string_index(node,"clock-names",i,NULL);
		if(!d->clock_names[index])return EINVAL;
		if(display&&dsi_skip_display_clock(d,d->clock_names[index])){
			free(d->clock_names[index]);
			d->clock_names[index]=NULL;
			continue;
		}
		d->clocks[index]=clk_get_index_from_node(d->dev,node,(unsigned)i);
		if(!d->clocks[index]){
			int r=errno?:EPROBE_DEFER;
			if(r!=EPROBE_DEFER)dev_err(d->dev,"clock %s: %s",d->clock_names[index],strerror(r));
			free(d->clock_names[index]);
			d->clock_names[index]=NULL;
			return r;
		}
		d->clock_count++;
	}
	return 0;
}

static int dsi_get_clocks(qcom_dsi*d){
	int r;
	if((r=dsi_get_clocks_from_node(d,&d->dev->of,false))!=0)return r;
	if(d->downstream&&d->downstream_active)
		return dsi_get_clocks_from_node(d,&d->downstream_display,true);
	return 0;
}

static clk*dsi_find_clock(qcom_dsi*d,const char*name){
	for(unsigned i=0;i<d->clock_count;i++)if(!strcmp(d->clock_names[i],name))return d->clocks[i];
	return NULL;
}

static int dsi_detect_version(qcom_dsi*d){
	clk*iface=dsi_find_clock(d,"iface");
	uint32_t version;
	int r;
	if(iface&&(r=clk_prepare_enable(iface))!=0)return r;
	version=dsi_raw_read(d,DSI_VERSION);
	if((version>>24)>0&&(version>>24)<=2){
		d->is_6g=false;
		d->base=d->raw_base;
		d->length=d->raw_length;
		d->hw_version=version;
	}else{
		version=dsi_raw_read(d,DSI_VERSION+DSI_6G_REG_SHIFT);
		if((version>>24)!=3&&!d->variant->force_6g){
			if(iface)clk_disable_unprepare(iface);
			return ENODEV;
		}
		d->is_6g=true;
		d->base=d->raw_base+DSI_6G_REG_SHIFT;
		d->length=d->raw_length-DSI_6G_REG_SHIFT;
		d->hw_version=dsi_raw_read(d,0);
	}
	if(iface)clk_disable_unprepare(iface);
	return 0;
}

static int dsi_get_supplies(qcom_dsi*d){
	char property[48];
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(dsi_supply_candidates);i++){
		snprintf(property,sizeof(property),"%s-supply",dsi_supply_candidates[i]);
		if(!dsi_property_present(&d->dev->of,property))continue;
		d->supplies[d->supply_count]=regulator_get(d->dev,dsi_supply_candidates[i]);
		if(!d->supplies[d->supply_count])return errno?:EPROBE_DEFER;
		d->supply_names[d->supply_count]=dsi_supply_candidates[i];
		d->supply_loads[d->supply_count]=dsi_supply_load(d,dsi_supply_candidates[i]);
		d->supply_count++;
		r=qcom_supply_entry_set_voltage(d->dev,"qcom,ctrl-supply-entries",dsi_supply_candidates[i],d->supplies[d->supply_count-1U]);
		if(r&&r!=ENOTSUP)return r;
		if(d->supply_loads[d->supply_count-1U]>0){
			r=regulator_set_load(d->supplies[d->supply_count-1U],d->supply_loads[d->supply_count-1U]);
			if(r&&r!=ENOTSUP)return r;
		}
	}
	return 0;
}

static int dsi_get_panel_supply(qcom_dsi*d,const char*name){
	qcom_dsi_supply_config*config;
	char property[32];
	int voltage,r;
	bool gpio_supply=d->panel_dvdd_gpio&&!strcmp(name,"vdd");
	snprintf(property,sizeof(property),"%s-supply",name);
	if(!gpio_supply&&!dsi_property_present(&d->downstream_display,property))return 0;
	if(d->panel_supply_count>=ARRAY_SIZE(d->panel_supplies))return E2BIG;
	config=&d->panel_supply_configs[d->panel_supply_count];
	if((r=dsi_downstream_panel_supply_config(d,name,config))!=0)return r;
	if(gpio_supply){
		d->panel_supply_names[d->panel_supply_count++]=name;
		return 0;
	}
	d->panel_supplies[d->panel_supply_count]=regulator_get_from_node(d->dev,&d->downstream_display,name);
	if(!d->panel_supplies[d->panel_supply_count])return errno?:EPROBE_DEFER;
	d->panel_supply_names[d->panel_supply_count]=name;
	d->panel_supply_count++;
	if(!config->have_voltage||!regulator_count_voltages(d->panel_supplies[d->panel_supply_count-1U]))return 0;
	voltage=regulator_get_voltage(d->panel_supplies[d->panel_supply_count-1U]);
	if(voltage>=0&&voltage>=(int)config->min_uv&&voltage<=(int)config->max_uv)return 0;
	return regulator_set_voltage(d->panel_supplies[d->panel_supply_count-1U],(int)config->min_uv,(int)config->max_uv);
}

static int dsi_get_panel_supplies(qcom_dsi*d){
	of_phandle_args args;
	const char*name;
	fdt tree;
	int node,length,r;
	if(!dsi_downstream_panel_owner(d))
		return 0;
	/* The panel's supply entries name every rail it needs. */
	if(!of_parse_phandle_with_fixed_args(&d->downstream_panel,dsi_downstream_panel_supplies_property(d),0,0,&args)&&
	   (tree=of_node_get_fdt(&args.node))){
		fdt_for_each_subnode(node,tree,args.node.node){
			name=fdt_getprop(tree,node,"qcom,supply-name",&length);
			if(!name||length<=1||name[length-1])return EINVAL;
			if((r=dsi_get_panel_supply(d,name))!=0)return r;
		}
		return 0;
	}
	/* Disabled legacy aliases are not active panel requirements. */
	for(unsigned i=0;i<ARRAY_SIZE(dsi_panel_supply_candidates);i++){
		char property[32];
		snprintf(property,sizeof(property),"%s-supply",dsi_panel_supply_candidates[i]);
		if(!of_parse_phandle_with_fixed_args(&d->downstream_display,property,0,0,&args)&&
		   !of_is_enabled(&args.node))continue;
		if((r=dsi_get_panel_supply(d,dsi_panel_supply_candidates[i]))!=0)return r;
	}
	/* Any other rail the display node names powers the panel too, in DT order. */
	if(!(tree=of_node_get_fdt(&d->downstream_display)))return 0;
	fdt_for_each_property_offset(node,tree,d->downstream_display.node){
		const char*property;
		char*id;
		bool known=false;
		size_t used;
		if(!fdt_getprop_by_offset(tree,node,&property,&length))continue;
		used=strlen(property);
		if(used<=7U||strcmp(property+used-7U,"-supply"))continue;
		used-=7U;
		for(unsigned i=0;i<ARRAY_SIZE(dsi_panel_supply_candidates);i++)
			if(strlen(dsi_panel_supply_candidates[i])==used&&!strncmp(dsi_panel_supply_candidates[i],property,used))
				known=true;
		if(known)continue;
		if(d->panel_supply_count>=ARRAY_SIZE(d->panel_supplies))return E2BIG;
		id=d->panel_supply_ids[d->panel_supply_count];
		if(used>=sizeof(d->panel_supply_ids[0]))return ENAMETOOLONG;
		memcpy(id,property,used);
		id[used]=0;
		if(!of_parse_phandle_with_fixed_args(&d->downstream_display,property,0,0,&args)&&
		   !of_is_enabled(&args.node))continue;
		if((r=dsi_get_panel_supply(d,id))!=0)return r;
	}
	return 0;
}

static int dsi_get_panel_gpio(qcom_dsi*d,const char*id,const char*label,gpio_desc**result){
	gpio_desc*desc;
	int r;
	*result=NULL;
	desc=gpiod_get_optional_from_node(d->dev,&d->downstream_display,id,GPIO_ACTIVE_HIGH);
	/* Later downstream moved the panel's own lines into its panel node. */
	if(!desc&&(errno==ENODEV||errno==ENOENT))
		desc=gpiod_get_optional_from_node(d->dev,&d->downstream_panel,id,GPIO_ACTIVE_HIGH);
	if(!desc)return errno==ENODEV||errno==ENOENT?0:errno?:EPROBE_DEFER;
	if((r=gpiod_request(desc,label))!=0){
		gpiod_put(desc);
		return r;
	}
	*result=desc;
	return 0;
}

static int dsi_get_panel_gpios(qcom_dsi*d){
	const char*reset="qcom,platform-reset";
	int r;
	if(!dsi_downstream_panel_owner(d))
		return 0;
	if(d->downstream_secondary&&dsi_property_present(&d->downstream_panel,"qcom,platform-sec-reset-gpio"))
		reset="qcom,platform-sec-reset";
	if((r=dsi_get_panel_gpio(d,reset,"qcom-dsi-panel-reset",&d->panel_reset_gpio))!=0)return r;
	if((r=dsi_get_panel_gpio(d,"qcom,panel-dvdd-1p2","qcom-dsi-panel-dvdd",&d->panel_dvdd_gpio))!=0)return r;
	return dsi_get_panel_gpio(d,"qcom,panel-mode","qcom-dsi-panel-mode",&d->panel_mode_gpio);
}

int dsi_acquire_resources(qcom_dsi*d){
	int r;
#define DSI_RESOURCE(_call,_name) do{ \
	if((r=(_call))!=0){ \
		if(r!=EPROBE_DEFER)dev_err(d->dev,"%s: %s",_name,strerror(r)); \
		return r; \
	} \
}while(0)
	DSI_RESOURCE(dsi_get_clocks(d),"clocks");
	DSI_RESOURCE(dsi_detect_version(d),"version");
	DSI_RESOURCE(dsi_get_supplies(d),"supplies");
	DSI_RESOURCE(dsi_get_panel_gpios(d),"panel GPIOs");
	DSI_RESOURCE(dsi_get_panel_supplies(d),"panel supplies");
	if(d->downstream)d->dsi_phy=dsi_downstream_get_phy(d);
	else{
		d->dsi_phy=phy_get(d->dev,"dsi");
		if(!d->dsi_phy&&errno==ENOENT)d->dsi_phy=phy_get(d->dev,NULL);
	}
	if(!d->dsi_phy)return errno?:EPROBE_DEFER;
	DSI_RESOURCE(dsi_detect_phy_mode(d),"PHY mode");
	DSI_RESOURCE(dsi_parse_lane_map(d),"lane map");
#undef DSI_RESOURCE
	return 0;
}

int dsi_alloc_command_buffer(qcom_dsi *d)
{
	int r;

	if (!d || !d->dev || d->tx_buffer)
		return EINVAL;
	d->dma_dev = d->dev;
	if (!iommu_device_is_attached(d->dma_dev)) {
		device *parent = d->dev->parent;

		d->dma_dev = parent && iommu_device_is_attached(parent) ? parent :
			qcom_dpu_dma_device(d->dpu);
		if (!d->dma_dev)
			return EPROBE_DEFER;
	}
	r = dma_set_mask_and_coherent(d->dma_dev, UINT32_MAX);
	if (r)
		return r;
	d->tx_buffer = dma_alloc_coherent(d->dma_dev, DSI_TX_BUFFER_SIZE, &d->tx_dma);
	if (!d->tx_buffer)
		return ENOMEM;
	return d->tx_dma > UINT32_MAX ? EOVERFLOW : 0;
}

int dsi_release_resources(qcom_dsi *d)
{
	int r;

	if (!d)
		return EINVAL;
	r = dsi_power_off(d);
	if (r)
		return r;
	if (d->dma_handoff_registered) {
		r = device_dma_handoff_unregister(&d->handoff);
		if (r)
			return r;
		d->dma_handoff_registered = false;
	}
	if (d->tx_buffer) {
		r = dma_free_coherent_checked(d->dma_dev ?: d->dev, DSI_TX_BUFFER_SIZE, d->tx_buffer, d->tx_dma);
		if (r)
			return r;
		d->tx_buffer = NULL;
		d->tx_dma = UINT64_MAX;
	}
	while (d->supply_count) {
		unsigned int index = d->supply_count - 1;

		r = regulator_set_load(d->supplies[index], 0);
		if (r && r != ENOTSUP)
			return r;
		regulator_put(d->supplies[index]);
		d->supplies[index] = NULL;
		d->supply_count--;
	}
	while (d->panel_supply_count) {
		unsigned int index = d->panel_supply_count - 1;

		r = d->panel_supplies[index] ? regulator_set_load(d->panel_supplies[index], 0) : 0;
		if (r && r != ENOTSUP)
			return r;
		regulator_put(d->panel_supplies[index]);
		d->panel_supplies[index] = NULL;
		d->panel_supply_configs[index] = (qcom_dsi_supply_config) { 0 };
		d->panel_supply_count--;
	}
	gpiod_put(d->panel_mode_gpio);
	d->panel_mode_gpio = NULL;
	gpiod_put(d->panel_dvdd_gpio);
	d->panel_dvdd_gpio = NULL;
	gpiod_put(d->panel_reset_gpio);
	d->panel_reset_gpio = NULL;
	r = phy_put_checked(d->dsi_phy);
	if (r)
		return r;
	d->dsi_phy = NULL;
	while (d->clock_count) {
		unsigned int index = --d->clock_count;

		clk_put(d->clocks[index]);
		d->clocks[index] = NULL;
		free(d->clock_names[index]);
		d->clock_names[index] = NULL;
	}
	return 0;
}
