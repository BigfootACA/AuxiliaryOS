/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm downstream DSI display-wrapper and panel property compatibility. */

#include"qcom-dsi-host.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<value.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/of.h>
#include<kernel/soc/phy.h>

static char dsi_display_selection[160];

REGISTER_CMDLINE(msm_drm_dsi_display0){
	.key="msm_drm.dsi_display0=",
	.type=cmd_cb_str,
	.target.ptr=dsi_display_selection,
	.val_len=sizeof(dsi_display_selection),
};

static bool dsi_downstream_display_selected(fdt tree,int node){
	const char*label;
	const char*separator;
	size_t length;
	int property_length;
	if(!dsi_display_selection[0])return false;
	separator=strchr(dsi_display_selection,':');
	length=separator?(size_t)(separator-dsi_display_selection):strlen(dsi_display_selection);
	label=fdt_getprop(tree,node,"label",&property_length);
	return label&&property_length>0&&!label[property_length-1]&&strlen(label)==length&&!memcmp(label,dsi_display_selection,length);
}

static int dsi_downstream_selected_topology(unsigned*index){
	const char*config;
	char*end;
	unsigned long value;
	if(unlikely(!index))return EINVAL;
	if(!(config=strchr(dsi_display_selection,':')))return ENOENT;
	if(strncmp(++config,"config",6))return EINVAL;
	config+=6;
	if(!*config)return EINVAL;
	errno=0;
	value=strtoul(config,&end,10);
	if(errno||*end||value>UINT_MAX)return ERANGE;
	*index=(unsigned)value;
	return 0;
}

static bool dsi_downstream_list_contains(
	fdt tree,int node,const char*property,int target,unsigned*index
){
	const fdt32_t*values;
	int length;
	values=fdt_getprop(tree,node,property,&length);
	if(!values||length<=0||length%(int)sizeof(*values))return false;
	for(unsigned i=0;i<(unsigned)length/sizeof(*values);i++)
		if(fdt_node_offset_by_phandle(tree,fdt32_to_cpu(values[i]))==target){
			if(index)*index=i;
			return true;
		}
	return false;
}

static int dsi_downstream_phandle_node(of_node*from,const char*property,unsigned index,of_node*out){
	of_phandle_args args;
	int r;
	if(unlikely(!from||!property||!out||index>INT_MAX))return EINVAL;
	if((r=of_parse_phandle_with_fixed_args(from,property,0,(int)index,&args))!=0)return r;
	*out=args.node;
	return 0;
}

static int dsi_downstream_find_panel(qcom_dsi *d)
{
	of_node *display = &d->downstream_display;
	fdt tree = of_node_get_fdt(display);
	const char *property = "qcom,dsi-panel";
	int length;

	if (!fdt_get_property(tree, display->node, property, &length)) {
		if (length != -FDT_ERR_NOTFOUND)
			return EINVAL;
		property = "qcom,dsi-default-panel";
		if (!fdt_get_property(tree, display->node, property, &length))
			return length == -FDT_ERR_NOTFOUND ? ENOENT : EINVAL;
		if (length != sizeof(fdt32_t))
			return EINVAL;
	}
	return dsi_downstream_phandle_node(display, property, 0,
					 &d->downstream_panel);
}

static int dsi_downstream_supply_u32(
	fdt tree,int node,const char*property,uint32_t*value,bool*present
){
	const fdt32_t*data;
	int length;
	data=fdt_getprop(tree,node,property,&length);
	if(!data){
		if(length!=-FDT_ERR_NOTFOUND)return EINVAL;
		*present=false;
		return 0;
	}
	if(length!=(int)sizeof(*data))return EINVAL;
	*value=fdt32_to_cpu(*data);
	*present=true;
	return 0;
}

