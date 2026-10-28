// SPDX-License-Identifier: GPL-2.0
/* Qualcomm QMP USB-C PHY data, layout and resource parsing. */

#define TAG "qcom-qmp-usbc-phy"
#include"qcom-qmp-usbc.h"
#include"hardware-data.h"
#include"msm8998-sdm660-data.h"

static bool qmp_usbc_range_valid(size_t length,unsigned offset){
	return offset<=length&&sizeof(uint32_t)<=length-offset;
}

static int qmp_usbc_table_valid(
	size_t length,const struct qmp_usbc_init_tbl*table,unsigned count
){
	if(!table)return count?EINVAL:0;
	for(unsigned i=0;i<count;i++)
		if(!qmp_usbc_range_valid(length,table[i].offset))return ERANGE;
	return 0;
}

static bool qmp_usbc_offsets_ordered(const struct qmp_usbc_offsets*offs){
	const unsigned values[]={
		offs->serdes,offs->tx,offs->rx,offs->tx2,offs->rx2,
		offs->pcs_misc,offs->pcs,
	};
	for(unsigned i=1;i<ARRAY_SIZE(values);i++)
		if(values[i]<=values[i-1])return false;
	return true;
}

int qmp_usbc_find_legacy_child(qcom_qmp_usbc*qmp){
	fdt tree;
	int node;
	if(unlikely(!qmp||!qmp->dev))return EINVAL;
	if(!(tree=of_node_get_fdt(&qmp->dev->of)))return ENODEV;
	for(node=fdt_first_subnode(tree,qmp->dev->of.node);node>=0;
	    node=fdt_next_subnode(tree,node)){
		const char*name=fdt_get_name(tree,node,NULL);
		if(!name||strcmp(name,"phy"))continue;
		if(!fdt_getprop(tree,node,"reg",NULL))continue;
		qmp->provider_node=(of_node){.fdt=qmp->dev->of.fdt,.node=node};
		qmp->legacy=true;
		return 0;
	}
	qmp->provider_node=qmp->dev->of;
	qmp->legacy=false;
	return 0;
}

static device_mem*qmp_usbc_find_resource(qcom_qmp_usbc*qmp,uint64_t real){
	device_mem*mem;
	for(mem=qmp->dev->res;mem;mem=mem->next)
		if(mem->real==real)return mem;
	return NULL;
}

static int qmp_usbc_map_range(
	qcom_qmp_usbc*qmp,unsigned index,
	uint8_t**base,size_t*length
){
	device_mem*parent=qmp->dev->res,*mem;
	uint64_t address,size;
	if(unlikely(!base||!length||!parent))return EINVAL;
	if(!of_get_reg(&qmp->provider_node,index,&address,&size)||!size||
	   size>SIZE_MAX||address>(uint64_t)(uintptr_t)-1)return EINVAL;
	if(address>=parent->real&&address-parent->real<parent->length&&
	   size<=parent->length-(address-parent->real)){
		*base=(uint8_t*)(uintptr_t)parent->base+
			(size_t)(address-parent->real);
		*length=(size_t)size;
		return 0;
	}
	if(address<parent->length&&size<=parent->length-address){
		*base=(uint8_t*)(uintptr_t)parent->base+(size_t)address;
		*length=(size_t)size;
		return 0;
	}
	mem=qmp_usbc_find_resource(qmp,address);
	if(!mem)mem=device_mem_add(qmp->dev,(uintptr_t)address,(uintn_t)size);
	if(!mem)return errno?:ENOMEM;
	if(mem->length<size)return ERANGE;
	*base=(uint8_t*)(uintptr_t)mem->base,*length=(size_t)size;
	return 0;
}

int qmp_usbc_parse_legacy(qcom_qmp_usbc*qmp){
	device_mem*serdes;
	int r;
	if(unlikely(!qmp||!qmp->dev||!qmp->legacy))return EINVAL;
	if(!(serdes=qmp->dev->res)||!serdes->length||serdes->length>SIZE_MAX)
		return EINVAL;
	qmp->serdes=(uint8_t*)(uintptr_t)serdes->base;
	qmp->serdes_length=(size_t)serdes->length;
	if((r=qmp_usbc_map_range(qmp,0,&qmp->tx[0],&qmp->tx_length[0]))!=0)
		return r;
	if((r=qmp_usbc_map_range(qmp,1,&qmp->rx[0],&qmp->rx_length[0]))!=0)
		return r;
	if((r=qmp_usbc_map_range(qmp,2,&qmp->pcs,&qmp->pcs_length))!=0)
		return r;
	if((r=qmp_usbc_map_range(qmp,3,&qmp->tx[1],&qmp->tx_length[1]))!=0)
		return r;
	if((r=qmp_usbc_map_range(qmp,4,&qmp->rx[1],&qmp->rx_length[1]))!=0)
		return r;
	r=qmp_usbc_map_range(qmp,5,&qmp->pcs_misc,&qmp->pcs_misc_length);
	if(r==EINVAL||r==ENOENT){
		qmp->pcs_misc=NULL;
		qmp->pcs_misc_length=0;
		errno=0;
		return 0;
	}
	return r;
}

