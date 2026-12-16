// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clocks, power domains (OPP domains included), resets and interconnect
 * paths, all by the names the SoC table lists (design §3, §11). Upstream
 * bindings use those names. The downstream qcom,msm-vidc binding (SDM845
 * vendor trees) names its clocks differently, powers the cores through GDSC
 * supplies and votes msm-bus master/slave ids; the map below translates.
 * The rates come from the node's OPP table with one level per OPP domain.
 */
#define TAG "qcom-vcodec"
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/soc/interconnect.h>
#include<kernel/soc/qcom/icc-rpmh.h>
#include<kernel/power/power_domain.h>
#include<kernel/power/regulator.h>
#include"vcodec-internal.h"

typedef struct vcodec_name_map{
	const char*table,*tree;
}vcodec_name_map;

/* qcom,msm-vidc clock-names, venus-supply style supplies and bus sub-node labels. */
static const vcodec_name_map downstream_clocks[]={
	{"core","core_clk"},
	{"iface","iface_clk"},
	{"bus","bus_clk"},
	{"vcodec0_core","core0_clk"},
	{"vcodec0_bus","core0_bus_clk"},
	{"vcodec1_core","core1_clk"},
	{"vcodec1_bus","core1_bus_clk"},
};
static const vcodec_name_map downstream_supplies[]={
	{"venus","venus"},
	{"vcodec0","venus-core0"},
	{"vcodec1","venus-core1"},
};
static const vcodec_name_map downstream_buses[]={
	{"video-mem","venus-ddr"},
	{"cpu-cfg","cnoc"},
};

static const char*map_name(const vcodec_name_map*map,size_t count,const char*name){
	for(size_t i=0;i<count;i++)if(!strcmp(map[i].table,name))return map[i].tree;
	return NULL;
}

static int count_list(const char*const*list,unsigned max,unsigned*out){
	unsigned n=0;
	while(list&&list[n])if(++n>max)return E2BIG;
	*out=n;
	return 0;
}

static bool listed(const void*tree,int node,const char*property,const char*name){
	return name&&fdt_stringlist_search(tree,node,property,name)>=0;
}

static bool has_supply(const void*tree,int node,const char*supply){
	char property[64];
	int length=snprintf(property,sizeof(property),"%s-supply",supply);
	return length>0&&(size_t)length<sizeof(property)&&fdt_getprop(tree,node,property,NULL);
}

/* The qcom,msm-vidc,bus child with this label: its msm-bus master and slave ids. */
static int downstream_bus(const void*tree,int node,const char*label,uint32_t*master,uint32_t*slave){
	int child,length;
	fdt_for_each_subnode(child,tree,node){
		const char*value=fdt_getprop(tree,child,"label",&length);
		const fdt32_t*m,*s;
		if(fdt_node_check_compatible(tree,child,"qcom,msm-vidc,bus")||!value||strcmp(value,label))continue;
		m=fdt_getprop(tree,child,"qcom,bus-master",&length);
		if(!m||length!=sizeof(*m))return EINVAL;
		s=fdt_getprop(tree,child,"qcom,bus-slave",&length);
		if(!s||length!=sizeof(*s))return EINVAL;
		*master=fdt32_to_cpu(*m),*slave=fdt32_to_cpu(*s);
		return 0;
	}
	return ENOENT;
}

static int names_list(
	const void*tree,int node,const char*property,const char*const*list,unsigned max,
	const char**out,unsigned*count,const char**missing
){
	int r=count_list(list,max,count);
	if(r)return r;
	for(unsigned i=0;i<*count;i++){
		if(!listed(tree,node,property,list[i])){
			*missing=list[i];
			return ENOENT;
		}
		out[i]=list[i];
	}
	return 0;
}

