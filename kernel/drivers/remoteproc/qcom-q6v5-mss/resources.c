/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm MSS power, memory, syscon, and reset resources. */

#define TAG "qcom-q6v5-mss"
#include"qcom-q6v5-mss.h"
#include<kernel/core/of.h>

int mss_enable_supplies(qcom_mss_supply*supplies,unsigned count){
	qcom_mss_supply*supply=NULL;
	int r,cleanup;
	for(unsigned index=0;index<count;index++){
		supply=&supplies[index];
		if(supply->enabled)continue;
		if(supply->voltage_uv>0&&(r=regulator_set_voltage(supply->reg,supply->voltage_uv,INT_MAX))!=0)
			goto fail;
		if(supply->load_ua>0&&(r=regulator_set_load(supply->reg,supply->load_ua))!=0&&r!=ENOTSUP)
			goto fail;
		if((r=regulator_enable(supply->reg))!=0)goto fail;
		supply->enabled=true;
	}
	return 0;
fail:
	if(supply&&!supply->enabled){
		(void)regulator_disable(supply->reg);
		if(supply->load_ua>0)(void)regulator_set_load(supply->reg,0);
		if(supply->voltage_uv>0)
			(void)regulator_set_voltage(supply->reg,0,INT_MAX);
	}
	cleanup=mss_disable_supplies(supplies,count);
	return cleanup?:r;
}

void mss_put_supplies(qcom_mss_supply*supplies,unsigned*count){
	(void)mss_disable_supplies(supplies,*count);
	while(*count){
		qcom_mss_supply*supply=&supplies[--(*count)];
		regulator_put(supply->reg),supply->reg=NULL;
	}
}

int mss_init_power_domains(qcom_mss*mss){
	const char*const*names=mss->desc->proxy_pds;
	int r;
	if(!names)return 0;
	for(unsigned index=0;names[index];index++){
		if(unlikely(index>=MSS_MAX_POWER_DOMAINS)){
			r=E2BIG;
			while(mss->proxy_pd_count)power_domain_put(mss->proxy_pds[--mss->proxy_pd_count]),mss->proxy_pds[mss->proxy_pd_count]=NULL;
			return r;
		}
		errno=0,mss->proxy_pds[index]=power_domain_get(mss->dev,names[index]);
		if(!mss->proxy_pds[index]){
			r=errno?:EPROBE_DEFER;
			while(mss->proxy_pd_count)power_domain_put(mss->proxy_pds[--mss->proxy_pd_count]),mss->proxy_pds[mss->proxy_pd_count]=NULL;
			return r;
		}
		mss->proxy_pd_count++;
	}
	return 0;
}

int mss_enable_power_domains(qcom_mss*mss){
	int r;
	while(mss->proxy_pds_enabled<mss->proxy_pd_count){
		power_domain_handle*pd=mss->proxy_pds[mss->proxy_pds_enabled];
		r=power_domain_set_performance_state(pd,UINT32_MAX);
		if(r&&r!=ENOTSUP)return r;
		if((r=power_domain_power_on(pd))!=0){
			(void)power_domain_set_performance_state(pd,0);
			return r;
		}
		mss->proxy_pds_enabled++;
	}
	return 0;
}

int mss_disable_power_domains(qcom_mss*mss){
	int first=0,r;
	while(mss->proxy_pds_enabled){
		power_domain_handle*pd=mss->proxy_pds[mss->proxy_pds_enabled-1U];
		if((r=power_domain_power_off(pd))!=0){
			if(!first)first=r;
			break;
		}
		mss->proxy_pds_enabled--;
		if((r=power_domain_set_performance_state(pd,0))!=0&&r!=ENOTSUP&&!first)
			first=r;
	}
	return first;
}

void mss_put_power_domains(qcom_mss*mss){
	(void)mss_disable_power_domains(mss);
	while(mss->proxy_pd_count)power_domain_put(mss->proxy_pds[--mss->proxy_pd_count]),mss->proxy_pds[mss->proxy_pd_count]=NULL;
}