static int qmp_usbc_region(
	qcom_qmp_usbc*qmp,unsigned offset,uint8_t**base,size_t*length
){
	device_mem*mem=qmp->dev?qmp->dev->res:NULL;
	if(unlikely(!mem||!mem->length||mem->length>SIZE_MAX||
	   !qmp_usbc_range_valid((size_t)mem->length,offset)))return ERANGE;
	*base=(uint8_t*)(uintptr_t)mem->base+offset;
	*length=(size_t)mem->length-offset;
	return 0;
}

int qmp_usbc_parse_modern(qcom_qmp_usbc*qmp){
	const struct qmp_usbc_offsets*offs;
	device_mem*mem;
	int r;
	if(unlikely(!qmp||!qmp->dev||qmp->legacy||!qmp->cfg))return EINVAL;
	if(!(offs=qmp->cfg->offsets)||!qmp_usbc_offsets_ordered(offs))return EINVAL;
	if(!(mem=qmp->dev->res)||!mem->length||mem->length>SIZE_MAX)return EINVAL;
	qmp->base=(uint8_t*)(uintptr_t)mem->base;
	qmp->base_length=(size_t)mem->length;
	if((r=qmp_usbc_region(qmp,offs->serdes,&qmp->serdes,
	   &qmp->serdes_length))!=0)return r;
	if((r=qmp_usbc_region(qmp,offs->pcs,&qmp->pcs,&qmp->pcs_length))!=0)
		return r;
	if((r=qmp_usbc_region(qmp,offs->pcs_misc,&qmp->pcs_misc,
	   &qmp->pcs_misc_length))!=0)return r;
	if((r=qmp_usbc_region(qmp,offs->tx,&qmp->tx[0],&qmp->tx_length[0]))!=0)
		return r;
	if((r=qmp_usbc_region(qmp,offs->rx,&qmp->rx[0],&qmp->rx_length[0]))!=0)
		return r;
	if((r=qmp_usbc_region(qmp,offs->tx2,&qmp->tx[1],&qmp->tx_length[1]))!=0)
		return r;
	return qmp_usbc_region(qmp,offs->rx2,&qmp->rx[1],&qmp->rx_length[1]);
}

int qmp_usbc_lane_node(qcom_qmp_usbc*qmp,of_node*out){
	if(unlikely(!qmp||!out||!qmp->dev))return EINVAL;
	*out=qmp->legacy?qmp->provider_node:qmp->dev->of;
	return 0;
}

static int qmp_usbc_validate_phy_cells(qcom_qmp_usbc*qmp){
	if(!qmp->provider_node.fdt||qmp->provider_node.node<0)return EINVAL;
	fdt tree=of_node_get_fdt(&qmp->provider_node);
	uint32_t cells;
	int r;
	if(!tree)return ENODEV;
	if(of_read_u32(&qmp->provider_node,"#phy-cells",&cells)<0)return EINVAL;
	if(cells)return EINVAL;
	/* The lane phandle target must be a real provider node in this tree. */
	r=fdt_check_header(tree);
	return r?EINVAL:0;
}