int dsi_downstream_panel_supply_config(qcom_dsi*d,const char*name,qcom_dsi_supply_config*config){
	of_phandle_args args;
	fdt tree;
	bool min_present=false;
	bool max_present=false;
	bool value_present;
	uint32_t value;
	int node;
	int r;
	if(unlikely(!d||!name||!*name||!config))return EINVAL;
	*config=(qcom_dsi_supply_config){.enable_load=-1,.disable_load=-1};
	r=of_parse_phandle_with_fixed_args(
		&d->downstream_panel,"qcom,panel-supply-entries",0,0,&args
	);
	if(r)return r==ENOENT||r==-FDT_ERR_NOTFOUND?0:r;
	if(!(tree=of_node_get_fdt(&args.node)))return ENODEV;
	fdt_for_each_subnode(node,tree,args.node.node){
		const char*supply;
		int length;
		supply=fdt_getprop(tree,node,"qcom,supply-name",&length);
		if(!supply||length<=0||supply[length-1])return EINVAL;
		if(strcmp(supply,name))continue;
		config->present=true;
		r=dsi_downstream_supply_u32(
			tree,node,"qcom,supply-min-voltage",&config->min_uv,&min_present
		);
		if(r)return r;
		r=dsi_downstream_supply_u32(
			tree,node,"qcom,supply-max-voltage",&config->max_uv,&max_present
		);
		if(r)return r;
		if(min_present&&!max_present)config->max_uv=config->min_uv;
		if(max_present&&!min_present)config->min_uv=config->max_uv;
		config->have_voltage=min_present||max_present;
		if(config->have_voltage&&(config->min_uv>config->max_uv||config->max_uv>INT_MAX))return ERANGE;
		r=dsi_downstream_supply_u32(
			tree,node,"qcom,supply-enable-load",&value,&value_present
		);
		if(r)return r;
		if(value_present){
			if(value>INT_MAX)return ERANGE;
			config->enable_load=(int)value;
		}
		r=dsi_downstream_supply_u32(
			tree,node,"qcom,supply-disable-load",&value,&value_present
		);
		if(r)return r;
		if(value_present){
			if(value>INT_MAX)return ERANGE;
			config->disable_load=(int)value;
		}
		r=dsi_downstream_supply_u32(
			tree,node,"qcom,supply-post-on-sleep",&config->post_on_ms,&value_present
		);
		return r;
	}
	return 0;
}

static int dsi_downstream_find_display(qcom_dsi*d){
	of_node fallback={0};
	fdt tree=of_node_get_fdt(&d->dev->of);
	unsigned fallback_index=0;
	bool selected;
	int parent,node;
	if(unlikely(!tree))return ENODEV;
	if((parent=fdt_parent_offset(tree,d->dev->of.node))<0)return ENODEV;
	fdt_for_each_subnode(node,tree,parent){
		of_node candidate;
		unsigned index;
		if(fdt_node_check_compatible(tree,node,"qcom,dsi-display"))continue;
		if(!dsi_downstream_list_contains(tree,node,"qcom,dsi-ctrl",d->dev->of.node,&index))continue;
		candidate=d->dev->of;
		candidate.node=node;
		candidate.match=NULL;
		selected=dsi_downstream_display_selected(tree,node);
		if(selected){
			d->downstream_display=candidate;
			d->downstream_controller_index=index;
			d->downstream_active=true;
			d->downstream_topology_selected=true;
			return 0;
		}
		if(fdt_getprop(tree,node,"qcom,dsi-display-active",NULL)){
			d->downstream_display=candidate;
			d->downstream_controller_index=index;
			d->downstream_active=true;
			return 0;
		}
		if(!fallback.fdt)fallback=candidate,fallback_index=index;
	}
	if(!fallback.fdt)return ENOENT;
	d->downstream_display=fallback;
	d->downstream_controller_index=fallback_index;
	return 0;
}