static int mss_child_node(qcom_mss*mss,const char*name,of_node*out){
	fdt tree=of_node_get_fdt(&mss->dev->of);
	int node;
	if(unlikely(!tree||!name||!out))return EINVAL;
	node=of_subnode_offset(tree,mss->dev->of.node,name);
	if(node<0&&!strcmp(name,"mba"))fdt_for_each_subnode(node,tree,mss->dev->of.node)
		if(!fdt_node_check_compatible(tree,node,"qcom,pil-mba-mem"))break;
	if(node<0)return node==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	*out=(of_node){.fdt=mss->dev->of.fdt,.node=node};
	return 0;
}

static int mss_resolve_region(of_node*consumer,unsigned index,uint64_t*physical,size_t*size){
	of_phandle_args args;
	uint64_t base,length;
	int r;
	if(unlikely(!consumer||!physical||!size))return EINVAL;
	if((r=of_parse_phandle_with_fixed_args(consumer,"memory-region",0,(int)index,&args))!=0)return r;
	if((r=of_reserved_memory_claim(&args.node)))return r;
	r=of_address_to_resource(&args.node,0,&base,&length);
	if(r){
		if(r!=ENOENT)return r;
		r=fdt_get_reserved_reg(of_node_get_fdt(&args.node),args.node.node,0,&base,&length);
		if(r)return r==-FDT_ERR_NOTFOUND?ENOENT:EINVAL;
	}
	if(unlikely(!length||base>UINT64_MAX-length||base>UINTN_MAX||length>SIZE_MAX||(base&(PAGE_SIZE-1U))||(length&(PAGE_SIZE-1U))))
		return ERANGE;
	*physical=base,*size=(size_t)length;
	return 0;
}

static int mss_map_region(uint64_t physical,size_t size,void**mapping){
	memory_map_flags flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED};
	if(unlikely(!mapping))return EINVAL;
	*mapping=vmap_phys((uintn_t)physical,size,MEM_RESERVED,flags);
	return *mapping?0:(errno?:ENOMEM);
}

int mss_init_memory_regions(qcom_mss*mss){
	of_node child;
	bool child_binding;
	int child_result,r;
	child_result=mss_child_node(mss,"mba",&child);
	if(child_result&&child_result!=ENOENT)return child_result;
	child_binding=child_result==0;
	if(child_binding)r=mss_resolve_region(&child,0,&mss->mba_phys,&mss->mba_size);
	else r=mss_resolve_region(&mss->dev->of,0,&mss->mba_phys,&mss->mba_size);
	if(r)return r;
	if(child_binding){
		r=mss_child_node(mss,"mpss",&child);
		if(!r)r=mss_resolve_region(&child,0,&mss->mpss_phys,&mss->mpss_size);
		else if(r==ENOENT)r=mss_resolve_region(&mss->dev->of,0,&mss->mpss_phys,&mss->mpss_size);
	}else r=mss_resolve_region(&mss->dev->of,1,&mss->mpss_phys,&mss->mpss_size);
	if(r)return r;
	if(child_binding){
		child_result=mss_child_node(mss,"metadata",&child);
		if(!child_result)
			r=mss_resolve_region(&child,0,&mss->mdata_phys,&mss->mdata_size);
		else if(child_result==ENOENT)r=ENOENT;
		else return child_result;
	}else r=mss_resolve_region(&mss->dev->of,2,&mss->mdata_phys,&mss->mdata_size);
	if(r&&r!=ENOENT)return r;
	mss->mpss_reloc=mss->mpss_phys;
	if(unlikely(mss->mba_phys>UINT32_MAX||mss->mpss_phys>UINT32_MAX||(mss->mdata_size&&mss->mdata_phys>UINT32_MAX)))return ERANGE;
	return 0;
}

int mss_map_memory_regions(qcom_mss*mss){
	int r;
	if(unlikely(!mss||!mss->mba_size||!mss->mpss_size))return EINVAL;
	if(mss->mba_region&&mss->mpss_region&&(!mss->mdata_size||mss->mdata_region))return 0;
	if(!mss->mba_region)
		if((r=mss_map_region(mss->mba_phys,mss->mba_size,&mss->mba_region))!=0)goto fail;
	if(!mss->mpss_region)
		if((r=mss_map_region(mss->mpss_phys,mss->mpss_size,&mss->mpss_region))!=0)goto fail;
	if(mss->mdata_size&&!mss->mdata_region)
		if((r=mss_map_region(mss->mdata_phys,mss->mdata_size,&mss->mdata_region))!=0)goto fail;
	return 0;
fail:
	mss_unmap_memory_regions(mss);
	return r;
}