int qmp_usbc_validate(qcom_qmp_usbc*qmp){
	const struct qmp_usbc_cfg*cfg;
	int r;
	if(unlikely(!qmp||!(cfg=qmp->cfg)||!cfg->regs||!cfg->offsets))return EINVAL;
	if(!qmp_usbc_offsets_ordered(cfg->offsets))return EINVAL;
	if(cfg->num_resets>QMP_USBC_MAX_RESETS||
	   cfg->num_vregs>QMP_USBC_MAX_VREGS)return E2BIG;
	if(!cfg->reset_list||!cfg->num_resets)return EINVAL;
	if(cfg->num_vregs&&!cfg->vreg_list)return EINVAL;
	if(!qmp->serdes||!qmp->serdes_length||!qmp->pcs||!qmp->pcs_length)
		return EINVAL;
	if(cfg->dual_lane){
		if(!cfg->tx_lane_masks||!cfg->rx_lane_masks)return EINVAL;
		for(unsigned i=0;i<QMP_USBC_LANES;i++)
			if(!cfg->tx_lane_masks[i]||!cfg->rx_lane_masks[i])
				return EINVAL;
		if(!qmp->tx[1]||!qmp->rx[1]||!qmp->tx_length[1]||
		   !qmp->rx_length[1])return ENXIO;
	}
	for(unsigned i=0;i<QMP_USBC_LANES;i++){
		if(!qmp->tx[i])continue;
		if((r=qmp_usbc_table_valid(qmp->tx_length[i],cfg->tx_tbl,
		   cfg->tx_tbl_num))!=0)return r;
		if((r=qmp_usbc_table_valid(qmp->rx_length[i],cfg->rx_tbl,
		   cfg->rx_tbl_num))!=0)return r;
	}
	if((r=qmp_usbc_table_valid(qmp->serdes_length,cfg->serdes_tbl,
	   cfg->serdes_tbl_num))!=0)return r;
	if((r=qmp_usbc_table_valid(qmp->pcs_length,cfg->pcs_tbl,
	   cfg->pcs_tbl_num))!=0)return r;
	for(unsigned i=0;i<QMP_USBC_QPHY_LAYOUT_SIZE;i++)
		if(!qmp_usbc_range_valid(qmp->pcs_length,cfg->regs[i]))
			return ERANGE;
	if(qmp->pcs_misc&&!qmp->pcs_misc_length)return EINVAL;
	return qmp_usbc_validate_phy_cells(qmp);
}

static clk*qmp_usbc_get_optional_alias(
	device*dev,const char*name,const char*alias
){
	clk*clock;
	int saved;
	errno=0;
	clock=clk_get_optional(dev,name);
	if(clock)return clock;
	saved=errno;
	if(saved!=ENOENT&&saved!=ENODEV)return NULL;
	if(!alias)return NULL;
	errno=0;
	return clk_get_optional(dev,alias);
}

int qmp_usbc_get_clocks(qcom_qmp_usbc*qmp){
	static const char*const aliases[]={
		"aux_clk","cfg_ahb_clk","ref_clk","com_aux_clk",
	};
	unsigned count=ARRAY_SIZE(qmp_usbc_phy_clk_l);
	if(unlikely(!qmp||!qmp->dev))return EINVAL;
	for(unsigned i=0;i<count;i++){
		bool optional=i+1U==count;
		errno=0;
		qmp->clks[i]=qmp_usbc_get_optional_alias(
			qmp->dev,qmp_usbc_phy_clk_l[i],aliases[i]
		);
		if(!qmp->clks[i]){
			if(errno)return errno;
			if(optional)continue;
			return EPROBE_DEFER;
		}
		qmp->num_clks++;
	}
	errno=0;
	qmp->pipe_clk=clk_get(qmp->dev,"pipe");
	if(!qmp->pipe_clk)return errno?:EPROBE_DEFER;
	return 0;
}

int qmp_usbc_get_resets(qcom_qmp_usbc*qmp){
	const char*const*names;
	unsigned count;
	if(unlikely(!qmp||!qmp->dev||!qmp->cfg))return EINVAL;
	names=qmp->legacy?qmp_usbc_legacy_reset_list:qmp->cfg->reset_list;
	count=qmp->legacy?ARRAY_SIZE(qmp_usbc_legacy_reset_list):
		qmp->cfg->num_resets;
	if(count>QMP_USBC_MAX_RESETS)return E2BIG;
	for(unsigned i=0;i<count;i++){
		qmp->resets[i]=reset_control_get(qmp->dev,names[i]);
		if(!qmp->resets[i])return errno?:EPROBE_DEFER;
		qmp->num_resets++;
	}
	return 0;
}

