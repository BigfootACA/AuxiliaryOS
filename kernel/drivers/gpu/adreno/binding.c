/* SPDX-License-Identifier: GPL-2.0-only */
#include"binding.h"
#include"exec.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>

static int unique(of_node*from,const char*compatible,of_node*out){
	fdt tree=of_node_get_fdt(from);
	int found=-1;
	for(int node=of_node_offset_by_compatible(tree,-1,compatible);node>=0;
		node=of_node_offset_by_compatible(tree,node,compatible)){
		if(!fdt_is_enabled(tree,node))continue;
		if(found>=0)return EINVAL;
		found=node;
	}
	if(found<0)return ENOENT;
	*out=(of_node){.fdt=from->fdt,.node=found};
	return 0;
}

static bool downstream_gpu(of_node*node){
	if(of_is_compatible(node,"qcom,kgsl-3d0"))return true;
	FOREACH_INITDATA(INITDATA_ADRENO_GPU,item){
		const adreno_info*info=item.data->value;
		if(info&&info->binding&&info->binding->downstream_gpu&&
			of_is_compatible(node,info->binding->downstream_gpu))return true;
	}
	return false;
}

static bool downstream_gmu(of_node*node){
	FOREACH_INITDATA(INITDATA_ADRENO_GPU,item){
		const adreno_info*info=item.data->value;
		if(info&&info->binding&&info->binding->downstream_gmu&&
			of_is_compatible(node,info->binding->downstream_gmu))return true;
	}
	return false;
}

static bool legacy_gmu(of_node*node){
	FOREACH_INITDATA(INITDATA_ADRENO_GPU,item){
		const adreno_info*info=item.data->value;
		if(info&&info->binding&&info->binding->legacy_gmu&&
			of_is_compatible(node,info->binding->legacy_gmu))return true;
	}
	return false;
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
	binding.downstream=downstream_gpu(node);
	if(binding.downstream){
		if(of_read_u32(node,"qcom,chipid",&chipid))return ENODEV;
		binding.info=adreno_info_lookup(chipid);
	}else{
		fdt tree=of_node_get_fdt(node);
		int count=fdt_stringlist_count(tree,node->node,"compatible");
		for(int i=0;i<count&&!binding.info;i++)
			binding.info=adreno_info_match(fdt_stringlist_get(tree,node->node,"compatible",i,NULL));
	}
	if(!binding.info||!binding.info->backend)return ENODEV;
	const adreno_binding_info*layout=binding.info->binding;
	if(!layout)return ENODEV;
	if(of_read_bool(node,"qcom,gmu")){
		if((error=of_parse_phandle_with_fixed_args(node,"qcom,gmu",0,0,&args)))return error;
		binding.gmu=args.node;
	}else{
		if(!binding.downstream)return ENOENT;
		error=unique(node,layout->downstream_gmu,&binding.gmu);
		if(error==ENOENT&&layout->legacy_gmu)error=unique(node,layout->legacy_gmu,&binding.gmu);
		if(error)return error;
	}
	binding.legacy=layout->legacy_gmu&&of_is_compatible(&binding.gmu,layout->legacy_gmu);
	if(!of_is_enabled(&binding.gmu)||
		(!binding.legacy&&!of_is_compatible(&binding.gmu,layout->downstream_gmu)&&
		!of_is_compatible(&binding.gmu,layout->gmu)))return ENODEV;
	if((error=region(node,"kgsl_3d0_reg_memory",&binding.gpu_regs))||
		(error=region(&binding.gmu,binding.legacy?"kgsl_gmu_reg":"gmu",&binding.gmu_regs)))return error;
	if(binding.gpu_regs.size<layout->gpu_size||binding.gmu_regs.size<layout->gmu_size)return ERANGE;
	if(binding.downstream&&layout->downstream_rscc){
		if((error=region(node,"rscc",&binding.rscc)))return error;
	}else if(layout->separate_rscc){
		if((error=region(&binding.gmu,"rscc",&binding.rscc)))return error;
	}else{
		binding.rscc=(adreno_dt_region){binding.gmu_regs.address+layout->rscc_offset,0x1000U};
	}
	if(layout->pdc){
		if(binding.legacy){
			adreno_dt_region combined;
			if((error=region(&binding.gmu,"kgsl_gmu_pdc_reg",&combined)))return error;
			if(combined.size<0x10000U||layout->legacy_pdc_offset>combined.size-0x10000U||
				layout->legacy_pdc_seq_offset>combined.size-0x10000U)return ERANGE;
			binding.pdc=(adreno_dt_region){combined.address+layout->legacy_pdc_offset,0x10000U};
			binding.pdc_seq=(adreno_dt_region){combined.address+layout->legacy_pdc_seq_offset,0x10000U};
		}else{
			if((error=region(&binding.gmu,"gmu_pdc",&binding.pdc)))return error;
			if(!layout->pdc_in_aop&&
				(error=region(&binding.gmu,"gmu_pdc_seq",&binding.pdc_seq)))return error;
		}
	}
	if(binding.rscc.size<MAX(0x1000U,layout->rscc_size)||
		(layout->pdc&&binding.pdc.size<0x4524U)||binding.rscc.address<binding.gpu_regs.address||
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
	if(!downstream_gpu(&dev->of))return ENOENT;
	if((error=unique(&dev->of,"qcom,kgsl-smmu-v2",&holder)))return error;
	tree=of_node_get_fdt(&holder);
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		int offset=of_subnode_offset(tree,holder.node,names[i]);
		of_node node={.fdt=holder.fdt,.node=offset};
		if(offset<0){if(i==0)return ENOENT;continue;}
		if(!of_is_enabled(&node)||!of_is_compatible(&node,"qcom,smmu-kgsl-cb")||
			!of_read_bool(&node,"iommus"))return EINVAL;
		nodes[(*count)++]=node;
	}
	return 0;
}