static int dsi_downstream_read_timing(qcom_dsi*d,int*timing_node){
	of_node*panel=&d->downstream_panel;
	fdt tree=of_node_get_fdt(panel);
	uint32_t width,height,hfront,hback,hsync,vfront,vback,vsync,refresh;
	uint64_t clock;
	int timings,node;
	if(unlikely(!tree||!timing_node))return ENODEV;
	if((timings=fdt_subnode_offset(tree,panel->node,"qcom,mdss-dsi-display-timings"))<0)return ENOENT;
	if((node=fdt_first_subnode(tree,timings))<0)return ENOENT;
#define READ_TIMING(_property,_value) if(of_read_u32(&(of_node){.fdt=panel->fdt,.node=node},_property,&_value))return ENOENT
	READ_TIMING("qcom,mdss-dsi-panel-width",width);
	READ_TIMING("qcom,mdss-dsi-panel-height",height);
	READ_TIMING("qcom,mdss-dsi-h-front-porch",hfront);
	READ_TIMING("qcom,mdss-dsi-h-back-porch",hback);
	READ_TIMING("qcom,mdss-dsi-h-pulse-width",hsync);
	READ_TIMING("qcom,mdss-dsi-v-front-porch",vfront);
	READ_TIMING("qcom,mdss-dsi-v-back-porch",vback);
	READ_TIMING("qcom,mdss-dsi-v-pulse-width",vsync);
	READ_TIMING("qcom,mdss-dsi-panel-framerate",refresh);
#undef READ_TIMING
	d->downstream_mode=(display_timing){
		.hdisplay=width,
		.hsync_start=width+hfront,
		.hsync_end=width+hfront+hsync,
		.htotal=width+hfront+hsync+hback,
		.vdisplay=height,
		.vsync_start=height+vfront,
		.vsync_end=height+vfront+vsync,
		.vtotal=height+vfront+vsync+vback,
		.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC|DISPLAY_TIMING_PREFERRED,
	};
	clock=(uint64_t)d->downstream_mode.htotal*d->downstream_mode.vtotal*refresh;
	if(!clock||clock>UINT32_MAX*1000ULL)return ERANGE;
	d->downstream_mode.clock_khz=(uint32_t)((clock+500U)/1000U);
	*timing_node=node;
	return 0;
}

static int dsi_downstream_parse_phy_timing(qcom_dsi*d){
	uint32_t values[3];
	uint32_t value;
	int count;
	int r;
	if(unlikely(!d||!d->downstream_timing.fdt))return EINVAL;
	count=of_count_u32(&d->downstream_timing,"qcom,mdss-dsi-panel-phy-timings");
	if(count==-FDT_ERR_NOTFOUND||count==ENOENT)count=0;
	if(count&&count!=3)return EINVAL;
	if(count){
		for(unsigned i=0;i<ARRAY_SIZE(values);i++)if(of_read_u32_index(
			&d->downstream_timing,"qcom,mdss-dsi-panel-phy-timings",(int)i,&values[i]
		)!=0)return EINVAL;
		for(unsigned i=0;i<ARRAY_SIZE(values);i++){
			d->phy_timing.dphy_timing[i*4U]=(uint8_t)(values[i]>>24);
			d->phy_timing.dphy_timing[i*4U+1U]=(uint8_t)(values[i]>>16);
			d->phy_timing.dphy_timing[i*4U+2U]=(uint8_t)(values[i]>>8);
			d->phy_timing.dphy_timing[i*4U+3U]=(uint8_t)values[i];
		}
		d->phy_timing.dphy_timing_valid=true;
	}
	r=of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-t-clk-pre",&value);
	if(!r){
		if(value>UINT8_MAX)return ERANGE;
		d->phy_timing.clk_pre=(uint8_t)value;
		d->phy_timing.clk_pre_valid=true;
	}else if(r!=-FDT_ERR_NOTFOUND&&r!=ENOENT)return EINVAL;
	r=of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-t-clk-post",&value);
	if(!r){
		if(value>UINT8_MAX)return ERANGE;
		d->phy_timing.clk_post=(uint8_t)value;
		d->phy_timing.clk_post_valid=true;
	}else if(r!=-FDT_ERR_NOTFOUND&&r!=ENOENT)return EINVAL;
	return 0;
}

static int dsi_downstream_parse_trigger(qcom_dsi*d){
	char*trigger;
	int r=0;
	if(unlikely(!d))return EINVAL;
	d->dma_trigger=DSI_TRIG_DMA_SW;
	trigger=of_read_string(&d->downstream_panel,"qcom,mdss-dsi-dma-trigger",NULL);
	if(!trigger)return 0;
	if(!strcmp(trigger,"none"))d->dma_trigger=0;
	else if(!strcmp(trigger,"trigger_te"))d->dma_trigger=2U;
	else if(!strcmp(trigger,"trigger_sw"))d->dma_trigger=DSI_TRIG_DMA_SW;
	else if(!strcmp(trigger,"trigger_sw_seof"))d->dma_trigger=5U;
	else if(!strcmp(trigger,"trigger_sw_te"))d->dma_trigger=6U;
	else r=EINVAL;
	free(trigger);
	return r;
}