int vcodec_resources_names(const void*tree,int node,const vcodec_soc*soc,vcodec_res_names*out,const char**missing){
	const char*unused;
	vcodec_res_names n;
	int r;
	if(!missing)missing=&unused;
	*missing=NULL;
	if(!tree||node<0||!soc||!out)return EINVAL;
	memzero(&n,sizeof(n));
	n.downstream=!fdt_node_check_compatible(tree,node,"qcom,msm-vidc");
	if((r=count_list(soc->clocks,VCODEC_MAX_CLOCKS,&n.nclocks)))return r;
	for(unsigned i=0;i<n.nclocks;i++){
		const char*name=soc->clocks[i];
		if(n.downstream)name=map_name(downstream_clocks,ARRAY_SIZE(downstream_clocks),name);
		if(!listed(tree,node,"clock-names",name)){
			*missing=soc->clocks[i];
			return ENOENT;
		}
		n.clock[i]=name;
	}
	if((r=count_list(soc->power_domains,VCODEC_MAX_DOMAINS,&n.ndomains)))return r;
	for(unsigned i=0;i<n.ndomains;i++){
		const char*name=soc->power_domains[i];
		bool present;
		if(n.downstream){
			name=map_name(downstream_supplies,ARRAY_SIZE(downstream_supplies),name);
			present=name&&has_supply(tree,node,name);
		}else present=listed(tree,node,"power-domain-names",name);
		if(!present){
			*missing=soc->power_domains[i];
			return ENOENT;
		}
		n.domain[i]=name;
	}
	/* A vendor tree votes the rail through its clock driver: no OPP domains. */
	if(!n.downstream){
		r=names_list(tree,node,"power-domain-names",soc->opp_domains,VCODEC_MAX_DOMAINS,n.opp,&n.nopp,missing);
		if(r)return r;
	}
	r=names_list(tree,node,"reset-names",soc->resets,VCODEC_MAX_RESETS,n.reset,&n.nresets,missing);
	if(r)return r;
	r=names_list(
		tree,node,"reset-names",soc->controller_resets,VCODEC_MAX_RESETS,
		n.controller_reset,&n.ncontroller_resets,missing
	);
	if(r)return r;
	for(n.nicc=0;soc->icc&&soc->icc[n.nicc].name;n.nicc++){
		const char*name=soc->icc[n.nicc].name;
		if(n.nicc>=VCODEC_MAX_ICC)return E2BIG;
		n.icc[n.nicc].name=name;
		if(!n.downstream){
			if(listed(tree,node,"interconnect-names",name))continue;
			*missing=name;
			return ENOENT;
		}
		const char*label=map_name(downstream_buses,ARRAY_SIZE(downstream_buses),name);
		r=ENOENT;
		if(label)r=downstream_bus(tree,node,label,&n.icc[n.nicc].master,&n.icc[n.nicc].slave);
		if(r){
			*missing=name;
			return r;
		}
	}
	*out=n;
	return 0;
}

static int index_of(const char*const*list,const char*name){
	for(int i=0;list&&list[i];i++)if(!strcmp(list[i],name))return i;
	return -1;
}

int vcodec_res_clock(vcodec_core*core,const char*name,bool on){
	int i,r;
	if(!core||!name)return EINVAL;
	if(core->io&&core->io->resource)return core->io->resource(core->io->context,VCODEC_RES_CLOCK,name,on);
	if(!core->res||(i=index_of(core->soc->clocks,name))<0||!core->res->clock[i])return ENOENT;
	if(core->res->clock_on[i]==on)return 0;
	if(on&&(r=clk_prepare_enable(core->res->clock[i]))){
		dev_warn(core->dev,"clock %s: %s",core->res->names.clock[i],strerror(r));
		return r;
	}
	if(!on)clk_disable_unprepare(core->res->clock[i]);
	core->res->clock_on[i]=on;
	return 0;
}

int vcodec_res_domain(vcodec_core*core,const char*name,bool on){
	vcodec_resources*res=core?core->res:NULL;
	int i,r;
	if(!core||!name)return EINVAL;
	if(core->io&&core->io->resource)return core->io->resource(core->io->context,VCODEC_RES_DOMAIN,name,on);
	if(!res||(i=index_of(core->soc->power_domains,name))<0)return ENOENT;
	if(res->domain_on[i]==on)return 0;
	if(res->names.downstream){
		if(!res->supply[i])return ENOENT;
		if(on)r=regulator_enable(res->supply[i]);
		else r=regulator_disable(res->supply[i]);
	}else{
		if(!res->domain[i])return ENOENT;
		if(on)r=power_domain_power_on(res->domain[i]);
		else r=power_domain_power_off(res->domain[i]);
	}
	if(r){
		dev_warn(core->dev,"power domain %s %s: %s",res->names.domain[i],on?"on":"off",strerror(r));
		return r;
	}
	res->domain_on[i]=on;
	return 0;
}

static int resets(vcodec_core*core,vcodec_res_kind kind,const char*const*names,reset_control*const*controls,bool assert){
	int first=0;
	for(unsigned i=0;names&&names[i];i++){
		int r;
		if(core->io&&core->io->resource)r=core->io->resource(core->io->context,kind,names[i],assert);
		else if(!controls[i])r=ENOENT;
		else if(assert)r=reset_control_assert(controls[i]);
		else r=reset_control_deassert(controls[i]);
		if(r&&!first)first=r;
	}
	return first;
}