void mss_unmap_memory_regions(qcom_mss*mss){
	if(mss->mdata_region)vfree(mss->mdata_region),mss->mdata_region=NULL;
	if(mss->mpss_region)vfree(mss->mpss_region),mss->mpss_region=NULL;
	if(mss->mba_region)vfree(mss->mba_region),mss->mba_region=NULL;
}

static int mss_parse_syscon(qcom_mss*mss,const char*property,unsigned cells,unsigned index,of_phandle_args*args,regmap**map){
	int r=of_parse_phandle_with_fixed_args(&mss->dev->of,property,(int)cells,(int)index,args);
	if(r)return r;
	if(map){
		*map=syscon_node_to_regmap(&args->node);
		if(!*map)return errno?:EPROBE_DEFER;
	}
	return 0;
}

int mss_init_registers(qcom_mss*mss){
	device_mem*qdsp=mss_named_resource(mss->dev,mss->desc->downstream?"qdsp6_base":"qdsp6",0);
	device_mem*rmb=mss_named_resource(mss->dev,mss->desc->downstream?"rmb_base":"rmb",1);
	of_phandle_args args;
	unsigned halt_cells=mss->desc->has_vq6?4U:3U;
	int r;
	if(unlikely(!qdsp||!rmb||!qdsp->base||!rmb->base||!qdsp->length||!rmb->length))return ENODEV;
	mss->qdsp6=(uint8_t*)(uintptr_t)qdsp->base,mss->qdsp6_size=qdsp->length;
	mss->rmb=(uint8_t*)(uintptr_t)rmb->base,mss->rmb_size=rmb->length;
	if((r=mss_validate_mmio(mss))!=0)return r;
	if(mss->desc->downstream){
		static const char*const names[]={"halt_q6","halt_modem","halt_nc"};
		for(unsigned index=0;index<ARRAY_SIZE(names);index++){
			device_mem*resource=mss_named_resource(mss->dev,names[index],index+1U);
			if(unlikely(!resource||!resource->base||resource->length<2U*sizeof(uint32_t)))return ENODEV;
			mss->downstream_halt[index]=(uint8_t*)(uintptr_t)resource->base;
			mss->downstream_halt_size[index]=(size_t)resource->length;
		}
		mss->halt_q6=0,mss->halt_modem=1,mss->halt_nc=2;
		return 0;
	}
	if((r=mss_parse_syscon(mss,"qcom,halt-regs",halt_cells,0,&args,&mss->halt_map))!=0)return r;
	mss->halt_q6=args.args[0],mss->halt_modem=args.args[1];
	mss->halt_nc=args.args[2];
	if(mss->desc->has_vq6)mss->halt_vq6=args.args[3];
	if(mss->desc->has_qaccept_regs){
		if((r=mss_parse_syscon(mss,"qcom,qaccept-regs",3,0,&args,NULL))!=0)return r;
		mss->qaccept_mdm=args.args[0],mss->qaccept_cx=args.args[1];
		mss->qaccept_axi=args.args[2];
	}
	if(mss->desc->has_ext_bhs_reg){
		if((r=mss_parse_syscon(mss,"qcom,ext-bhs-reg",1,0,&args,&mss->conn_map))!=0)return r;
		mss->ext_bhs=args.args[0];
	}
	if(mss->desc->has_ext_cntl_regs){
		if((r=mss_parse_syscon(mss,"qcom,ext-regs",2,0,&args,&mss->conn_map))!=0)return r;
		mss->force_clk_on=args.args[0],mss->rscc_disable=args.args[1];
		if((r=mss_parse_syscon(mss,"qcom,ext-regs",2,1,&args,NULL))!=0)return r;
		mss->axim1_clk_off=args.args[0],mss->crypto_clk_off=args.args[1];
	}
	if(mss->desc->has_spare_reg){
		if((r=mss_parse_syscon(mss,"qcom,spare-regs",1,0,&args,&mss->conn_map))!=0)return r;
		mss->conn_box=args.args[0];
	}
	return 0;
}