int adreno_dt_gmu_check(of_node*node){
	fdt tree;
	adreno_dt_binding binding;
	int error;
	int found=-1;
	bool recognized=false;
	if(!node||!(tree=of_node_get_fdt(node)))return EINVAL;
	for(int offset=fdt_next_node(tree,-1,NULL);offset>=0;offset=fdt_next_node(tree,offset,NULL)){
		of_node candidate={.fdt=node->fdt,.node=offset};
		of_phandle_args args;
		bool linked=false;
		if(!of_is_enabled(&candidate))continue;
		if(!of_parse_phandle_with_fixed_args(&candidate,"qcom,gmu",0,0,&args))
			linked=args.node.node==node->node;
		bool downstream=downstream_gpu(&candidate);
		if(!linked&&!downstream)continue;
		recognized=true;
		if((error=adreno_dt_parse(&candidate,&binding)))return error;
		if(binding.gmu.node!=node->node)continue;
		if(found>=0)return EINVAL;
		found=offset;
	}
	return found<0?(recognized?ENODEV:ENOENT):0;
}

int adreno_dt_gmu_iommu_sources(device*dev,of_node*nodes,unsigned capacity,unsigned*count){
	if(!dev||!nodes||!count||!capacity)return EINVAL;
	*count=0;
	if(of_read_bool(&dev->of,"iommus"))nodes[0]=dev->of;
	else{
		fdt tree=of_node_get_fdt(&dev->of);
		if(!tree||!legacy_gmu(&dev->of))return ENOENT;
		int child=of_subnode_offset(tree,dev->of.node,"gmu_kernel");
		if(child<0)return ENOENT;
		nodes[0]=(of_node){.fdt=dev->of.fdt,.node=child};
		if(!of_is_enabled(&nodes[0])||!of_is_compatible(&nodes[0],"qcom,smmu-gmu-kernel-cb")||
			!of_read_bool(&nodes[0],"iommus"))return EINVAL;
	}
	*count=1;
	return 0;
}

int adreno_dt_legacy_zap(of_node*node,of_node*out){
	fdt tree;
	int found=-1;
	if(!node||!out||!(tree=of_node_get_fdt(node)))return EINVAL;
	for(int child=of_node_offset_by_compatible(tree,-1,"qcom,pil-tz-generic");child>=0;
		child=of_node_offset_by_compatible(tree,child,"qcom,pil-tz-generic")){
		of_node entry={.fdt=node->fdt,.node=child};
		uint32_t id;
		if(!of_is_enabled(&entry)||of_read_u32(&entry,"qcom,pas-id",&id)||id!=13U)continue;
		if(found>=0)return EEXIST;
		found=child;
	}
	if(found<0)return ENOENT;
	*out=(of_node){.fdt=node->fdt,.node=found};
	return 0;
}