int vcodec_res_resets(vcodec_core*core,bool assert){
	if(!core)return EINVAL;
	if(!core->io&&!core->res)return ENOENT;
	return resets(core,VCODEC_RES_RESET,core->soc->resets,core->res?core->res->reset:NULL,assert);
}

int vcodec_res_controller_resets(vcodec_core*core,bool assert){
	if(!core)return EINVAL;
	if(!core->io&&!core->res)return ENOENT;
	return resets(core,VCODEC_RES_CONTROLLER_RESET,core->soc->controller_resets,core->res?core->res->controller_reset:NULL,assert);
}

void vcodec_resources_put(vcodec_core*core){
	vcodec_resources*res=core?core->res:NULL;
	if(!res)return;
	for(unsigned i=0;i<res->names.nclocks;i++)if(res->clock[i]){
		if(res->clock_on[i])clk_disable_unprepare(res->clock[i]);
		clk_put(res->clock[i]);
	}
	for(unsigned i=0;i<res->names.ndomains;i++){
		if(res->supply[i]){
			if(res->domain_on[i])(void)regulator_disable(res->supply[i]);
			regulator_put(res->supply[i]);
		}
		if(res->domain[i])power_domain_put(res->domain[i]);
	}
	for(unsigned i=0;i<res->names.nopp;i++)if(res->opp_domain[i])power_domain_put(res->opp_domain[i]);
	for(unsigned i=0;i<res->names.nresets;i++)if(res->reset[i])reset_control_put(res->reset[i]);
	for(unsigned i=0;i<res->names.ncontroller_resets;i++)if(res->controller_reset[i])reset_control_put(res->controller_reset[i]);
	for(unsigned i=0;i<res->names.nicc;i++)if(res->icc[i])icc_put(res->icc[i]);
	free(res);
	core->res=NULL;
}

static bool node_enabled(const void*tree,int node){
	int length;
	const char*status=fdt_getprop(tree,node,"status",&length);
	return !status||!strcmp(status,"okay")||!strcmp(status,"ok");
}

static int read_hz(const void*tree,int node,uint64_t*hz){
	int length;
	const fdt32_t*value=fdt_getprop(tree,node,"opp-hz",&length);
	if(!value)return EINVAL;
	if(length==(int)sizeof(uint64_t))*hz=((uint64_t)fdt32_to_cpu(value[0])<<32)|fdt32_to_cpu(value[1]);
	else if(length==(int)sizeof(uint32_t))*hz=fdt32_to_cpu(value[0]);
	else return EINVAL;
	return *hz?0:EINVAL;
}

static int read_level(const void*tree,uint32_t phandle,uint32_t*level){
	int node=fdt_node_offset_by_phandle(tree,phandle),length;
	const fdt32_t*value;
	if(node<0)return EINVAL;
	value=fdt_getprop(tree,node,"opp-level",&length);
	if(!value||length!=(int)sizeof(*value))return EINVAL;
	*level=fdt32_to_cpu(*value);
	return 0;
}

static int insert(vcodec_opp_table*table,const vcodec_opp*opp){
	unsigned at=table->count;
	if(table->count>=VCODEC_MAX_OPPS)return E2BIG;
	while(at&&table->opp[at-1].hz>opp->hz){
		table->opp[at]=table->opp[at-1];
		at--;
	}
	table->opp[at]=*opp;
	table->count++;
	return 0;
}

/*
 * Rates come from the node's operating-points-v2 table, whose required-opps
 * list one level per OPP domain in the table's order; a vendor tree lists
 * qcom,allowed-clock-rates instead; otherwise the SoC table's fallback, but
 * only where no OPP domain is named: a rate without its rail level is not
 * set at all, and the clocks keep the rate they booted with.
 */
int vcodec_opp_parse(const void*tree,int node,const vcodec_soc*soc,const vcodec_res_names*names,vcodec_opp_table*out){
	const fdt32_t*value;
	int length,table,child,r;
	if(!tree||node<0||!out)return EINVAL;
	memzero(out,sizeof(*out));
	if((value=fdt_getprop(tree,node,"operating-points-v2",&length))){
		if(length!=(int)sizeof(*value))return EINVAL;
		if((table=fdt_node_offset_by_phandle(tree,fdt32_to_cpu(*value)))<0)return EINVAL;
		out->levels=names?names->nopp:0;
		fdt_for_each_subnode(child,tree,table){
			vcodec_opp opp={0};
			const fdt32_t*required;
			if(!node_enabled(tree,child))continue;
			if((r=read_hz(tree,child,&opp.hz)))return r;
			required=fdt_getprop(tree,child,"required-opps",&length);
			if(out->levels){
				if(!required||length!=(int)(out->levels*sizeof(*required)))return EINVAL;
				for(unsigned i=0;i<out->levels;i++)
					if((r=read_level(tree,fdt32_to_cpu(required[i]),&opp.level[i])))return r;
			}
			if((r=insert(out,&opp)))return r;
		}
		return out->count?0:EINVAL;
	}
	if(names&&names->downstream&&(value=fdt_getprop(tree,node,"qcom,allowed-clock-rates",&length))){
		if(length<=0||length%(int)sizeof(*value))return EINVAL;
		for(int i=0;i<length/(int)sizeof(*value);i++){
			vcodec_opp opp={.hz=fdt32_to_cpu(value[i])};
			if(opp.hz&&(r=insert(out,&opp)))return r;
		}
		return 0;
	}
	if(names&&names->nopp)return 0;
	for(const vcodec_freq*f=soc?soc->freq:NULL;f&&f->hz;f++){
		vcodec_opp opp={.hz=f->hz};
		if((r=insert(out,&opp)))return r;
	}
	return 0;
}