int mss_init_resets(qcom_mss*mss){
	if(mss->desc->downstream){
		device_mem*resource=mss_named_resource(mss->dev,"restart_reg",5);
		if(unlikely(!resource||!resource->base||resource->length<sizeof(uint32_t)))return ENODEV;
		mss->downstream_restart=(uint8_t*)(uintptr_t)resource->base;
		resource=mss_named_resource(mss->dev,"pdc_sync",6);
		if(resource){
			if(!resource->base||resource->length<sizeof(uint32_t))return ENODEV;
			mss->downstream_pdc_sync=(uint8_t*)(uintptr_t)resource->base;
		}
		resource=mss_named_resource(mss->dev,"alt_reset",7);
		if(resource){
			if(!resource->base||resource->length<sizeof(uint32_t))return ENODEV;
			mss->downstream_alt_reset=(uint8_t*)(uintptr_t)resource->base;
		}
		if(mss->downstream_pdc_sync&&of_read_u32(&mss->dev->of,"qcom,mss_pdc_offset",&mss->downstream_pdc_offset))return EINVAL;
		if(mss->downstream_pdc_offset>=32U)return ERANGE;
		return 0;
	}
	errno=0,mss->mss_restart=reset_control_get(mss->dev,"mss_restart");
	if(!mss->mss_restart)return errno?:EPROBE_DEFER;
	if(mss->desc->has_alt_reset||mss->desc->has_spare_reg||mss->desc->has_ext_cntl_regs){
		errno=0,mss->pdc_reset=reset_control_get(mss->dev,"pdc_reset");
		if(!mss->pdc_reset)return errno?:EPROBE_DEFER;
	}
	return 0;
}

int mss_xfer_ownership(qcom_mss*mss,uint64_t*current,bool local,bool remote,uint64_t physical,size_t size){
	qcom_scm_vmperm next[2];
	unsigned count=0;
	uint64_t wanted=0;
	if(!mss->desc->need_mem_protection)return 0;
	if(local){
		next[count++]=(qcom_scm_vmperm){QCOM_SCM_VMID_HLOS,QCOM_SCM_PERM_RWX};
		wanted|=UINT64_C(1)<<QCOM_SCM_VMID_HLOS;
	}
	if(remote){
		next[count++]=(qcom_scm_vmperm){QCOM_SCM_VMID_MSS_MSA,QCOM_SCM_PERM_RW};
		wanted|=UINT64_C(1)<<QCOM_SCM_VMID_MSS_MSA;
	}
	if(unlikely(!count||!current))return EINVAL;
	if(*current==wanted)return 0;
	if(unlikely(size>SIZE_MAX-(PAGE_SIZE-1U)))return EOVERFLOW;
	return qcom_scm_assign_mem(physical,round_up(size,PAGE_SIZE),current,next,count);
}

int mss_enable_external_bhs(qcom_mss*mss){
	int r;
	if(!mss->desc->has_ext_bhs_reg||mss->ext_bhs_on)return 0;
	if((r=regmap_set_bits(mss->conn_map,mss->ext_bhs,EXTERNAL_BHS_ON))!=0)return r;
	if((r=mss_poll_regmap(mss->conn_map,mss->ext_bhs,EXTERNAL_BHS_STATUS,true,1,EXTERNAL_BHS_TIMEOUT_US))!=0){
		(void)regmap_clear_bits(mss->conn_map,mss->ext_bhs,EXTERNAL_BHS_ON);
		return r;
	}
	mss->ext_bhs_on=true;
	return 0;
}

int mss_disable_external_bhs(qcom_mss*mss){
	int r;
	if(!mss->ext_bhs_on)return 0;
	if((r=regmap_clear_bits(mss->conn_map,mss->ext_bhs,EXTERNAL_BHS_ON))!=0)return r;
	mss->ext_bhs_on=false;
	return 0;
}

int mss_enable_qchannel(qcom_mss*mss,uint32_t offset){
	int r;
	if(!mss->desc->has_qaccept_regs)return 0;
	if(mss->desc->has_ext_cntl_regs){
		if((r=regmap_write(mss->conn_map,mss->rscc_disable,0))!=0)return r;
		if((r=regmap_write(mss->conn_map,mss->force_clk_on,1))!=0)return r;
		if((r=mss_poll_regmap(mss->halt_map,mss->axim1_clk_off,UINT32_MAX,false,1,Q6SS_CBCR_TIMEOUT_US))!=0)return r;
	}
	if((r=regmap_write(mss->halt_map,offset+QACCEPT_REQ_REG,1))!=0)return r;
	return mss_poll_regmap(mss->halt_map,offset+QACCEPT_ACCEPT_REG,UINT32_MAX,true,5,QACCEPT_TIMEOUT_US);
}

