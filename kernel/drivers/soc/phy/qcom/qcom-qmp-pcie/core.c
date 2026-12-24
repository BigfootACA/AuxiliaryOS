/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm QMP PCIe PHY, adapted from Linux mainline. */

#define TAG "qcom-qmp-pcie-phy"
#include"qcom-qmp-pcie.h"
#include"hardware-data.h"

bool qmp_pcie_region_valid(
	const qmp_pcie_region*region,
	unsigned offset
){
	return region&&region->base&&offset<=region->length&&
		sizeof(uint32_t)<=region->length-offset;
}

int qmp_pcie_read(
	const qmp_pcie_region*region,unsigned offset,
	uint32_t*value
){
	if(unlikely(!value||!qmp_pcie_region_valid(region,offset)))return ERANGE;
	*value=mmio_read32(region->base+offset);
	return 0;
}

int qmp_pcie_update(
	const qmp_pcie_region*region,unsigned offset,
	uint32_t mask,uint32_t value
){
	uint32_t old;
	int r;
	if((r=qmp_pcie_read(region,offset,&old))!=0)return r;
	mmio_write32(region->base+offset,(old&~mask)|(value&mask));
	(void)mmio_read32(region->base+offset);
	return 0;
}

bool qmp_pcie_check_bits(
	const qmp_pcie_region*region,
	unsigned offset,uint32_t bits
){
	uint32_t value;
	return qmp_pcie_read(region,offset,&value)==0&&(value&bits)==bits;
}

int qmp_pcie_write_table(
	const qmp_pcie_region*region,
	const struct qmp_phy_init_tbl*table,int count,uint8_t lane_mask
){
	if(count<0||(!table&&count))return EINVAL;
	for(int i=0;i<count;i++){
		const struct qmp_phy_init_tbl*entry=&table[i];
		if(!(entry->lane_mask&lane_mask))continue;
		if(!qmp_pcie_region_valid(region,entry->offset))return ERANGE;
		mmio_write32(region->base+entry->offset,entry->val);
	}
	return 0;
}

int qmp_pcie_validate_table(
	const qmp_pcie_region*region,
	const struct qmp_phy_init_tbl*table,int count
){
	if(count<0||(!table&&count))return EINVAL;
	for(int i=0;i<count;i++)
		if(!qmp_pcie_region_valid(region,table[i].offset))return ERANGE;
	return 0;
}

int qmp_pcie_subregion(
	const qmp_pcie_region*parent,size_t offset,
	qmp_pcie_region*out
){
	if(unlikely(!parent||!parent->base||!out||offset>parent->length))
		return ERANGE;
	*out=(qmp_pcie_region){
		.base=parent->base+offset,
		.length=parent->length-offset,
	};
	return 0;
}

static int qmp_pcie_resource_region(
	device_mem*mem,size_t offset,
	qmp_pcie_region*out
){
	if(unlikely(!mem||mem->length>SIZE_MAX))return EINVAL;
	qmp_pcie_region parent={
		.base=(uint8_t*)(uintptr_t)mem->base,
		.length=(size_t)mem->length,
	};
	return qmp_pcie_subregion(&parent,offset,out);
}

static bool qmp_pcie_tbls_need_misc(const struct qmp_phy_cfg_tbls*tbls){
	return tbls&&(tbls->pcs_misc_num||tbls->pcs_misc);
}

static bool qmp_pcie_tbls_need_lane1(const struct qmp_phy_cfg_tbls*tbls){
	return tbls&&(tbls->pcs_lane1_num||tbls->pcs_lane1);
}

static bool qmp_pcie_tbls_need_shared(const struct qmp_phy_cfg_tbls*tbls){
	return tbls&&(tbls->ln_shrd_num||tbls->ln_shrd);
}

static bool qmp_pcie_tbls_need_txz(const struct qmp_phy_cfg_tbls*tbls){
	return tbls&&(tbls->txz_num||tbls->txz);
}

static bool qmp_pcie_tbls_need_rxz(const struct qmp_phy_cfg_tbls*tbls){
	return tbls&&(tbls->rxz_num||tbls->rxz);
}