/* errno of a failed get, so a missing provider defers the probe. */
static int got(const void*handle){
	return handle?0:(errno?:ENODEV);
}

int vcodec_resources_get(vcodec_core*core){
	const char*missing=NULL,*what="names";
	vcodec_resources*res;
	fdt tree;
	int r;
	if(!core||!core->dev||!core->soc)return EINVAL;
	if(core->res)return 0;
	if(!(tree=of_node_get_fdt(&core->dev->of)))return EINVAL;
	if(!(res=zalloc(sizeof(*res))))return ENOMEM;
	core->res=res;
	if((r=vcodec_resources_names(tree,core->dev->of.node,core->soc,&res->names,&missing)))goto fail;
	what="clock";
	for(unsigned i=0;i<res->names.nclocks;i++){
		missing=res->names.clock[i];
		errno=0;
		if((r=got(res->clock[i]=clk_get(core->dev,missing))))goto fail;
	}
	what="power domain";
	for(unsigned i=0;i<res->names.ndomains;i++){
		missing=res->names.domain[i];
		errno=0;
		if(res->names.downstream)r=got(res->supply[i]=regulator_get(core->dev,missing));
		else r=got(res->domain[i]=power_domain_get(core->dev,missing));
		if(r)goto fail;
	}
	for(unsigned i=0;i<res->names.nopp;i++){
		missing=res->names.opp[i];
		errno=0;
		if((r=got(res->opp_domain[i]=power_domain_get(core->dev,missing))))goto fail;
	}
	what="reset";
	for(unsigned i=0;i<res->names.nresets;i++){
		missing=res->names.reset[i];
		errno=0;
		if((r=got(res->reset[i]=reset_control_get(core->dev,missing))))goto fail;
	}
	for(unsigned i=0;i<res->names.ncontroller_resets;i++){
		missing=res->names.controller_reset[i];
		errno=0;
		if((r=got(res->controller_reset[i]=reset_control_get(core->dev,missing))))goto fail;
	}
	what="interconnect";
	for(unsigned i=0;i<res->names.nicc;i++){
		missing=res->names.icc[i].name;
		errno=0;
		if(res->names.downstream)res->icc[i]=qcom_icc_get_legacy(core->dev,res->names.icc[i].master,res->names.icc[i].slave,missing);
		else res->icc[i]=icc_get(core->dev,missing);
		if((r=got(res->icc[i])))goto fail;
	}
	what="OPP table";
	missing=NULL;
	if((r=vcodec_opp_parse(tree,core->dev->of.node,core->soc,&res->names,&res->opps)))goto fail;
	return 0;
fail:
	if(r!=EPROBE_DEFER)dev_warn(core->dev,"%s %s: %s",what,missing?:"",strerror(r));
	vcodec_resources_put(core);
	return r;
}

/* DMA from a vendor tree's node goes through its non-secure context bank. */
int vcodec_iommu_sources(device*dev,of_node*nodes,unsigned capacity,unsigned*count){
	fdt tree;
	int child,length;
	if(!dev||!nodes||!capacity||!count)return EINVAL;
	*count=1;
	nodes[0]=dev->of;
	if(of_read_bool(&dev->of,"iommus")||!(tree=of_node_get_fdt(&dev->of)))return 0;
	fdt_for_each_subnode(child,tree,dev->of.node){
		const char*label=fdt_getprop(tree,child,"label",&length);
		if(fdt_node_check_compatible(tree,child,"qcom,msm-vidc,context-bank")||!label||strcmp(label,"venus_ns"))continue;
		nodes[0]=(of_node){.fdt=dev->of.fdt,.node=child};
		return 0;
	}
	return 0;
}