int mss_disable_qchannel(qcom_mss*mss,uint32_t offset){
	uint32_t value;
	int first=0,r;
	bool complete=false;
	if(!mss->desc->has_qaccept_regs)return 0;
	for(unsigned attempt=0;attempt<10U&&!complete;attempt++){
		r=mss_poll_regmap(mss->halt_map,offset+QACCEPT_ACTIVE_REG,UINT32_MAX,false,5,QACCEPT_TIMEOUT_US);
		if(r&&!first)first=r;
		if((r=regmap_write(mss->halt_map,offset+QACCEPT_REQ_REG,0))!=0){
			if(!first)first=r;
			continue;
		}
		for(unsigned retry=0;retry<10U;retry++){
			usleep(5);
			if((r=regmap_read(mss->halt_map,offset+QACCEPT_DENY_REG,&value))!=0){
				if(!first)first=r;
				continue;
			}
			if(value){
				r=regmap_write(mss->halt_map,offset+QACCEPT_REQ_REG,1);
				if(r&&!first)first=r;
				break;
			}
			if((r=regmap_read(mss->halt_map,offset+QACCEPT_ACCEPT_REG,&value))!=0){
				if(!first)first=r;
				continue;
			}
			if(!value){
				complete=true;
				break;
			}
		}
	}
	return complete?first:(first?:ETIMEDOUT);
}

int mss_halt_axi(qcom_mss*mss,uint32_t offset){
	uint32_t value;
	int r;
	if(mss->desc->downstream){
		uint8_t*base;
		size_t size;
		if(unlikely(offset>=ARRAY_SIZE(mss->downstream_halt)))return EINVAL;
		base=mss->downstream_halt[offset],size=mss->downstream_halt_size[offset];
		if(unlikely(!base||size<2U*sizeof(uint32_t)))return ENODEV;
		mmio_write32(base+AXI_HALTREQ_REG,1);
		for(unsigned elapsed=0;;elapsed+=50U){
			if(mmio_read32(base+AXI_HALTACK_REG))break;
			if(elapsed>=AXI_HALT_TIMEOUT_US){
				mmio_write32(base+AXI_HALTREQ_REG,0);
				return ETIMEDOUT;
			}
			usleep(50);
		}
		r=size>=AXI_IDLE_REG+sizeof(uint32_t)&&!mmio_read32(base+AXI_IDLE_REG)?ETIMEDOUT:0;
		mmio_write32(base+AXI_HALTREQ_REG,0);
		return r;
	}
	if((r=regmap_read(mss->halt_map,offset+AXI_IDLE_REG,&value))==0&&value)
		return 0;
	if((r=regmap_write(mss->halt_map,offset+AXI_HALTREQ_REG,1))!=0)return r;
	r=mss_poll_regmap(mss->halt_map,offset+AXI_HALTACK_REG,UINT32_MAX,true,1000,AXI_HALT_TIMEOUT_US);
	if(!r){
		r=regmap_read(mss->halt_map,offset+AXI_IDLE_REG,&value);
		if(!r&&!value)r=ETIMEDOUT;
	}
	if(regmap_write(mss->halt_map,offset+AXI_HALTREQ_REG,0)!=0&&!r)r=EIO;
	return r;
}

int mss_disable_proxy_resources(qcom_mss*mss){
	int first=0,r;
	mss_disable_clocks(mss->proxy_clks,&mss->proxy_clks_enabled);
	if((r=mss_disable_supplies(mss->proxy_supplies,mss->proxy_supply_count))!=0&&!first)first=r;
	if((r=mss_disable_supplies(mss->fallback_supplies,mss->fallback_supply_count))!=0&&!first)first=r;
	if((r=mss_disable_power_domains(mss))!=0&&!first)first=r;
	return first;
}