static void dsi_downstream_fill_rc_tables(display_dsc_config*c){
	static const uint16_t thresholds[]={896,1792,2688,3584,4480,5376,6272,6720,7168,7616,7744,7872,8000,8064};
	static const int8_t ranges[][3]={
		{0,4,2},{0,4,0},{1,5,0},{1,6,-2},{3,7,-4},
		{3,7,-6},{3,7,-8},{3,8,-8},{3,9,-8},{3,10,-10},
		{5,11,-10},{5,12,-12},{5,13,-12},{7,13,-12},{13,15,-12},
	};
	for(unsigned i=0;i<ARRAY_SIZE(thresholds);i++)c->rc_buf_thresh[i]=thresholds[i]>>6;
	for(unsigned i=0;i<ARRAY_SIZE(ranges);i++)c->rc_range_params[i]=(display_dsc_rc_range){
		.range_min_qp=(uint8_t)ranges[i][0],
		.range_max_qp=(uint8_t)ranges[i][1],
		.range_bpg_offset=(uint8_t)ranges[i][2]&0x3fU,
	};
}

static int dsi_downstream_parse_dsc(qcom_dsi*d,int timing_node){
	of_node timing=d->downstream_panel;
	display_dsc_config*c=&d->downstream_dsc;
	uint32_t value;
	timing.node=timing_node;
	if(!dsi_property_present(&timing,"qcom,compression-mode"))return 0;
	*c=(display_dsc_config){
		.dsc_version_major=1,
		.dsc_version_minor=1,
		.line_buf_depth=9,
		.convert_rgb=true,
		.rc_tgt_offset_high=3,
		.rc_tgt_offset_low=3,
		.rc_edge_factor=6,
		.rc_quant_incr_limit0=11,
		.rc_quant_incr_limit1=11,
		.initial_xmit_delay=512,
		.first_line_bpg_offset=12,
		.flatness_min_qp=3,
		.flatness_max_qp=12,
		.initial_offset=6144,
		.rc_model_size=8192,
		.initial_scale_value=32,
		.mux_word_size=48,
		.pic_width=(uint16_t)d->downstream_mode.hdisplay,
		.pic_height=(uint16_t)d->downstream_mode.vdisplay,
	};
	if(of_read_u32(&timing,"qcom,mdss-dsc-slice-width",&value)||value>UINT16_MAX)return EINVAL;
	c->slice_width=(uint16_t)value;
	if(of_read_u32(&timing,"qcom,mdss-dsc-slice-height",&value)||value>UINT16_MAX)return EINVAL;
	c->slice_height=(uint16_t)value;
	if(of_read_u32(&timing,"qcom,mdss-dsc-slice-per-pkt",&value)||!value||value>UINT8_MAX)return EINVAL;
	d->downstream_slices_per_packet=value;
	if(of_read_u32(&timing,"qcom,mdss-dsc-bit-per-component",&value)||value>UINT8_MAX)return EINVAL;
	c->bits_per_component=(uint8_t)value;
	if(of_read_u32(&timing,"qcom,mdss-dsc-bit-per-pixel",&value)||value>0x3fU)return EINVAL;
	c->bits_per_pixel=(uint16_t)value<<4;
	if(!c->slice_width||c->pic_width%c->slice_width)return EINVAL;
	value=c->pic_width/c->slice_width;
	if(!value||value>UINT8_MAX||d->downstream_slices_per_packet>value||value%d->downstream_slices_per_packet)return EINVAL;
	c->slice_count=(uint8_t)value;
	c->block_pred_enable=dsi_property_present(&timing,"qcom,mdss-dsc-block-prediction-enable");
	dsi_downstream_fill_rc_tables(c);
	if(display_dsc_compute_rc_parameters(c))return EINVAL;
	d->downstream_dsc_valid=true;
	d->dsc=c;
	return 0;
}