static int qmp_pcie_get_4ln_config(qcom_qmp_pcie*qmp){
	of_phandle_args args;
	regmap*map;
	uint64_t base,size;
	uint32_t value;
	int r;
	r=of_parse_phandle_with_fixed_args(&qmp->dev->of,"qcom,4ln-config-sel",2,0,&args);
	if(r==ENOENT)return 0;
	if(r)return r;
	if(args.args_count!=2||args.args[1]>=32)return EINVAL;
	if(!of_get_reg(&args.node,0,&base,&size)||size<sizeof(uint32_t)||
		args.args[0]>size-sizeof(uint32_t)||base>UINT64_MAX-args.args[0])return ERANGE;
	map=syscon_node_to_regmap(&args.node);
	if(!map)return errno?:EPROBE_DEFER;
	if((r=regmap_read(map,args.args[0],&value))!=0)return r;
	qmp->tcsr_4ln_map=map;
	qmp->tcsr_4ln_addr=base+args.args[0];
	qmp->tcsr_4ln_offset=args.args[0];
	qmp->tcsr_4ln_bit=args.args[1];
	qmp->tcsr_4ln_config=(value&(uint32_t)BIT(args.args[1]))!=0;
	return 0;
}

int qmp_pcie_find_legacy_child(qcom_qmp_pcie*qmp){
	fdt tree=of_node_get_fdt(&qmp->dev->of);
	int node;
	if(unlikely(!tree))return ENODEV;
	for(node=fdt_first_subnode(tree,qmp->dev->of.node);node>=0;
		node=fdt_next_subnode(tree,node)){
		of_node child={.fdt=qmp->dev->of.fdt,.node=node};
		if(!of_is_enabled(&child)||!fdt_getprop(tree,node,"#phy-cells",NULL))continue;
		qmp->provider_node=child;
		qmp->legacy=true;
		return 0;
	}
	qmp->provider_node=qmp->dev->of;
	return 0;
}

static device_mem*qmp_pcie_find_resource(qcom_qmp_pcie*qmp,uint64_t real){
	for(device_mem*mem=qmp->dev->res;mem;mem=mem->next)
		if(mem->real==real)return mem;
	return NULL;
}

static int qmp_pcie_map_legacy_reg(
	qcom_qmp_pcie*qmp,unsigned index,
	qmp_pcie_region*out
){
	device_mem*parent=qmp->dev->res,*mem;
	uint64_t address,size;
	if(unlikely(!out||!parent))return EINVAL;
	if(!of_get_reg(&qmp->provider_node,(int)index,&address,&size)||!size||size>SIZE_MAX||address>(uint64_t)(uintptr_t)-1)return ENOENT;
	if(address>=parent->real&&address-parent->real<parent->length&&size<=parent->length-(address-parent->real)){
		*out=(qmp_pcie_region){
			.base=(uint8_t*)(uintptr_t)parent->base+
				(size_t)(address-parent->real),
			.length=(size_t)size,
		};
		return 0;
	}
	if(address<parent->length&&size<=parent->length-address){
		*out=(qmp_pcie_region){
			.base=(uint8_t*)(uintptr_t)parent->base+(size_t)address,
			.length=(size_t)size,
		};
		return 0;
	}
	mem=qmp_pcie_find_resource(qmp,address);
	if(!mem)mem=device_mem_add(qmp->dev,(uintptr_t)address,(uintn_t)size);
	if(!mem)return errno?:ENOMEM;
	if(mem->length<size)return ERANGE;
	*out=(qmp_pcie_region){
		.base=(uint8_t*)(uintptr_t)mem->base,
		.length=(size_t)size,
	};
	return 0;
}

