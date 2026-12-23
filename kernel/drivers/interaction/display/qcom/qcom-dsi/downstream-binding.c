/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm downstream DSI display-wrapper and panel property compatibility. */

#include"qcom-dsi-host.h"
#include"../panel-dsc.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<value.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/of.h>
#include<kernel/connections/i2c.h>
#include<kernel/soc/phy.h>

static char dsi_display_selection[160];

int dsi_read_optional_u32(of_node*node,const char*name,uint32_t*value){
	uint32_t parsed;
	int r=of_read_u32(node,name,&parsed);
	if(!r)*value=parsed;
	return r==-FDT_ERR_NOTFOUND?0:(r?EINVAL:0);
}

REGISTER_CMDLINE(msm_drm_dsi_display0){
	.key="msm_drm.dsi_display0=",
	.type=cmd_cb_str,
	.target.ptr=dsi_display_selection,
	.val_len=sizeof(dsi_display_selection),
};

static size_t dsi_downstream_selection_length(void){
	const char*separator=strchr(dsi_display_selection,':');
	return separator?(size_t)(separator-dsi_display_selection):strlen(dsi_display_selection);
}

/* Later downstream names the boot panel by its node below qcom,mdp, for the "primary" display. */
int dsi_downstream_boot_panel_for(fdt tree,int display,const char*selection){
	const fdt32_t*mdp;
	const char*label,*name;
	size_t length=selection?strcspn(selection,": "):0;
	int property_length,parent,node;
	if(!length)return -FDT_ERR_NOTFOUND;
	label=fdt_getprop(tree,display,"label",&property_length);
	if(label&&(property_length<=0||label[property_length-1]||strcmp(label,"primary")))return -FDT_ERR_NOTFOUND;
	if(!(mdp=fdt_getprop(tree,display,"qcom,mdp",&property_length))||property_length<(int)sizeof(*mdp))return -FDT_ERR_NOTFOUND;
	if((parent=fdt_node_offset_by_phandle(tree,fdt32_to_cpu(*mdp)))<0)return parent;
	fdt_for_each_subnode(node,tree,parent){
		name=fdt_get_name(tree,node,&property_length);
		if(name&&(size_t)property_length==length&&!memcmp(name,selection,length))return node;
	}
	return -FDT_ERR_NOTFOUND;
}

static int dsi_downstream_boot_panel(fdt tree,int display){
	return dsi_downstream_boot_panel_for(tree,display,dsi_display_selection);
}

static bool dsi_downstream_display_selected(fdt tree,int node){
	const char*label;
	size_t length;
	int property_length;
	if(!dsi_display_selection[0])return false;
	length=dsi_downstream_selection_length();
	label=fdt_getprop(tree,node,"label",&property_length);
	if(label&&property_length>0&&!label[property_length-1]&&strlen(label)==length&&!memcmp(label,dsi_display_selection,length))
		return true;
	return dsi_downstream_boot_panel(tree,node)>=0;
}

