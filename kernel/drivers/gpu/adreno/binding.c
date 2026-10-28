/* SPDX-License-Identifier: GPL-2.0-only */
#include"binding.h"
#include"exec.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>

static int unique(of_node*from,const char*compatible,of_node*out){
	fdt tree=of_node_get_fdt(from);
	int found=-1;
	for(int node=fdt_node_offset_by_compatible(tree,-1,compatible);node>=0;
		node=fdt_node_offset_by_compatible(tree,node,compatible)){
		if(!fdt_is_enabled(tree,node))continue;
		if(found>=0)return EINVAL;
		found=node;
	}
	if(found<0)return ENOENT;
	*out=(of_node){.fdt=from->fdt,.node=found};
	return 0;
}

static int region(of_node*node,const char*name,adreno_dt_region*out){
	fdt tree=of_node_get_fdt(node);
	int index=fdt_stringlist_search(tree,node->node,"reg-names",name),error;
	if(index<0)return ENOENT;
	error=of_address_to_resource(node,index,&out->address,&out->size);
	if(error)return error;
	return out->size&&out->address<=UINT64_MAX-out->size?0:EINVAL;
}

int adreno_dt_parse(of_node*node,adreno_dt_binding*out){
	adreno_dt_binding binding={0};
	of_phandle_args args;
	uint32_t chipid;
	int error;
	if(!node||!out||!of_node_get_fdt(node))return EINVAL;
	binding.downstream=of_is_compatible(node,"qcom,kgsl-3d0")||
		of_is_compatible(node,"qcom,adreno-gpu-gen8-0-1");
	if(binding.downstream){
		if(of_read_u32(node,"qcom,chipid",&chipid))return ENODEV;
	}else if(of_is_compatible(node,"qcom,adreno-44050001"))chipid=0x44050001U;
	else if(of_is_compatible(node,"qcom,adreno-630.1"))chipid=0x06030001U;
	else if(of_is_compatible(node,"qcom,adreno-630.2"))chipid=0x06030002U;
	else return ENODEV;
	if(!(binding.info=adreno_info_lookup(chipid))||!binding.info->backend)return ENODEV;
	const adreno_binding_info*layout=binding.info->binding;
	if(!layout)return ENODEV;
	if(of_read_bool(node,"qcom,gmu")){
		if((error=of_parse_phandle_with_fixed_args(node,"qcom,gmu",0,0,&args)))return error;
		binding.gmu=args.node;
	}else{
		if(!binding.downstream)return ENOENT;
		if((error=unique(node,layout->downstream_gmu,&binding.gmu)))return error;
	}
	if(!of_is_enabled(&binding.gmu)||
		(!of_is_compatible(&binding.gmu,layout->downstream_gmu)&&
		!of_is_compatible(&binding.gmu,layout->gmu)))return ENODEV;
	if((error=region(node,"kgsl_3d0_reg_memory",&binding.gpu_regs))||
		(error=region(&binding.gmu,"gmu",&binding.gmu_regs)))return error;
	if(binding.gpu_regs.size<layout->gpu_size||binding.gmu_regs.size<layout->gmu_size)return ERANGE;
	if(binding.downstream&&layout->downstream_rscc){
		if((error=region(node,"rscc",&binding.rscc)))return error;
	}else{
		binding.rscc=(adreno_dt_region){binding.gmu_regs.address+layout->rscc_offset,0x1000U};
	}
	if(layout->pdc&&((error=region(&binding.gmu,"gmu_pdc",&binding.pdc))||
		(error=region(&binding.gmu,"gmu_pdc_seq",&binding.pdc_seq))))return error;
	if(binding.rscc.size<0x1000U||binding.rscc.address<binding.gpu_regs.address||
		binding.rscc.address-binding.gpu_regs.address>UINT32_MAX||
		binding.gmu_regs.address<binding.gpu_regs.address||
		binding.gmu_regs.address-binding.gpu_regs.address>UINT32_MAX)return ERANGE;
	*out=binding;
	return 0;
}

int adreno_dt_iommu_sources(device*dev,of_node*nodes,unsigned capacity,unsigned*count){
	static const char*const names[]={"gfx3d_user","gfx3d_lpac"};
	of_node holder;
	fdt tree;
	int error;
	if(!dev||!nodes||!count||capacity<ARRAY_SIZE(names))return EINVAL;
	*count=0;
	if(of_read_bool(&dev->of,"iommus")){
		nodes[0]=dev->of,*count=1;
		return 0;
	}
	if(!of_is_compatible(&dev->of,"qcom,kgsl-3d0")&&
		!of_is_compatible(&dev->of,"qcom,adreno-gpu-gen8-0-1"))return ENOENT;
	if((error=unique(&dev->of,"qcom,kgsl-smmu-v2",&holder)))return error;
	tree=of_node_get_fdt(&holder);
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		int offset=fdt_subnode_offset(tree,holder.node,names[i]);
		of_node node={.fdt=holder.fdt,.node=offset};
		if(offset<0){if(i==0)return ENOENT;continue;}
		if(!of_is_enabled(&node)||!of_is_compatible(&node,"qcom,smmu-kgsl-cb")||
			!of_read_bool(&node,"iommus"))return EINVAL;
		nodes[(*count)++]=node;
	}
	return 0;
}

