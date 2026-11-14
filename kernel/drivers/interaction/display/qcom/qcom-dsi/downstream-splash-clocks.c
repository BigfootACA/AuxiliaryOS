/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-host.h"
#include<kernel/core/of.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/soc/clock.h>

static of_phandle_args*splash_specs;
static unsigned splash_count;
static fdt*splash_framebuffer;

static int splash_clock_count(of_node*node){
	return node&&node->fdt==splash_framebuffer?(int)splash_count:-ENOENT;
}

static int splash_clock_resolve(of_node*node,const char*name,unsigned index,of_phandle_args*args){
	if(splash_clock_count(node)<0||name||index>=splash_count)
		return ENOENT;
	*args=splash_specs[index];
	return 0;
}

static struct clk_firmware_binding splash_binding={
	.count=splash_clock_count,.resolve=splash_clock_resolve,
};

static int splash_clock_node(of_node*nodes,unsigned*count,of_node*parent,int offset){
	if(offset<0)
		return EINVAL;
	for(unsigned i=0;i<*count;i++)
		if(nodes[i].node==offset)
			return 0;
	if(*count>=6)
		return E2BIG;
	nodes[(*count)++]=(of_node){.fdt=parent->fdt,.node=offset};
	return 0;
}

int dsi_splash_clock_specs(of_node*panel,const char*cmdline,of_phandle_args**specs,unsigned*count){
	of_node nodes[6];
	fdt tree=panel?of_node_get_fdt(panel):NULL;
	const char*selection=cmdline?strstr(cmdline,"msm_drm.dsi_display0="):NULL;
	unsigned node_count=0,total=0,index=0;
	int selected=-1,r;
	if(!tree||!specs||!count)
		return EINVAL;
	*specs=NULL;
	*count=0;
	if(selection)
		selection+=strlen("msm_drm.dsi_display0=");
	for(int node=of_node_offset_by_compatible(tree,-1,"qcom,dsi-display");node>=0;
	    node=of_node_offset_by_compatible(tree,node,"qcom,dsi-display")){
		of_node display={.fdt=panel->fdt,.node=node};
		of_phandle_args args;
		bool matches=dsi_downstream_boot_panel_for(tree,node,selection)==panel->node;
		if(!of_is_enabled(&display))
			continue;
		if(!matches&&!of_parse_phandle_with_fixed_args(&display,"qcom,dsi-panel",0,0,&args))
			matches=args.node.node==panel->node;
		if(!matches&&!of_parse_phandle_with_fixed_args(&display,"qcom,dsi-default-panel",0,0,&args))
			matches=args.node.node==panel->node;
		if(!matches)
			continue;
		if(selected>=0)
			return EEXIST;
		selected=node;
		r=splash_clock_node(nodes,&node_count,panel,node);
		if(r)
			return r;
		if(!of_parse_phandle_with_fixed_args(&display,"qcom,mdp",0,0,&args)){
			r=splash_clock_node(nodes,&node_count,panel,args.node.node);
			if(r)
				return r;
		}
		int controllers=of_count_u32(&display,"qcom,dsi-ctrl");
		if(controllers<1||controllers>2)
			return EINVAL;
		for(int i=0;i<controllers;i++){
			uint32_t cell,id;
			bool used=true;
			r=of_parse_phandle_with_fixed_args(&display,"qcom,dsi-ctrl",0,i,&args);
			if(r)
				return r;
			if(of_read_u32(&args.node,"cell-index",&cell))
				return EINVAL;
			if(dsi_property_present(panel,"qcom,dsi-ctrl-num")){
				int links=of_count_u32(panel,"qcom,dsi-ctrl-num");
				if(links<1||links>2)
					return EINVAL;
				used=false;
				for(int j=0;j<links;j++){
					if(of_read_u32_index(panel,"qcom,dsi-ctrl-num",j,&id))
						return EINVAL;
					if(id==cell)
						used=true;
				}
			}
			if(!used)
				continue;
			r=splash_clock_node(nodes,&node_count,panel,args.node.node);
			if(r)
				return r;
			if(!of_parse_phandle_with_fixed_args(&display,"qcom,dsi-phy",0,i,&args)){
				r=splash_clock_node(nodes,&node_count,panel,args.node.node);
				if(r)
					return r;
			}
		}
	}
	if(selected<0)
		return ENOENT;
	for(unsigned i=0;i<node_count;i++){
		int n=of_count_phandle_with_args(&nodes[i],"clocks","#clock-cells");
		if(n==-ENOENT)
			continue;
		if(n<0)
			return -n;
		if((unsigned)n>256-total)
			return E2BIG;
		total+=(unsigned)n;
	}
	if(!total)
		return 0;
	*specs=zalloc(total*sizeof(**specs));
	if(!*specs)
		return ENOMEM;
	for(unsigned i=0;i<node_count;i++){
		int n=of_count_phandle_with_args(&nodes[i],"clocks","#clock-cells");
		for(int j=0;j<n;j++){
			r=of_parse_phandle_with_args(&nodes[i],"clocks","#clock-cells",j,&(*specs)[index++]);
			if(r){
				free(*specs);
				*specs=NULL;
				return r;
			}
		}
	}
	*count=total;
	return 0;
}

int dsi_splash_clock_init(of_node*panel,const char*cmdline,fdt*framebuffer){
	int r;
	if(splash_framebuffer)
		return EALREADY;
	r=dsi_splash_clock_specs(panel,cmdline,&splash_specs,&splash_count);
	if(r)
		return r;
	splash_framebuffer=framebuffer;
	r=clk_firmware_binding_register(&splash_binding);
	if(r){
		splash_framebuffer=NULL;
		free(splash_specs);
		splash_specs=NULL;
		splash_count=0;
	}
	return r;
}
