// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2023-2024, Qualcomm Innovation Center, Inc. */
#define TAG "qcom-cesta"
#include "internal.h"
#include<kernel/core/of.h>

struct qcom_cesta{
	struct qcom_crm*crm;
	of_node source;
	uintn_t mapping;
	size_t size;
	clk_hw clock;
	char name[64];
	unsigned id,level,start;
	bool registered,attempted,started;
};

static bool enabled(fdt tree,int node){
	for(;node>=0;node=of_parent_offset(tree,node))if(!fdt_is_enabled(tree,node))return false;
	return true;
}

static int binding_count(of_node*node){
	fdt tree=of_node_get_fdt(node);
	if(!tree||fdt_node_check_compatible(tree,node->node,"qcom,pci-msm")||
		fdt_stringlist_search(tree,node->node,"qcom,drv-name","cesta")<0||
		fdt_stringlist_search(tree,node->node,"reg-names","pcie_sm")<0)return -ENOENT;
	return 1;
}

int qcom_crm_find(of_node*source,const char*name,of_node*target){
	fdt tree=source?of_node_get_fdt(source):NULL;
	int found=-1;
	if(!tree||!name||!target)return EINVAL;
	for(int node=fdt_next_node(tree,-1,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
		int length;
		const char*label;
		if(fdt_node_check_compatible(tree,node,"qcom,pcie-crm-v2")||!enabled(tree,node))continue;
		label=fdt_stringlist_get(tree,node,"label",0,&length);
		if(!label||strcmp(label,name))continue;
		if(found>=0)return EEXIST;
		found=node;
	}
	if(found<0)return EPROBE_DEFER;
	*target=(of_node){.fdt=source->fdt,.node=found};
	return 0;
}

static int u32_property(of_node*node,const char*name,uint32_t*value){
	int length;
	const fdt32_t*property=fdt_getprop(of_node_get_fdt(node),node->node,name,&length);
	if(!property)return ENOENT;
	if(length!=sizeof(*property))return EINVAL;
	*value=fdt32_to_cpu(*property);
	return 0;
}

static int binding_resolve(of_node*node,const char*name,unsigned index,of_phandle_args*args){
	uint32_t id;
	int r;
	if(index||name)return ENOENT;
	if((r=u32_property(node,"cell-index",&id)))return r;
	memzero(args,sizeof(*args));
	if((r=qcom_crm_find(node,"pcie_crm",&args->node)))return r;
	args->args_count=1;
	args->args[0]=id;
	return 0;
}

static struct clk_firmware_binding cesta_binding={.count=binding_count,.resolve=binding_resolve};
static void cesta_binding_init(void){(void)clk_firmware_binding_register(&cesta_binding);}
KERNEL_CONSTRUCTOR(cesta_binding_init);

static int cesta_on(clk_hw*hw){
	struct qcom_cesta*cesta=hw->private;
	int r;
	cesta->attempted=true;
	r=qcom_crm_perf(cesta->crm,cesta->id,cesta->id,cesta->level);
	if(!r)dev_debug(cesta->crm->dev,"CESTA instance %u D0, performance level %u",cesta->id,cesta->level);
	return r;
}

static int cesta_off(clk_hw*hw){
	struct qcom_cesta*cesta=hw->private;
	int r;
	if(!cesta->attempted&&!qcom_crm_pending(cesta->crm,cesta->id))return 0;
	r=qcom_crm_perf(cesta->crm,cesta->id,cesta->id,0);
	if(!r)cesta->attempted=false;
	return r;
}

static void cesta_disable(clk_hw*hw){
	struct qcom_cesta*cesta=hw->private;
	int r=cesta_off(hw);
	if(r==EPROBE_DEFER)dev_debug(cesta->crm->dev,"CESTA disable deferred");
	else if(r)dev_err(cesta->crm->dev,"CESTA instance %u disable failed: %s",cesta->id,strerror(r));
}

static int cesta_enabled(clk_hw*hw){
	struct qcom_cesta*cesta=hw->private;
	return cesta->attempted||qcom_crm_pending(cesta->crm,cesta->id);
}

static int cesta_quiesced(clk_hw*hw,bool*quiet){
	*quiet=!cesta_enabled(hw);
	return 0;
}

static const clk_ops cesta_ops={
	.enable=cesta_on,.disable=cesta_disable,.disable_checked=cesta_off,
	.is_enabled=cesta_enabled,.is_quiesced=cesta_quiesced,
};

static bool region(size_t size,uint32_t offset,size_t length){
	return !(offset&3U)&&offset<=size&&length<=size-offset;
}

static int load_sequence(struct qcom_cesta*cesta){
	of_node*node=&cesta->source;
	fdt tree=of_node_get_fdt(node);
	const fdt32_t*seq,*branch,*scale;
	uint64_t base,size;
	uint32_t branch_offset,start,gen=1;
	int seq_size,branch_size,length,index,r;
	index=fdt_stringlist_search(tree,node->node,"reg-names","pcie_sm");
	if(index<0)return ENOENT;
	if((r=of_address_to_resource(node,index,&base,&size)))return r;
	if(!size||size>SIZE_MAX)return EOVERFLOW;
	seq=fdt_getprop(tree,node->node,"qcom,pcie-sm-seq",&seq_size);
	branch=fdt_getprop(tree,node->node,"qcom,pcie-sm-branch-seq",&branch_size);
	if(!seq||!branch)return ENOENT;
	if(seq_size<=0||seq_size%4||branch_size<=0||branch_size%4)return EINVAL;
	if((r=u32_property(node,"qcom,pcie-sm-branch-offset",&branch_offset)))return r;
	if((r=u32_property(node,"qcom,pcie-sm-start-offset",&start)))return r;
	if(!region(size,0,seq_size)||!region(size,branch_offset,branch_size)||!region(size,start,4)||
		branch_offset<(unsigned)seq_size||start<(unsigned)seq_size||
		(start>=branch_offset&&start-branch_offset<(unsigned)branch_size))return EFAULT;
	scale=fdt_getprop(tree,node->node,"qcom,bw-scale",&length);
	if(scale){
		if(length<=0||length%12)return EINVAL;
		gen=(unsigned)length/12;
	}
	if(!gen||gen>4)return ENOTSUP;
	cesta->level=gen+1;
	cesta->size=(size_t)size;
	cesta->start=start;
	cesta->mapping=cesta->crm->io.map(cesta->crm->io.data,base,cesta->size);
	if(!cesta->mapping)return errno?:ENOMEM;
	for(int i=0;i<seq_size/4;i++)mmio_write32((void*)(cesta->mapping+i*4),fdt32_to_cpu(seq[i]));
	for(int i=0;i<branch_size/4;i++)
		mmio_write32((void*)(cesta->mapping+branch_offset+i*4),fdt32_to_cpu(branch[i]));
	mem_barrier();
	mmio_write32((void*)(cesta->mapping+start),mmio_read32((void*)(cesta->mapping+start))|1U);
	mem_barrier();
	cesta->started=true;
	return 0;
}

int qcom_cesta_register(struct qcom_crm*crm){
	fdt tree=of_node_get_fdt(&crm->dev->of);
	int r;
	if(!crm->io.map||!crm->io.unmap)return EINVAL;
	crm->cesta=zalloc(crm->num_hw*sizeof(*crm->cesta));
	crm->clock_slots=zalloc(crm->num_hw*sizeof(*crm->clock_slots));
	if(!crm->cesta||!crm->clock_slots)return ENOMEM;
	for(int node=fdt_next_node(tree,-1,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
		of_node source={.fdt=crm->dev->of.fdt,.node=node},target;
		struct qcom_cesta*cesta;
		uint32_t id;
		if(binding_count(&source)<0||!enabled(tree,node)||fdt_getprop(tree,node,"clocks",NULL))continue;
		if((r=qcom_crm_find(&source,"pcie_crm",&target)))return r;
		if(target.node!=crm->dev->of.node)continue;
		if((r=u32_property(&source,"cell-index",&id)))return r;
		if(id>=crm->num_hw||id>=crm->num_perf||!crm->drvs[id].available)return EINVAL;
		cesta=&crm->cesta[id];
		if(cesta->crm)return EEXIST;
		cesta->crm=crm;
		cesta->id=id;
		cesta->source=source;
		if((r=load_sequence(cesta))){
			if(r!=EPROBE_DEFER)dev_err(crm->dev,"CESTA instance %u description/sequence: %s",id,strerror(r));
			return r;
		}
		snprintf(cesta->name,sizeof(cesta->name),"%s-cesta-%u",crm->name,id);
		cesta->clock=(clk_hw){.name=cesta->name,.ops=&cesta_ops,.private=cesta};
		if((r=clk_hw_register(&cesta->clock)))return r;
		cesta->registered=true;
		crm->clock_slots[id]=&cesta->clock;
		dev_debug(crm->dev,"CESTA instance %u state-manager sequence loaded",id);
	}
	crm->clocks=(clk_provider){.dev=crm->dev,.clocks=crm->clock_slots,
		.num_clocks=crm->num_hw,.clock_cells=1,.xlate=clk_provider_simple_xlate};
	return clk_provider_register(&crm->clocks);
}

int qcom_cesta_unregister(struct qcom_crm*crm){
	int r;
	if(crm->clocks.registered&&(r=clk_provider_unregister(&crm->clocks)))return r;
	if(crm->cesta)for(unsigned i=0;i<crm->num_hw;i++){
		struct qcom_cesta*cesta=&crm->cesta[i];
		if(cesta->registered){
			if((r=cesta_off(&cesta->clock)))return r;
			if((r=clk_hw_unregister(&cesta->clock)))return r;
			cesta->registered=false;
		}
		if(cesta->mapping){
			if(cesta->started){
				void*start=(void*)(cesta->mapping+cesta->start);
				mmio_write32(start,mmio_read32(start)&~1U);
				mem_barrier();
				cesta->started=false;
			}
			if((r=crm->io.unmap(crm->io.data,cesta->mapping,cesta->size)))return r;
			cesta->mapping=0;
		}
	}
	free(crm->cesta);
	free(crm->clock_slots);
	crm->cesta=NULL;
	crm->clock_slots=NULL;
	return 0;
}