int qmp_pcie_parse_legacy(qcom_qmp_pcie*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	device_mem*serdes=qmp->dev->res;
	bool need_misc=qmp_pcie_tbls_need_misc(&cfg->tbls)||
		qmp_pcie_tbls_need_misc(cfg->tbls_rc)||
		qmp_pcie_tbls_need_misc(cfg->tbls_ep);
	int r;
	if(unlikely(!serdes||serdes->length>SIZE_MAX))return EINVAL;
	qmp->serdes=(qmp_pcie_region){
		.base=(uint8_t*)(uintptr_t)serdes->base,
		.length=(size_t)serdes->length,
	};
	if((r=qmp_pcie_map_legacy_reg(qmp,0,&qmp->tx))!=0)return r;
	if(cfg==&sdm845_qhp_pciephy_cfg)qmp->rx=qmp->tx;
	else if((r=qmp_pcie_map_legacy_reg(qmp,1,&qmp->rx))!=0)return r;
	if((r=qmp_pcie_map_legacy_reg(qmp,2,&qmp->pcs))!=0)return r;
	if(cfg->lanes>=2){
		if((r=qmp_pcie_map_legacy_reg(qmp,3,&qmp->tx2))!=0)return r;
		if((r=qmp_pcie_map_legacy_reg(qmp,4,&qmp->rx2))!=0)return r;
		r=qmp_pcie_map_legacy_reg(qmp,5,&qmp->pcs_misc);
	}else r=qmp_pcie_map_legacy_reg(qmp,3,&qmp->pcs_misc);
	if(r&&cfg==&ipq6018_pciephy_cfg){
		if(qmp->pcs.length<0x400)return ERANGE;
		qmp->pcs_misc=(qmp_pcie_region){
			.base=qmp->pcs.base+0x400,
			.length=qmp->pcs.length-0x400,
		};
		r=0;
	}
	if(r&&need_misc)return r;
	if(r)qmp->pcs_misc=(qmp_pcie_region){0};
	if(cfg->offsets->pcs_lane1&&qmp->pcs_misc.base){
		if(cfg->offsets->pcs_lane1<cfg->offsets->pcs_misc)return ERANGE;
		r=qmp_pcie_subregion(&qmp->pcs_misc,cfg->offsets->pcs_lane1-cfg->offsets->pcs_misc,&qmp->pcs_lane1);
		if(r)return r;
	}
	return 0;
}

int qmp_pcie_parse_modern(qcom_qmp_pcie*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	const struct qmp_pcie_offsets*offs=cfg->offsets;
	device_mem*mem=qmp->dev->res;
	bool need_misc=qmp_pcie_tbls_need_misc(&cfg->tbls)||
		qmp_pcie_tbls_need_misc(cfg->tbls_rc)||
		qmp_pcie_tbls_need_misc(cfg->tbls_ep);
	bool need_lane1=qmp_pcie_tbls_need_lane1(&cfg->tbls)||
		qmp_pcie_tbls_need_lane1(cfg->tbls_rc)||
		qmp_pcie_tbls_need_lane1(cfg->tbls_ep);
	bool need_shared=qmp_pcie_tbls_need_shared(&cfg->tbls)||
		qmp_pcie_tbls_need_shared(cfg->tbls_rc)||
		qmp_pcie_tbls_need_shared(cfg->tbls_ep);
	bool need_txz=qmp_pcie_tbls_need_txz(&cfg->tbls)||
		qmp_pcie_tbls_need_txz(cfg->tbls_rc)||
		qmp_pcie_tbls_need_txz(cfg->tbls_ep);
	bool need_rxz=qmp_pcie_tbls_need_rxz(&cfg->tbls)||
		qmp_pcie_tbls_need_rxz(cfg->tbls_rc)||
		qmp_pcie_tbls_need_rxz(cfg->tbls_ep);
	int r;
	if((r=qmp_pcie_get_4ln_config(qmp))!=0)return r;
	if((r=qmp_pcie_resource_region(mem,offs->serdes,&qmp->serdes))!=0)return r;
	if((r=qmp_pcie_resource_region(mem,offs->pcs,&qmp->pcs))!=0)return r;
	if((r=qmp_pcie_resource_region(mem,offs->tx,&qmp->tx))!=0)return r;
	if((r=qmp_pcie_resource_region(mem,offs->rx,&qmp->rx))!=0)return r;
	if((offs->pcs_misc||need_misc)&&(r=qmp_pcie_resource_region(mem,offs->pcs_misc,&qmp->pcs_misc))!=0)return r;
	if((offs->pcs_lane1||need_lane1)&&(r=qmp_pcie_resource_region(mem,offs->pcs_lane1,&qmp->pcs_lane1))!=0)return r;
	if(cfg->lanes>=2&&(r=qmp_pcie_resource_region(mem,offs->tx2,&qmp->tx2))!=0)return r;
	if(cfg->lanes>=2&&(r=qmp_pcie_resource_region(mem,offs->rx2,&qmp->rx2))!=0)return r;
	if((offs->txz||need_txz)&&(r=qmp_pcie_resource_region(mem,offs->txz,&qmp->txz))!=0)return r;
	if((offs->rxz||need_rxz)&&(r=qmp_pcie_resource_region(mem,offs->rxz,&qmp->rxz))!=0)return r;
	if((offs->ln_shrd||need_shared)&&(r=qmp_pcie_resource_region(mem,offs->ln_shrd,&qmp->ln_shrd))!=0)return r;
	if(cfg->lanes>=4&&qmp->tcsr_4ln_map){
		if(!(mem=mem->next)||mem->length>SIZE_MAX)return EINVAL;
		qmp->port_b=(qmp_pcie_region){
			.base=(uint8_t*)(uintptr_t)mem->base,
			.length=(size_t)mem->length,
		};
	}
	return 0;
}