void mss_handover(qcom_q6v5*q6){
	qcom_mss*mss=q6?container_of(q6,qcom_mss,q6v5):NULL;
	int r=mss?mss_disable_proxy_resources(mss):EINVAL;
	if(r&&mss)dev_error(mss->dev,"failed to release proxy resources: %s",strerror(r));
}

int mss_reset_assert(qcom_mss*mss){
	int first=0,r;
	if(mss->desc->downstream){
		if(mss->downstream_pdc_sync)mmio_write32(
			mss->downstream_pdc_sync,
			mmio_read32(mss->downstream_pdc_sync)|(uint32_t)BIT(mss->downstream_pdc_offset)
		);
		mem_barrier();
		usleep(2);
		if(mss->downstream_alt_reset){
			mmio_write32(mss->downstream_alt_reset,1);
			mem_barrier();
			usleep(2);
		}
		mmio_write32(mss->downstream_restart,1);
		mem_barrier();
		usleep(2);
		mss->reset_released=false;
		return 0;
	}
	if(!mss->reset_released)return 0;
	if(mss->desc->has_alt_reset){
		if((r=reset_control_assert(mss->pdc_reset))!=0)return r;
		r=reset_control_reset(mss->mss_restart);
		if((first=r)!=0)dev_error(mss->dev,"MSS restart pulse failed: %s",strerror(r));
		if((r=reset_control_deassert(mss->pdc_reset))!=0&&!first)first=r;
	}else if(mss->desc->has_spare_reg){
		if((r=reset_control_assert(mss->pdc_reset))!=0)return r;
		if((r=regmap_update_bits(mss->conn_map,mss->conn_box,AXI_GATING_VALID_OVERRIDE,AXI_GATING_VALID_OVERRIDE))!=0)first=r;
		if(!first&&(r=reset_control_assert(mss->mss_restart))!=0)first=r;
		if((r=reset_control_deassert(mss->pdc_reset))!=0&&!first)first=r;
		if((r=regmap_update_bits(mss->conn_map,mss->conn_box,AXI_GATING_VALID_OVERRIDE,0))!=0&&!first)first=r;
		if((r=reset_control_deassert(mss->mss_restart))!=0&&!first)first=r;
	}else if(mss->desc->has_ext_cntl_regs){
		if((r=regmap_write(mss->conn_map,mss->rscc_disable,0))!=0)return r;
		if((r=reset_control_assert(mss->pdc_reset))!=0)return r;
		if((r=reset_control_assert(mss->mss_restart))!=0)first=r;
		if((r=reset_control_deassert(mss->pdc_reset))!=0&&!first)first=r;
		if((r=reset_control_deassert(mss->mss_restart))!=0&&!first)first=r;
	}else first=reset_control_assert(mss->mss_restart);
	if(!first)mss->reset_released=false;
	return first;
}

int mss_reset_deassert(qcom_mss*mss){
	int first=0,r;
	if(mss->reset_released)return 0;
	if(mss->desc->downstream){
		mmio_write32(mss->downstream_restart,0);
		mem_barrier();
		usleep(200);
		if(mss->downstream_alt_reset){
			mmio_write32(mss->downstream_alt_reset,0);
			mem_barrier();
			usleep(2);
		}
		if(mss->downstream_pdc_sync)mmio_write32(
			mss->downstream_pdc_sync,
			mmio_read32(mss->downstream_pdc_sync)&~(uint32_t)BIT(mss->downstream_pdc_offset)
		);
		mem_barrier();
		usleep(2);
		mss->reset_released=true;
		return 0;
	}
	if(mss->desc->has_alt_reset){
		if((r=reset_control_assert(mss->pdc_reset))!=0)return r;
		mss_rmb_write(mss,RMB_MBA_ALT_RESET,1);
		if((r=reset_control_reset(mss->mss_restart))!=0)first=r;
		mss_rmb_write(mss,RMB_MBA_ALT_RESET,0);
		if((r=reset_control_deassert(mss->pdc_reset))!=0&&!first)first=r;
	}else if(mss->desc->has_spare_reg||mss->desc->has_ext_cntl_regs)
		first=reset_control_reset(mss->mss_restart);
	else first=reset_control_deassert(mss->mss_restart);
	if(!first)mss->reset_released=true;
	return first;
}