static int dsi_downstream_parse_topology(qcom_dsi*d){
	of_node*timing=&d->downstream_timing;
	uint32_t index=0;
	uint32_t mixers;
	uint32_t dsc_count;
	uint32_t interfaces;
	int count;
	int controller_count;
	int r;
	count=of_count_u32(timing,"qcom,display-topology");
	if(count==-FDT_ERR_NOTFOUND||count==ENOENT){
		d->downstream_mixers=1;
		d->downstream_dsc_count=d->downstream_dsc_valid?1U:0U;
		d->downstream_interfaces=1;
		return 0;
	}
	if(count<=0||count%3)return EINVAL;
	if(d->downstream_topology_selected){
		r=dsi_downstream_selected_topology(&index);
		if(r&&r!=ENOENT)return r;
	}
	if(!d->downstream_topology_selected||r==ENOENT)
		(void)of_read_u32(timing,"qcom,default-topology-index",&index);
	if(index>=(unsigned)count/3U)return ERANGE;
	if(
		of_read_u32_index(timing,"qcom,display-topology",(int)(index*3U),&mixers)||
		of_read_u32_index(timing,"qcom,display-topology",(int)(index*3U+1U),&dsc_count)||
		of_read_u32_index(timing,"qcom,display-topology",(int)(index*3U+2U),&interfaces)
	)return EINVAL;
	if((mixers!=1U&&mixers!=2U)||dsc_count>mixers||(interfaces!=1U&&interfaces!=2U))return ENOTSUP;
	if(dsc_count&&dsc_count!=mixers)return ENOTSUP;
	if((dsc_count!=0U)!=d->downstream_dsc_valid)return EINVAL;
	controller_count=of_count_u32(&d->downstream_display,"qcom,dsi-ctrl");
	if(controller_count<1||interfaces>(unsigned)controller_count)return EINVAL;
	d->downstream_mixers=mixers;
	d->downstream_dsc_count=dsc_count;
	d->downstream_interfaces=interfaces;
	d->downstream_topology_index=index;
	return 0;
}

static int dsi_downstream_parse_command_config(qcom_dsi*d){
	uint32_t value;
	d->downstream_wr_mem_start=0x2cU;
	d->downstream_wr_mem_continue=0x3cU;
	d->downstream_insert_dcs_command=true;
	if(!of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-wr-mem-start",&value)){
		if(value>UINT8_MAX)return ERANGE;
		d->downstream_wr_mem_start=(uint8_t)value;
	}
	if(!of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-wr-mem-continue",&value)){
		if(value>UINT8_MAX)return ERANGE;
		d->downstream_wr_mem_continue=(uint8_t)value;
	}
	if(!of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-te-dcs-command",&value)){
		if(value>1U)return EINVAL;
		d->downstream_insert_dcs_command=value!=0;
	}
	return 0;
}

int dsi_downstream_resolve(qcom_dsi*d){
	char*panel_type;
	uint32_t cell=0,channel=0,bpp=24;
	int timing_node,r;
	if(unlikely(!d||!d->dev))return EINVAL;
	if((r=dsi_downstream_find_display(d))!=0)return r;
	d->downstream=true;
	r = dsi_downstream_find_panel(d);
	if (r)
		return r;
	d->downstream_panel_valid=true;
	(void)of_read_u32(&d->dev->of,"cell-index",&cell);
	d->downstream_intf_id=cell+1U;
	(void)of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-virtual-channel-id",&channel);
	d->channel=channel&3U;
	if(of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-bpp",&bpp))bpp=24;
	if(bpp!=24U)return ENOTSUP;
	d->format=MIPI_DSI_FMT_RGB888;
	panel_type=of_read_string(&d->downstream_panel,"qcom,mdss-dsi-panel-type",NULL);
	if(panel_type&&!strcmp(panel_type,"dsi_cmd_mode"))d->mode_flags=0;
	else d->mode_flags=MIPI_DSI_MODE_VIDEO;
	if((r=dsi_downstream_read_timing(d,&timing_node))!=0)return r;
	d->downstream_timing=d->downstream_panel;
	d->downstream_timing.node=timing_node;
	if((r=dsi_downstream_parse_phy_timing(d))!=0)return r;
	if((r=dsi_downstream_parse_trigger(d))!=0)return r;
	if((r=dsi_downstream_parse_dsc(d,timing_node))!=0)return r;
	if((r=dsi_downstream_parse_topology(d))!=0)return r;
	if((r=dsi_downstream_parse_command_config(d))!=0)return r;
	return dsi_downstream_parse_commands(d);
}

phy*dsi_downstream_get_phy(qcom_dsi*d){
	if(unlikely(!d||!d->downstream))return NULL;
	return phy_get_fixed_from_node(
		d->dev,&d->downstream_display,"qcom,dsi-phy",d->downstream_controller_index,0
	);
}

int dsi_downstream_get_modes(qcom_dsi*d,display_timing*modes,size_t capacity){
	if(unlikely(!d||!modes||!capacity||!d->downstream_panel_valid))return EINVAL;
	modes[0]=d->downstream_mode;
	return 1;
}