static mutex qmp_pcie_tcsr_lock=mutex_initiator("qmp-pcie-tcsr");

int qmp_pcie_configure_4ln_io(
	qcom_qmp_pcie*qmp,unsigned lanes,
	qmp_pcie_io_write_fn write
){
	uint32_t mask,old,new;
	int r;
	if(unlikely(!qmp||!qmp->tcsr_4ln_map))return 0;
	if(lanes!=2&&lanes!=4)return EINVAL;
	mask=(uint32_t)BIT(qmp->tcsr_4ln_bit);
	mutex_lock_uninterruptible(&qmp_pcie_tcsr_lock);
	if((r=regmap_read(qmp->tcsr_4ln_map,qmp->tcsr_4ln_offset,&old))!=0)goto out;
	new=lanes==4?old|mask:old&~mask;
	if(new!=old){
		if(!write){
			r=EPROBE_DEFER;
			goto out;
		}
		if((r=write(qmp->tcsr_4ln_addr,new))!=0)goto out;
	}
	qmp->tcsr_4ln_config=lanes==4;
out:
	mutex_unlock(&qmp_pcie_tcsr_lock);
	return r;
}

int qmp_pcie_validate_tbls(
	qcom_qmp_pcie*qmp,
	const struct qmp_phy_cfg_tbls*tbls
){
	int r;
	if(!tbls)return 0;
	if((r=qmp_pcie_validate_table(&qmp->serdes,tbls->serdes,tbls->serdes_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->tx,tbls->tx,tbls->tx_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->rx,tbls->rx,tbls->rx_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->txz,tbls->txz,tbls->txz_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->rxz,tbls->rxz,tbls->rxz_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->pcs,tbls->pcs,tbls->pcs_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->pcs_misc,tbls->pcs_misc,tbls->pcs_misc_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->pcs_lane1,tbls->pcs_lane1,tbls->pcs_lane1_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->ln_shrd,tbls->ln_shrd,tbls->ln_shrd_num))!=0)return r;
	if(qmp->cfg->lanes>=2&&(r=qmp_pcie_validate_table(&qmp->tx2,tbls->tx,tbls->tx_num))!=0)return r;
	if(qmp->cfg->lanes>=2&&(r=qmp_pcie_validate_table(&qmp->rx2,tbls->rx,tbls->rx_num))!=0)return r;
	return 0;
}

int qmp_pcie_validate_port_b(
	qcom_qmp_pcie*qmp,
	const struct qmp_phy_cfg_tbls*tbls
){
	const struct qmp_pcie_offsets*offs=qmp->cfg->offsets;
	qmp_pcie_region serdes,tx,rx,tx2,rx2,pcs,misc,shared;
	int r;
	if(!tbls||!qmp->port_b.base)return 0;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->serdes,&serdes))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->tx,&tx))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->rx,&rx))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->tx2,&tx2))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->rx2,&rx2))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->pcs,&pcs))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->pcs_misc,&misc))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->ln_shrd,&shared))!=0)return r;
	if((r=qmp_pcie_validate_table(&serdes,tbls->serdes,tbls->serdes_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&serdes,qmp->cfg->serdes_4ln_tbl,qmp->cfg->serdes_4ln_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&tx,tbls->tx,tbls->tx_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&rx,tbls->rx,tbls->rx_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&tx2,tbls->tx,tbls->tx_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&rx2,tbls->rx,tbls->rx_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&pcs,tbls->pcs,tbls->pcs_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&misc,tbls->pcs_misc,tbls->pcs_misc_num))!=0)return r;
	if((r=qmp_pcie_validate_table(&shared,tbls->ln_shrd,tbls->ln_shrd_num))!=0)return r;
	return 0;
}