int adreno_dt_gmu_check(of_node*node){
	of_node gpu;
	adreno_dt_binding binding;
	int error;
	error=unique(node,"qcom,adreno-gpu-gen8-0-1",&gpu);
	if(error==ENOENT)error=unique(node,"qcom,kgsl-3d0",&gpu);
	if(error)return error;
	if((error=adreno_dt_parse(&gpu,&binding)))return error;
	return binding.gmu.node==node->node?0:ENODEV;
}

static int power_bin(of_node*gpu,uint32_t speed,uint32_t soc,of_node*out){
	fdt tree=of_node_get_fdt(gpu);
	int parent=fdt_subnode_offset(tree,gpu->node,"qcom,gpu-pwrlevel-bins"),child;
	if(parent<0){
		child=fdt_subnode_offset(tree,gpu->node,"qcom,gpu-pwrlevels");
		if(child<0)return ENOENT;
		*out=(of_node){.fdt=gpu->fdt,.node=child};
		return 0;
	}
	fdt_for_each_subnode(child,tree,parent){
		of_node bin={.fdt=gpu->fdt,.node=child};
		uint32_t value,bin_speed=0;
		bool match=false;
		if(!of_is_enabled(&bin))continue;
		if(of_read_bool(&bin,"qcom,speed-bin")){
			if(of_read_u32(&bin,"qcom,speed-bin",&bin_speed))return EINVAL;
			match=bin_speed==speed;
		}
		if(of_read_bool(&bin,"qcom,sku-codes")){
			int count=of_count_u32(&bin,"qcom,sku-codes");
			if(count<=0)return EINVAL;
			if(bin_speed&&!match)continue;
			match=false;
			for(int i=0;i<count;i++){
				if(of_read_u32_index(&bin,"qcom,sku-codes",i,&value))return EINVAL;
				if(!value||value==soc)match=true;
			}
		}
		if(match){*out=bin;return 0;}
	}
	return ENODEV;
}

int adreno_dt_levels(of_node*node,bool gx,uint32_t speed_bin,uint32_t soc_code,
	adreno_dt_level*levels,unsigned capacity,unsigned*count){
	of_node table;
	of_phandle_args args;
	fdt tree;
	int error,child;
	bool downstream;
	if(!node||!levels||!count||!capacity)return EINVAL;
	downstream=of_is_compatible(node,gx?"qcom,kgsl-3d0":"qcom,gen8-gmu")||
		(!gx&&of_is_compatible(node,"qcom,gmu"))||
		(gx&&of_is_compatible(node,"qcom,adreno-gpu-gen8-0-1"));
	*count=0;
	if(!downstream){
		if((error=of_parse_phandle_with_fixed_args(node,"operating-points-v2",0,0,&args)))return error;
		table=args.node;
	}else if(gx){
		if((error=power_bin(node,speed_bin,soc_code,&table)))return error;
	}else{
		int cells=of_count_u32(node,"qcom,gmu-freq-table");
		if(cells<=0||cells%2)return EINVAL;
		if((unsigned)cells/2>capacity)return E2BIG;
		for(int i=0;i<cells;i+=2){
			uint32_t hz,level;
			if(of_read_u32_index(node,"qcom,gmu-freq-table",i,&hz)||
				of_read_u32_index(node,"qcom,gmu-freq-table",i+1,&level)||!hz||hz%1000)return EINVAL;
			levels[(*count)++]=(adreno_dt_level){.khz=hz/1000,.level=level};
		}
		goto sort;
	}
	tree=of_node_get_fdt(&table);
	fdt_for_each_subnode(child,tree,table.node){
		of_node entry={.fdt=table.fdt,.node=child};
		adreno_dt_level value={0};
		uint64_t hz;
		if(!of_is_enabled(&entry))continue;
		if(*count>=capacity)return E2BIG;
		if(downstream){
			uint32_t frequency,index;
			if(of_read_u32(&entry,"qcom,gpu-freq",&frequency)||
				of_read_u32(&entry,"qcom,level",&value.level)||
				of_read_u32(&entry,"qcom,bus-freq",&index)||
				of_read_u32_index(node,"qcom,bus-table-ddr",index,&value.bandwidth))return EINVAL;
			hz=frequency;
		}else{
			if(of_read_u64(&entry,"opp-hz",&hz)||of_read_u32(&entry,"opp-level",&value.level))return EINVAL;
			if(gx&&of_read_u32(&entry,"opp-peak-kBps",&value.bandwidth))return EINVAL;
		}
		if(!hz||hz%1000||hz/1000>UINT32_MAX)return EINVAL;
		value.khz=hz/1000;
		levels[(*count)++]=value;
	}
sort:
	for(unsigned i=0;i<*count;i++)for(unsigned j=i+1;j<*count;j++)if(levels[j].khz<levels[i].khz){
		adreno_dt_level swap=levels[i];levels[i]=levels[j],levels[j]=swap;
	}
	for(unsigned i=1;i<*count;i++)if(levels[i-1].khz==levels[i].khz)return EINVAL;
	return *count?0:EINVAL;
}