static int dsi_downstream_selected_topology(unsigned*index){
	const char*config;
	char*end;
	unsigned long value;
	if(unlikely(!index))return EINVAL;
	/* As downstream, a selection without a config field keeps the panel's default topology. */
	if(!(config=strchr(dsi_display_selection,':'))||!(config=strstr(config,":config")))return ENOENT;
	config+=7;
	if(!*config)return EINVAL;
	errno=0;
	value=strtoul(config,&end,10);
	if(errno||(*end&&*end!=':')||value>UINT_MAX)return ERANGE;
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

static int dsi_downstream_find_panel(of_node *display, of_node *panel)
{
	fdt tree = of_node_get_fdt(display);
	const char *property = "qcom,dsi-panel";
	int length, node;

	if ((node = dsi_downstream_boot_panel(tree, display->node)) >= 0) {
		*panel = *display;
		panel->node = node;
		return 0;
	}
	if (!fdt_get_property(tree, display->node, property, &length)) {
		if (length != -FDT_ERR_NOTFOUND)
			return EINVAL;
		property = "qcom,dsi-default-panel";
		if (!fdt_get_property(tree, display->node, property, &length))
			return length == -FDT_ERR_NOTFOUND ? ENOENT : EINVAL;
		if (length != sizeof(fdt32_t))
			return EINVAL;
	}
	return dsi_downstream_phandle_node(display, property, 0, panel);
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

const char*dsi_downstream_panel_supplies_property(qcom_dsi*d){
	const char*secondary="qcom,panel-sec-supply-entries";
	return d->downstream_secondary&&dsi_property_present(&d->downstream_panel,secondary)?
		secondary:"qcom,panel-supply-entries";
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
		&d->downstream_panel,dsi_downstream_panel_supplies_property(d),0,0,&args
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

static const char*dsi_downstream_ctrl_property(bool secondary){
	return secondary?"qcom,dsi-sec-ctrl-num":"qcom,dsi-ctrl-num";
}

static int dsi_downstream_check_controller(qcom_dsi*d,of_node*panel,bool secondary){
	const char*property=dsi_downstream_ctrl_property(secondary);
	uint32_t cell;
	int count;
	bool found=false;

	if(!dsi_property_present(panel,property))return 0;
	count=of_count_u32(panel,property);
	if(count<1||count>2||of_read_u32(&d->dev->of,"cell-index",&cell))return EINVAL;
	for(int i=0;i<count;i++){
		uint32_t id;
		if(of_read_u32_index(panel,property,i,&id)||id>1)return EINVAL;
		if(id==cell)found=true;
	}
	return found?0:ENODEV;
}

static int dsi_downstream_find_display(qcom_dsi*d){
	of_node fallback={0},secondary_display={0},secondary_panel={0};
	fdt tree=of_node_get_fdt(&d->dev->of);
	unsigned fallback_index=0,secondary_index=0;
	bool wrong_controller=false;
	int parent,node,length,r;
	if(unlikely(!tree))return ENODEV;
	if((parent=fdt_parent_offset(tree,d->dev->of.node))<0)return ENODEV;
	fdt_for_each_subnode(node,tree,parent){
		of_node candidate,panel;
		const char*label;
		unsigned index;
		bool active,secondary;
		if(fdt_node_check_compatible(tree,node,"qcom,dsi-display"))continue;
		if(!dsi_downstream_list_contains(tree,node,"qcom,dsi-ctrl",d->dev->of.node,&index))continue;
		candidate=d->dev->of;
		candidate.node=node;
		candidate.match=NULL;
		if(!of_is_enabled(&candidate))continue;
		if(!fallback.fdt)fallback=candidate,fallback_index=index;
		bool selected=dsi_downstream_display_selected(tree,node);
		active=selected||fdt_getprop(tree,node,"qcom,dsi-display-active",NULL);
		label=fdt_getprop(tree,node,"label",&length);
		secondary=label&&length==sizeof("secondary")&&!memcmp(label,"secondary",sizeof("secondary"));
		if(!active&&!secondary)continue;
		if((r=dsi_downstream_find_panel(&candidate,&panel))!=0){
			if(active)return r;
			continue;
		}
		secondary=secondary&&dsi_property_present(&panel,dsi_downstream_ctrl_property(true));
		if(!active&&!secondary)continue;
		r=dsi_downstream_check_controller(d,&panel,secondary);
		if(r==ENODEV){
			if(active)wrong_controller=true;
			continue;
		}
		if(r){
			if(active)return r;
			continue;
		}
		if(active){
			d->downstream_display=candidate;
			d->downstream_panel=panel;
			d->downstream_controller_index=index;
			d->downstream_active=true;
			d->downstream_secondary=secondary;
			d->downstream_topology_selected=selected;
			return 0;
		}
		if(!secondary_display.fdt)secondary_display=candidate,secondary_panel=panel,secondary_index=index;
	}
	if(secondary_display.fdt){
		d->downstream_display=secondary_display;
		d->downstream_panel=secondary_panel;
		d->downstream_controller_index=secondary_index;
		d->downstream_active=true;
		d->downstream_secondary=true;
		return 0;
	}
	if(wrong_controller)return ENODEV;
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
	int r;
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
	d->downstream_transfer_time_us=0;
	if((r=dsi_read_optional_u32(&(of_node){.fdt=panel->fdt,.node=node},
		"qcom,mdss-mdp-transfer-time-us",&d->downstream_transfer_time_us))!=0)return r;
	d->downstream_refresh_rate=refresh;
	d->downstream_clockrate=0;
	if((r=dsi_read_optional_u32(&(of_node){.fdt=panel->fdt,.node=node},
		"qcom,mdss-dsi-panel-clockrate",&d->downstream_clockrate))!=0)return r;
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

static int dsi_downstream_read_bool(of_node*node,const char*name,bool*value){
	const void*property;
	int length;
	if(unlikely(!node||!name||!value))return EINVAL;
	property=fdt_getprop(of_node_get_fdt(node),node->node,name,&length);
	if(!property){
		*value=false;
		return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	}
	/* Boolean properties are presence-only; a value is a different binding. */
	if(length)return EINVAL;
	*value=true;
	return 0;
}

static int dsi_downstream_parse_link(qcom_dsi*d){
	static const char*const lanes[]={
		"qcom,mdss-dsi-lane-0-state","qcom,mdss-dsi-lane-1-state",
		"qcom,mdss-dsi-lane-2-state","qcom,mdss-dsi-lane-3-state",
	};
	bool state;
	unsigned mask=0;
	int r;
	if(unlikely(!of_is_enabled(&d->downstream_panel)))return ENODEV;
	if((r=dsi_downstream_read_bool(&d->downstream_panel,"qcom,panel-cphy-mode",&d->cphy))!=0)return r;
	for(unsigned i=0;i<ARRAY_SIZE(lanes);i++){
		if((r=dsi_downstream_read_bool(&d->downstream_panel,lanes[i],&state))!=0)return r;
		if(state)mask|=BIT(i);
	}
	if(!mask)mask=d->cphy?7U:15U;
	/* Non-contiguous physical lanes need an explicit lane-swap mapping. */
	if((mask&(mask+1U))||(d->cphy&&mask>7U))return ENOTSUP;
	d->lanes=d->max_data_lanes=(unsigned)__builtin_popcount(mask);
	d->lane_swap=0;
	return 0;
}

static int dsi_downstream_parse_phy_timing(qcom_dsi*d){
	const uint8_t*bytes;
	uint32_t value;
	fdt tree;
	int length;
	int r;
	if(unlikely(!d||!d->downstream_timing.fdt||!(tree=of_node_get_fdt(&d->downstream_timing))))return EINVAL;
	/* Twelve timing bytes; PHY v4 and later append CLK_PRE and CLK_POST. */
	bytes=fdt_getprop(tree,d->downstream_timing.node,"qcom,mdss-dsi-panel-phy-timings",&length);
	if(!bytes&&length!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(bytes){
		if(length!=(int)QCOM_DSI_DPHY_TIMING_COUNT&&length!=(int)QCOM_DSI_DPHY_TIMING_COUNT+2)return EINVAL;
		memcpy(d->phy_timing.dphy_timing,bytes,QCOM_DSI_DPHY_TIMING_COUNT);
		d->phy_timing.dphy_timing_valid=true;
		if(length>(int)QCOM_DSI_DPHY_TIMING_COUNT){
			d->phy_timing.clk_pre=bytes[QCOM_DSI_DPHY_TIMING_COUNT];
			d->phy_timing.clk_post=bytes[QCOM_DSI_DPHY_TIMING_COUNT+1];
			d->phy_timing.clk_pre_valid=d->phy_timing.clk_post_valid=true;
		}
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
	uint32_t te=1;
	int r=0;
	if(unlikely(!d))return EINVAL;
	if((r=dsi_read_optional_u32(&d->downstream_panel,"qcom,mdss-dsi-te-pin-select",&te))!=0)return r;
	if(te>1U)return EINVAL;
	d->downstream_te_external=te!=0;
	r=0;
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

/* Downstream SDE's RGB 4:4:4 rate control, indexed as its sde_dsc_ratio_type. */
typedef struct dsi_downstream_rc{
	uint8_t bpc,bpp;
	uint8_t min_qp[15],max_qp[15];
	int8_t bpg[15];
	uint8_t incr_limit,flatness_min,flatness_max;
	uint16_t initial_offset,initial_xmit_delay;
}dsi_downstream_rc;

#define DSI_RC_BPG_A {2,0,0,-2,-4,-6,-8,-8,-8,-10,-10,-12,-12,-12,-12}
#define DSI_RC_BPG_B {2,0,0,-2,-4,-6,-8,-8,-8,-10,-10,-10,-12,-12,-12}

static const dsi_downstream_rc dsi_downstream_rc_v11[]={
	{8,8,{0,0,1,1,3,3,3,3,3,3,5,5,5,7,13},{4,4,5,6,7,7,7,8,9,10,11,12,13,13,15},DSI_RC_BPG_A,11,3,12,6144,512},
	{10,8,{0,4,5,5,7,7,7,7,7,7,9,9,9,11,17},{4,8,9,10,11,11,11,12,13,14,15,16,17,17,19},DSI_RC_BPG_A,15,7,16,6144,512},
	{10,10,{0,4,5,6,7,7,7,7,7,7,9,9,9,11,15},{7,8,9,10,11,11,11,12,13,13,14,14,15,15,16},DSI_RC_BPG_B,15,7,16,5632,410},
};

/* DSC 1.1 with SCR 1, which downstream also uses for DSC 1.2 RGB. */
static const dsi_downstream_rc dsi_downstream_rc_scr1[]={
	{8,8,{0,0,1,1,3,3,3,3,3,3,5,5,5,9,12},{4,4,5,6,7,7,7,8,9,10,10,11,11,12,13},DSI_RC_BPG_A,11,3,12,6144,512},
	{10,8,{0,4,5,5,7,7,7,7,7,7,9,9,9,13,16},{8,8,9,10,11,11,11,12,13,14,14,15,15,16,17},DSI_RC_BPG_A,15,7,16,6144,512},
	{10,10,{0,4,5,6,7,7,7,7,7,7,9,9,9,11,15},{7,8,9,10,11,11,11,12,13,13,14,14,15,15,16},DSI_RC_BPG_B,15,7,16,5632,410},
};

static int dsi_downstream_fill_rc(display_dsc_config*c,uint32_t scr){
	static const uint8_t thresholds[]={0x0e,0x1c,0x2a,0x38,0x46,0x54,0x62,0x69,0x70,0x77,0x79,0x7b,0x7d,0x7e};
	const dsi_downstream_rc*table=scr||c->dsc_version_minor==2U?dsi_downstream_rc_scr1:dsi_downstream_rc_v11,*rc=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(dsi_downstream_rc_v11);i++)
		if(table[i].bpc==c->bits_per_component&&table[i].bpp==c->bits_per_pixel>>4)rc=&table[i];
	if(!rc)return ENOTSUP;
	for(unsigned i=0;i<ARRAY_SIZE(thresholds);i++)c->rc_buf_thresh[i]=thresholds[i];
	for(unsigned i=0;i<ARRAY_SIZE(rc->bpg);i++)c->rc_range_params[i]=(display_dsc_rc_range){
		.range_min_qp=rc->min_qp[i],
		.range_max_qp=rc->max_qp[i],
		.range_bpg_offset=(uint8_t)rc->bpg[i]&0x3fU,
	};
	c->rc_quant_incr_limit0=c->rc_quant_incr_limit1=rc->incr_limit;
	c->flatness_min_qp=rc->flatness_min;
	c->flatness_max_qp=rc->flatness_max;
	c->initial_offset=rc->initial_offset;
	c->initial_scale_value=8U*c->rc_model_size/(c->rc_model_size-c->initial_offset);
	c->initial_xmit_delay=rc->initial_xmit_delay;
	c->first_line_bpg_offset=scr?15U:12U;
	if(c->dsc_version_minor==2U){
		unsigned height=c->slice_height;
		c->first_line_bpg_offset=height<8U?2U*(height-1U):12U+9U*MIN(34U,height-8U)/100U;
	}
	c->line_buf_depth=c->bits_per_component+1U;
	return 0;
}

static int dsi_downstream_parse_dsc(qcom_dsi*d,int timing_node){
	of_node timing=d->downstream_panel;
	display_dsc_config*c=&d->downstream_dsc;
	qcom_panel_dsc_rc overrides;
	uint32_t value,version=0x11,scr=0,major,minor;
	int r;
	timing.node=timing_node;
	if(!dsi_property_present(&timing,"qcom,compression-mode"))return 0;
	if((r=dsi_read_optional_u32(&timing,"qcom,mdss-dsc-version",&version))!=0)return r;
	if((r=dsi_read_optional_u32(&timing,"qcom,mdss-dsc-scr-version",&scr))!=0)return r;
	major=(version>>4)&0xfU,minor=version&0xfU;
	if((version&~0xffU)||major!=1U||(minor!=1U&&minor!=2U)||scr>1U)return ENOTSUP;
	*c=(display_dsc_config){
		.dsc_version_major=(uint8_t)major,
		.dsc_version_minor=(uint8_t)minor,
		.convert_rgb=true,
		.rc_tgt_offset_high=3,
		.rc_tgt_offset_low=3,
		.rc_edge_factor=6,
		.rc_model_size=8192,
		.mux_word_size=48,
		.pic_width=(uint16_t)d->downstream_mode.hdisplay,
		.pic_height=(uint16_t)d->downstream_mode.vdisplay,
	};
	if(of_read_u32(&timing,"qcom,mdss-dsc-slice-width",&value)||value>UINT16_MAX)return EINVAL;
	c->slice_width=(uint16_t)value;
	if(of_read_u32(&timing,"qcom,mdss-dsc-slice-height",&value)||!value||value>UINT16_MAX)return EINVAL;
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
	if((r=dsi_downstream_fill_rc(c,scr))!=0)return r;
	overrides=qcom_panel_dsc_overrides(of_node_get_fdt(&timing),d->downstream_panel.node);
	if(overrides.first_line_bpg_offset)c->first_line_bpg_offset=overrides.first_line_bpg_offset;
	if(overrides.range_max_qp0)c->rc_range_params[0].range_max_qp=overrides.range_max_qp0;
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

/*
 * Downstream gives each controller's half of a dual-DSI panel; the bonded
 * output, as Linux describes it, is the whole panel.
 */
static int dsi_downstream_join_halves(qcom_dsi*d){
	display_timing*m=&d->downstream_mode;
	uint32_t front=m->hsync_start-m->hdisplay,sync=m->hsync_end-m->hsync_start,back=m->htotal-m->hsync_end;
	if(m->hdisplay>UINT16_MAX/2U||m->clock_khz>UINT32_MAX/2U)return ERANGE;
	m->hdisplay*=2U;
	m->hsync_start=m->hdisplay+front*2U;
	m->hsync_end=m->hsync_start+sync*2U;
	m->htotal=m->hsync_end+back*2U;
	m->clock_khz*=2U;
	d->bonded=true;
	d->bond_master=d->downstream_controller_index==0;
	/*
	 * As downstream dsi_display.c: with two controllers every write goes to
	 * both links (reads stay unicast). broadcast-mode is only the command
	 * mode panels' synchronized trigger, not whether to broadcast.
	 */
	d->sync_dual=true;
	/* No panel device attaches to a downstream host; both halves carry the panel's link format. */
	d->attached=true;
	if(d->downstream_dsc_valid){
		d->downstream_dsc.pic_width=(uint16_t)m->hdisplay;
		if(display_dsc_compute_rc_parameters(&d->downstream_dsc))return EINVAL;
	}
	return 0;
}

static int dsi_downstream_parse_orientation(qcom_dsi*d){
	char*value=of_read_string(&d->downstream_panel,"qcom,mdss-dsi-panel-orientation",NULL);
	d->downstream_flip_h=d->downstream_flip_v=false;
	if(!value)return 0;
	if(!strcmp(value,"180"))d->downstream_flip_h=d->downstream_flip_v=true;
	else if(!strcmp(value,"hflip"))d->downstream_flip_h=true;
	else if(!strcmp(value,"vflip"))d->downstream_flip_v=true;
	else if(strcmp(value,"0")){free(value);return EINVAL;}
	free(value);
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
	d->downstream=true;
	d->downstream_active=false;
	d->downstream_panel_valid=false;
	d->downstream_secondary=false;
	d->downstream_topology_selected=false;
	if((r=dsi_downstream_find_display(d))!=0)return r;
	if(!d->downstream_active)return 0;
	d->downstream_panel_valid=true;
	if((r=display_safe_area_parse(&d->downstream_panel,&d->connector.safe_area))!=0)
		display_safe_area_invalidate(&d->connector.safe_area);
	if(dsi_property_present(&d->downstream_panel,"qcom,dsi-ctrl-num")){
		int count=of_count_u32(&d->downstream_panel,"qcom,dsi-ctrl-num");
		bool found=false;
		if(count<1||count>2||of_read_u32(&d->dev->of,"cell-index",&cell))
			return EINVAL;
		for(int i=0;i<count;i++){
			uint32_t id;
			if(of_read_u32_index(&d->downstream_panel,"qcom,dsi-ctrl-num",i,&id)||id>1)
				return EINVAL;
			if(id==cell)
				found=true;
		}
		if(!found)
			return ENODEV;
	}
	r=dsi_downstream_bias_ready(d);
	if(r)
		return r;
	if((r=dsi_downstream_parse_link(d))!=0)return r;
	(void)of_read_u32(&d->dev->of,"cell-index",&cell);
	d->downstream_intf_id=cell+1U;
	(void)of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-virtual-channel-id",&channel);
	d->channel=channel&3U;
	if(of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-bpp",&bpp))bpp=24;
	if(bpp==24U)d->format=MIPI_DSI_FMT_RGB888;
	else if(bpp==30U)d->format=MIPI_DSI_FMT_RGB101010;
	else return ENOTSUP;
	d->downstream_clk_strength=0;
	d->downstream_deemph_strength=0;
	(void)of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-clk-strength",&d->downstream_clk_strength);
	(void)of_read_u32(&d->downstream_panel,"qcom,mdss-dsi-deemph-eq-strength",&d->downstream_deemph_strength);
	panel_type=of_read_string(&d->downstream_panel,"qcom,mdss-dsi-panel-type",NULL);
	if(panel_type&&!strcmp(panel_type,"dsi_cmd_mode"))d->mode_flags=0;
	else d->mode_flags=MIPI_DSI_MODE_VIDEO;
	free(panel_type);
	if(!dsi_property_present(&d->downstream_panel,"qcom,mdss-dsi-force-clock-lane-hs"))
		d->mode_flags|=MIPI_DSI_CLOCK_NON_CONTINUOUS;
#define DSI_DOWNSTREAM_STEP(_call,_what) do{ \
	if((r=(_call))!=0){ \
		dev_err(d->dev,"downstream panel %s: %s",_what,strerror(r)); \
		return r; \
	} \
}while(0)
	DSI_DOWNSTREAM_STEP(dsi_downstream_read_timing(d,&timing_node),"timing");
	d->downstream_timing=d->downstream_panel;
	d->downstream_timing.node=timing_node;
	DSI_DOWNSTREAM_STEP(dsi_downstream_parse_phy_timing(d),"PHY timing");
	DSI_DOWNSTREAM_STEP(dsi_downstream_parse_trigger(d),"trigger");
	DSI_DOWNSTREAM_STEP(dsi_downstream_parse_dsc(d,timing_node),"DSC");
	DSI_DOWNSTREAM_STEP(dsi_downstream_parse_topology(d),"topology");
	if(d->downstream_interfaces==2U)DSI_DOWNSTREAM_STEP(dsi_downstream_join_halves(d),"dual-DSI mode");
	DSI_DOWNSTREAM_STEP(dsi_downstream_parse_orientation(d),"orientation");
	DSI_DOWNSTREAM_STEP(dsi_downstream_parse_command_config(d),"command config");
	DSI_DOWNSTREAM_STEP(dsi_downstream_parse_commands(d),"commands");
#undef DSI_DOWNSTREAM_STEP
	return 0;
}

/*
 * A downstream panel's AVDD/AVEE can come from an LCD bias chip ("bias") that
 * the panel node does not reference: the vendor display driver powers it by
 * name. Like a supply, it has to be up before the panel's cold start, so the
 * host waits until every enabled bias in the tree has probed.
 */
int dsi_downstream_bias_ready(qcom_dsi*d){
	fdt tree;
	int node;
	int r;
	if(unlikely(!d||!d->dev))return EINVAL;
	tree=of_node_get_fdt(&d->dev->of);
	if(!tree)return 0;
	for(node=fdt_node_offset_by_compatible(tree,-1,"bias");node>=0;node=fdt_node_offset_by_compatible(tree,node,"bias")){
		of_node bias=d->dev->of;
		of_node bus=d->dev->of;
		bias.node=node;
		bias.match=NULL;
		bus.node=fdt_parent_offset(tree,node);
		bus.match=NULL;
		if(bus.node<0||!of_is_enabled(&bias)||!of_is_enabled(&bus))continue;
		r=i2c_client_probe_settled(&bias);
		if(r)return r;
	}
	return 0;
}

bool dsi_downstream_panel_owner(qcom_dsi*d){
	uint32_t first,cell;
	if(!d||!d->downstream||!d->downstream_active)
		return false;
	if(!of_read_u32_index(&d->downstream_panel,
		dsi_downstream_ctrl_property(d->downstream_secondary),0,&first))
		return !of_read_u32(&d->dev->of,"cell-index",&cell)&&first==cell;
	return d->downstream_controller_index==0;
}

/*
 * Downstream states the panel's size in millimetres, yet some vendors write
 * tenths: no DSI panel has pixels half a millimetre wide (under 50 dpi), so
 * a size above half the pixel count is read as tenths.
 */
void dsi_downstream_physical_size(qcom_dsi*d,uint32_t*width_mm,uint32_t*height_mm){
	static const char*const names[]={
		"qcom,mdss-pan-physical-width-dimension","qcom,mdss-pan-physical-height-dimension",NULL
	};
	uint32_t width,height;
	if(!d||!d->downstream_panel_valid||!width_mm||!height_mm)return;
	if(of_read_u32(&d->downstream_panel,names[0],&width)||
	   of_read_u32(&d->downstream_panel,names[1],&height)||!width||!height){
		/* Else a panel-common or described size, millimetres: the tenths rule below is this binding's only. */
		if(!display_panel_common_size(&d->downstream_panel,names,&width,&height))
			*width_mm=width,*height_mm=height;
		return;
	}
	if(width*2U>d->downstream_mode.hdisplay||height*2U>d->downstream_mode.vdisplay)width=(width+5U)/10U,height=(height+5U)/10U;
	*width_mm=width,*height_mm=height;
}

/* The other controller its display lists for a dual-DSI panel. */
int dsi_downstream_peer_node(qcom_dsi*d,of_node*out){
	if(unlikely(!d||!out||!d->downstream_active||d->downstream_controller_index>1U))return EINVAL;
	return dsi_downstream_phandle_node(&d->downstream_display,"qcom,dsi-ctrl",1U-d->downstream_controller_index,out);
}

phy*dsi_downstream_get_phy(qcom_dsi*d){
	uint32_t index;
	int r;
	if(unlikely(!d||!d->downstream))return NULL;
	index=d->downstream_controller_index;
	if(d->downstream_secondary){
		r=dsi_read_optional_u32(&d->downstream_panel,"qcom,dsi-sec-phy-num",&index);
		if(r)EPRET(r);
		if(index>1U)EPRET(EINVAL);
	}
	return phy_get_fixed_from_node(d->dev,&d->downstream_display,"qcom,dsi-phy",index,0);
}

int dsi_downstream_get_modes(qcom_dsi*d,display_timing*modes,size_t capacity){
	if(unlikely(!d||!modes||!capacity||!d->downstream_panel_valid))return EINVAL;
	modes[0]=d->downstream_mode;
	return 1;
}