int adreno_dt_legacy_bus(of_node*node,uint32_t*master,uint32_t*slave){
	uint32_t paths,cases,source,destination;
	if(!node||!master||!slave)return EINVAL;
	int cells=of_count_u32(node,"qcom,msm-bus,vectors-KBps");
	if(of_read_u32(node,"qcom,msm-bus,num-paths",&paths)||paths!=1U||
		of_read_u32(node,"qcom,msm-bus,num-cases",&cases)||!cases||
		cells<=0||cells%4||(uint32_t)cells/4U!=cases)return EINVAL;
	for(int i=0;i<cells;i+=4){
		if(of_read_u32_index(node,"qcom,msm-bus,vectors-KBps",i,&source)||
			of_read_u32_index(node,"qcom,msm-bus,vectors-KBps",i+1,&destination))return EINVAL;
		if(i&&(source!=*master||destination!=*slave))return EINVAL;
		*master=source,*slave=destination;
	}
	return 0;
}

int adreno_dt_legacy_levels(of_node*node,bool gx,const adreno_legacy_opp*opp,
	adreno_dt_level*levels,unsigned capacity,unsigned*count){
	of_phandle_args args;
	of_node table;
	fdt tree;
	uint32_t master,slave;
	unsigned matches=0;
	int parent,child;
	if(!node||!opp||!opp->compatible||!opp->property||!opp->levels||!opp->count||
		!levels||!capacity||!count||!(tree=of_node_get_fdt(node)))return EINVAL;
	*count=0;
	for(int clock=of_node_offset_by_compatible(tree,-1,opp->compatible);clock>=0;
		clock=of_node_offset_by_compatible(tree,clock,opp->compatible)){
		of_node provider={.fdt=node->fdt,.node=clock};
		if(!of_is_enabled(&provider)||!of_read_bool(&provider,opp->property))continue;
		if(of_parse_phandle_with_fixed_args(&provider,opp->property,0,0,&args))return EINVAL;
		if(args.node.node==node->node)matches++;
	}
	if(matches!=1U)return matches?EEXIST:ENOENT;
	parent=of_subnode_offset(tree,node->node,gx?"qcom,gpu-pwrlevels":"qcom,gmu-pwrlevels");
	if(parent<0)return ENOENT;
	table=(of_node){.fdt=node->fdt,.node=parent};
	if(!of_is_enabled(&table))return ENODEV;
	if(gx&&adreno_dt_legacy_bus(node,&master,&slave))return EINVAL;
	fdt_for_each_subnode(child,tree,parent){
		of_node entry={.fdt=node->fdt,.node=child};
		adreno_dt_level value={0};
		uint32_t hz,index;
		if(!of_is_enabled(&entry))continue;
		if(of_read_u32(&entry,gx?"qcom,gpu-freq":"qcom,gmu-freq",&hz))return EINVAL;
		if(!hz)continue;
		if(hz%1000U)return EINVAL;
		value.khz=hz/1000U;
		for(index=0;index<opp->count;index++)if(value.khz<=opp->levels[index].khz)break;
		if(index==opp->count)return ERANGE;
		value.level=opp->levels[index].level;
		if(gx){
			int cells=of_count_u32(node,"qcom,msm-bus,vectors-KBps");
			if(of_read_u32(&entry,"qcom,bus-freq",&index)||index>=(unsigned)cells/4U||
				of_read_u32_index(node,"qcom,msm-bus,vectors-KBps",index*4U+3U,&value.bandwidth))return EINVAL;
		}
		if(*count>=capacity)return E2BIG;
		levels[(*count)++]=value;
	}
	for(unsigned i=0;i<*count;i++)for(unsigned j=i+1;j<*count;j++)if(levels[j].khz<levels[i].khz){
		adreno_dt_level swap=levels[i];levels[i]=levels[j],levels[j]=swap;
	}
	for(unsigned i=1;i<*count;i++)if(levels[i-1].khz==levels[i].khz)return EINVAL;
	return *count?0:EINVAL;
}

static int power_bin(of_node*gpu,uint32_t speed,uint32_t soc,of_node*out){
	fdt tree=of_node_get_fdt(gpu);
	int parent=of_subnode_offset(tree,gpu->node,"qcom,gpu-pwrlevel-bins"),child;
	if(parent<0){
		child=of_subnode_offset(tree,gpu->node,"qcom,gpu-pwrlevels");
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
	downstream=gx?downstream_gpu(node):downstream_gmu(node);
	*count=0;
	if(!downstream){
		if((error=of_parse_phandle_with_fixed_args(node,"operating-points-v2",0,0,&args)))return error;
		table=args.node;
	}else if(gx){
		if((error=power_bin(node,speed_bin,soc_code,&table)))return error;
		log_debug("Adreno speed=%u soc=%u bin=%s",speed_bin,soc_code,
			fdt_get_name(of_node_get_fdt(&table),table.node,NULL)?:"?");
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