int qmp_usbc_get_regulators(qcom_qmp_usbc*qmp){
	const struct qmp_usbc_cfg*cfg;
	int r;
	if(unlikely(!qmp||!qmp->dev||!(cfg=qmp->cfg)))return EINVAL;
	if(cfg->num_vregs>QMP_USBC_MAX_VREGS)return E2BIG;
	for(unsigned i=0;i<cfg->num_vregs;i++){
		qmp->vregs[i]=regulator_get(qmp->dev,cfg->vreg_list[i].supply);
		if(!qmp->vregs[i])return errno?:EPROBE_DEFER;
		qmp->num_vregs++;
		if(cfg->vreg_list[i].init_load_uA>0&&
		   (r=regulator_set_load(qmp->vregs[i],
		   cfg->vreg_list[i].init_load_uA))!=0)return r;
	}
	return 0;
}

void qmp_usbc_put_resources(qcom_qmp_usbc*qmp){
	if(!qmp)return;
	if(qmp->pipe_clk)clk_put(qmp->pipe_clk);
	qmp->pipe_clk=NULL;
	while(qmp->num_vregs)
		regulator_put(qmp->vregs[--qmp->num_vregs]);
	while(qmp->num_resets)
		reset_control_put(qmp->resets[--qmp->num_resets]);
	while(qmp->num_clks)
		clk_put(qmp->clks[--qmp->num_clks]);
}

void qmp_usbc_unregister_pipe_clock(qcom_qmp_usbc*qmp){
	if(qmp->pipe_clk_provider_registered){
		(void)clk_provider_unregister(&qmp->pipe_clk_provider);
		qmp->pipe_clk_provider_registered=false;
	}
	if(qmp->pipe_clk_hw_registered){
		(void)clk_hw_unregister(qmp->pipe_clk_hw);
		qmp->pipe_clk_hw_registered=false;
	}
	free(qmp->pipe_clk_name);
	qmp->pipe_clk_name=NULL;
}

int qmp_usbc_register_pipe_clock(qcom_qmp_usbc*qmp){
	fdt tree;
	uint32_t cells;
	int r;
	if(unlikely(!qmp||!qmp->dev))return EINVAL;
	if(!(tree=of_node_get_fdt(&qmp->provider_node)))return ENODEV;
	if(of_read_u32(&qmp->provider_node,"#clock-cells",&cells)<0||cells!=0)
		return EINVAL;
	qmp->pipe_clk_name=of_read_string(
		&qmp->provider_node,"clock-output-names",NULL
	);
	if(!qmp->pipe_clk_name)return ENOENT;
	qmp->pipe_clk_hw=clk_fixed_rate_init(
		&qmp->pipe_clk_fixed,qmp->pipe_clk_name,QMP_USBC_PIPE_HZ
	);
	if(!qmp->pipe_clk_hw){
		r=errno?:EINVAL;
		free(qmp->pipe_clk_name);
		qmp->pipe_clk_name=NULL;
		return r;
	}
	if((r=clk_hw_register(qmp->pipe_clk_hw))!=0)
		goto fail;
	qmp->pipe_clk_hw_registered=true;
	qmp->pipe_clk_hws[0]=qmp->pipe_clk_hw;
	qmp->pipe_clk_provider=(clk_provider){
		.dev=qmp->dev,
		.of_fdt=tree,
		.of_node=qmp->provider_node.node,
		.clocks=qmp->pipe_clk_hws,
		.num_clocks=1,
		.clock_cells=0,
		.of_node_valid=true,
	};
	if((r=clk_provider_register(&qmp->pipe_clk_provider))!=0)
		goto fail;
	qmp->pipe_clk_provider_registered=true;
	return 0;
fail:
	qmp_usbc_unregister_pipe_clock(qmp);
	return r;
}

const struct qmp_usbc_cfg*qmp_usbc_cfg_for_compatible(const char*compatible){
	if(!compatible)return NULL;
	if(!strcmp(compatible,"qcom,msm8998-qmp-usb3-phy"))
		return &qmp_usbc_msm8998_cfg;
	if(!strcmp(compatible,"qcom,sdm660-qmp-usb3-phy"))
		return &qmp_usbc_sdm660_cfg;
	return NULL;
}

const struct qmp_usbc_cfg*qmp_usbc_cfg_for_node(fdt tree,int node){
	int count;
	if(!tree||node<0)return NULL;
	if((count=fdt_stringlist_count(tree,node,"compatible"))<=0)return NULL;
	for(int i=0;i<count;i++){
		int length;
		const char*compatible=fdt_stringlist_get(
			tree,node,"compatible",i,&length
		);
		const struct qmp_usbc_cfg*cfg;
		if(!compatible||length<=0)continue;
		if((cfg=qmp_usbc_cfg_for_compatible(compatible)))return cfg;
	}
	return NULL;
}
