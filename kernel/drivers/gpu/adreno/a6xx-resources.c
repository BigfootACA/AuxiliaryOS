/* SPDX-License-Identifier: GPL-2.0-only */
#include"a6xx.h"
#include<kernel/core/kernel.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/page.h>
#include<kernel/soc/qcom/icc-rpmh.h>
#include<kernel/soc/qcom/smem.h>
#include<libfdt.h>

static int cx_power(adreno_platform*gpu,bool on){
	if(gpu->cx_reg)return on?regulator_enable(gpu->cx_reg):regulator_disable(gpu->cx_reg);
	return on?power_domain_power_on(gpu->cx):power_domain_power_off(gpu->cx);
}
static int gx_power(adreno_platform*gpu,bool on){
	if(gpu->gx_reg)return on?regulator_enable(gpu->gx_reg):regulator_disable(gpu->gx_reg);
	return on?power_domain_power_on(gpu->gx):power_domain_power_off(gpu->gx);
}

static int map(adreno_platform*gpu,device*dev,const adreno_dt_region*region,unsigned index){
	void*base=adreno_region_map(dev,region);
	uint64_t start=gpu->binding.gpu_regs.address;
	if(!base||region->address<start||region->address-start>UINT32_MAX||
		((region->address-start)&3U)){
		dev_warn(dev,"Adreno resource %u at %#"FMT_H64" size %#"FMT_H64" cannot be mapped",
			index,region->address,region->size);
		return ERANGE;
	}
	gpu->config.mmio[index]=(adreno_mmio){.base=base,.offset=region->address-start,.size=region->size};
	return 0;
}
static void bandwidth(adreno_platform*gpu){
	uint32_t*table=gpu->bw_table;
	memzero(table,sizeof(gpu->bw_table));
	if(gpu->config.info->bw_table){
		memcpy(table,gpu->config.info->bw_table,sizeof(gpu->bw_table));
		goto done;
	}
	table[1]=1U,table[2]=3U,table[3]=3U,table[4]=5U,table[5]=7U;
	table[6]=0x50034U,table[7]=0x5007cU,table[8]=0x5004cU;
	table[12]=0x40000000U,table[14]=0x40000000U;
	table[18]=0x60000001U,table[19]=0x20000001U,table[20]=0x60000001U;
	table[24]=0x50000U,table[25]=0x5005cU,table[26]=0x5000cU;
	table[32]=table[33]=table[34]=0x40000000U;
done:
	gpu->config.bw_table=table,gpu->config.bw_words=160U;
}
int adreno_a6xx_reserve_iovas(adreno_platform*gpu){
	const iommu_domain*domain;
	uint64_t low_start,low_end;
	int error;
	if(gpu->config.info->gmem_base&&
		(error=iommu_reserve_iova_device(gpu->dev,gpu->config.info->gmem_base,gpu->config.info->gmem)))
		return adreno_resource_error(gpu->dev,"DMA","GMEM IOVA reservation",error);
	if(gpu->config.info->iova_reserved_low){
		domain=iommu_device_domain(gpu->dev);
		if(!domain)return adreno_resource_error(gpu->dev,"DMA","IOVA domain",ENODEV);
		if(domain->aperture_start<gpu->config.info->iova_reserved_low){
			low_start=round_up(domain->aperture_start,PAGE_SIZE);
			low_end=round_down(MIN(domain->aperture_end,
				(uint64_t)gpu->config.info->iova_reserved_low-1U)+1U,PAGE_SIZE);
			if(low_end>low_start&&(error=iommu_reserve_iova_device(gpu->dev,low_start,low_end-low_start)))
				return adreno_resource_error(gpu->dev,"DMA","low IOVA reservation",error);
		}
		if((error=iommu_reserve_iova_device(gpu->dev,0x1000000U,
			round_up(gpu->fw[1]->size-4U,4096U))))
			return adreno_resource_error(gpu->dev,"DMA","SQE IOVA reservation",error);
	}
	return 0;
}
static int resources(adreno_platform*gpu){
	adreno_exec_config*cfg=&gpu->config;
	adreno_dt_binding*b=&gpu->binding;
	device*gmu=gpu->gmu->dev;
	const char*names[]={"gmu","cxo","axi","memnoc","ahb","hub","smmu_vote"};
	const char*downstream[]={"gmu_clk","cxo_clk","axi_clk","memnoc_clk","ahb_clk","hub_clk","smmu_vote_clk"};
	bool block=cfg->info->gmu==ADRENO_GMU_BLOCK;
	bool gen7=cfg->info->family>=ADRENO_7XX_GEN1;
	adreno_dt_level gx[15],cx[3];
	unsigned ng,nc;
	uint32_t soc=0;
	int error;
	if((error=map(gpu,gpu->dev,&b->gpu_regs,0U))||
		(error=map(gpu,gmu,&b->gmu_regs,1U))||
		(error=map(gpu,b->downstream&&cfg->info->binding->downstream_rscc?gpu->dev:gmu,&b->rscc,2U))||
		(error=map(gpu,gmu,&b->pdc,3U)))return error;
	if(!block&&(error=map(gpu,gmu,&b->pdc_seq,4U)))return error;
	cfg->mmio_count=block?4U:5U,cfg->chipid=cfg->info->gmu_chipid;
	cfg->rscc=cfg->mmio[2].offset/4U,cfg->pdc=cfg->mmio[3].offset/4U;
	if(!block)cfg->pdc_seq=cfg->mmio[4].offset/4U;
	cfg->gbif=cfg->info->gbif,cfg->gbif_count=cfg->info->gbif_count;
	gpu->clock_count=block?ARRAY_SIZE(names):4U;
	/* Downstream lists six clocks; GPUCC retains DEMET independently. */
	if(gen7&&b->downstream)gpu->clock_count=6U;
	for(unsigned i=0;i<gpu->clock_count;i++){
		const char*name=gen7&&i==6U?"demet":b->downstream?downstream[i]:names[i];
		gpu->clocks[i]=clk_get(gmu,name);
		if(!gpu->clocks[i])return adreno_resource_error(gmu,"clock",name,errno?:EPROBE_DEFER);
	}
	if(b->legacy||(gen7&&b->downstream)){
		uint32_t master,slave;
		gpu->cx_reg=regulator_get(gmu,"vddcx"),gpu->gx_reg=regulator_get(gmu,"vdd");
		if(!gpu->cx_reg)return adreno_resource_error(gmu,"regulator","vddcx",errno?:EPROBE_DEFER);
		if(!gpu->gx_reg)return adreno_resource_error(gmu,"regulator","vdd",errno?:EPROBE_DEFER);
		if(b->legacy){
			if((error=adreno_dt_legacy_bus(&gpu->dev->of,&master,&slave)))return error;
			gpu->bus=qcom_icc_get_legacy(gpu->dev,master,slave,"gpu-memory");
		}else gpu->bus=icc_get(gpu->dev,"gpu_icc_path");
	}else{
		gpu->cx=power_domain_get(gmu,"cx"),gpu->gx=power_domain_get(gmu,"gx");
		if(!gpu->cx)return adreno_resource_error(gmu,"power domain","cx",errno?:EPROBE_DEFER);
		if(!gpu->gx)return adreno_resource_error(gmu,"power domain","gx",errno?:EPROBE_DEFER);
		gpu->bus=icc_get(gpu->dev,b->downstream?"gpu_icc_path":"gfx-mem");
	}
	if(!gpu->bus)return adreno_resource_error(gpu->dev,"interconnect",
		b->legacy?"gpu-memory":b->downstream?"gpu_icc_path":"gfx-mem",errno?:EPROBE_DEFER);
	if(b->legacy){
		if((error=adreno_dt_legacy_levels(&gpu->dev->of,true,cfg->info->legacy_gx,gx,ARRAY_SIZE(gx),&ng))||
			(error=adreno_dt_legacy_levels(&gmu->of,false,cfg->info->legacy_cx,cx,ARRAY_SIZE(cx),&nc)))
			return adreno_resource_error(gpu->dev,"OPP","legacy GX/CX",error);
	}else{
		if(gen7&&b->downstream&&(error=qcom_smem_get_soc_code(&soc)))
			return adreno_resource_error(gpu->dev,"SoC","SMEM code",error);
		if((error=adreno_dt_levels(&gpu->dev->of,true,0U,soc,gx,ARRAY_SIZE(gx),&ng))||
			(error=adreno_dt_levels(&gmu->of,false,0U,0U,cx,ARRAY_SIZE(cx),&nc)))
			return adreno_resource_error(gpu->dev,"OPP","GX/CX",error);
	}
	if((error=adreno_levels(cfg->gx,ARRAY_SIZE(cfg->gx),&cfg->gx_count,true,false,gx,ng)))
		return adreno_resource_error(gpu->dev,"OPP","GX ARC votes",error);
	if((error=adreno_levels(cfg->cx,ARRAY_SIZE(cfg->cx),&cfg->cx_count,false,false,cx,nc)))
		return adreno_resource_error(gmu,"OPP","CX ARC votes",error);
	if((error=adreno_gmu_boot_rate(cfg->cx,cfg->cx_count,&gpu->boot_gmu_khz)))
		return adreno_resource_error(gmu,"OPP","GMU boot rate",error);
	if(block)gpu->boot_hub_khz=200000U;
	for(unsigned i=0;i<ng;i++)gpu->boot_bw=MAX(gpu->boot_bw,gx[i].bandwidth);
	if(gen7){
		if((error=adreno_bus_table(gpu,gx,ng)))
			return adreno_resource_error(gpu->dev,"OPP","interconnect bandwidth table",error);
	}else bandwidth(gpu);
	if((error=adreno_firmware_get(gpu,0U,cfg->info->firmware[ADRENO_FW_GMU]))||
		(error=adreno_firmware_get(gpu,1U,cfg->info->firmware[ADRENO_FW_SQE]))||
		(error=adreno_zap_resources(gpu)))return error;
	cfg->zap=gpu->zap_name!=NULL||gpu->zap_remote!=NULL;
	if((!block&&(!gpu->fw[0]->size||gpu->fw[0]->size>32768U||(gpu->fw[0]->size&3U)))||
		gpu->fw[1]->size<=4U||(gpu->fw[1]->size&3U)||gpu->fw[1]->size>SIZE_MAX-4096U)return EBADMSG;
	if((error=dma_set_mask_and_coherent(gpu->dev,block?UINT64_MAX:UINT32_MAX))||
		(error=dma_set_mask_and_coherent(gmu,block?UINT64_MAX:UINT32_MAX)))
		return adreno_resource_error(gpu->dev,"DMA","address mask",error);
	if((error=adreno_a6xx_reserve_iovas(gpu)))return error;
	#define ALLOC(d,m,n,f,p) do{if((error=adreno_allocate(gpu,d,&cfg->m,n,f,p)))\
		return adreno_resource_error(d,"DMA",#m,error);}while(0)
	if(block){
		ALLOC(gmu,hfi,16384U,0x61000000U,IOMMU_READ|IOMMU_WRITE);
		ALLOC(gmu,icache,0xffc000U,0x4000U,IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV);
		ALLOC(gmu,dummy,16384U,0x60000000U,IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV);
		ALLOC(gmu,debug,7U*4096U,0x60400000U,IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV);
		ALLOC(gmu,log,16384U,0x61010000U,IOMMU_READ|IOMMU_WRITE);
	}else{
		ALLOC(gmu,hfi,16384U,0x60010000U,IOMMU_READ|IOMMU_WRITE);
		ALLOC(gmu,debug,16384U,0x60020000U,IOMMU_READ|IOMMU_WRITE);
		ALLOC(gmu,log,16384U,0x60030000U,IOMMU_READ|IOMMU_WRITE);
	}
	ALLOC(gpu->dev,ring,32768U,0U,0U);
	ALLOC(gpu->dev,memstore,4096U,0U,0U);
	if(gen7)ALLOC(gpu->dev,pwrup,8192U,0U,0U);
	ALLOC(gpu->dev,sqe,round_up(gpu->fw[1]->size-4U,4096U),0x1000000U,IOMMU_READ);
	#undef ALLOC
	if(cfg->info->backend->paint){
		unsigned isa=cfg->info->backend->paint_isa;
		size_t size=round_up(adreno_paint_library_size(isa),4096U);
		if((error=adreno_allocate(gpu,gpu->dev,&gpu->shaders,size,0x3000000U,IOMMU_READ)))
			return adreno_resource_error(gpu->dev,"DMA","shaders",error);
		adreno_paint_library_copy(isa,gpu->shaders.cpu,gpu->shader_offsets);
	}
	if(!block){
		fdt tree=of_node_get_fdt(&gpu->dev->of);
		int index=tree?fdt_stringlist_search(tree,gpu->dev->of.node,"reg-names","cx_misc"):-1;
		uint64_t address=0,size=0;
		if(index>=0&&of_get_reg(&gpu->dev->of,(unsigned)index,&address,&size)&&size>=12U){
			adreno_dt_region region={.address=address,.size=size};
			gpu->cx_misc=adreno_region_map(gpu->dev,&region);
			if(gpu->cx_misc){
				gpu->cx_misc_size=(size_t)size;
				gpu->llc_slice=llcc_slice_getd(LLCC_GPU);
				gpu->htw_llc_slice=llcc_slice_getd(LLCC_GPUHTW);
			}
		}
	}
	memcpy(cfg->sqe.cpu,gpu->fw[1]->data+4U,gpu->fw[1]->size-4U);
	cfg->firmware=gpu->fw[0]->data,cfg->firmware_size=gpu->fw[0]->size;
	adreno_barrier();
	return 0;
}
static int power(void*context,bool on){
	adreno_platform*gpu=context;
	int error,first=0;
	if(on){
		if((error=cx_power(gpu,true)))return error;
		gpu->cx_on=true;
		if(!gpu->gx_reg){
			if((error=gx_power(gpu,true)))goto unwind;
			gpu->gx_on=true;
		}
		if((error=clk_set_rate(gpu->clocks[0],(uint64_t)gpu->boot_gmu_khz*1000U)))goto unwind;
		if(gpu->boot_hub_khz&&
			(error=clk_set_rate(gpu->clocks[5],(uint64_t)gpu->boot_hub_khz*1000U)))goto unwind;
		while(gpu->clocks_enabled<gpu->clock_count){
			if((error=clk_prepare_enable(gpu->clocks[gpu->clocks_enabled])))goto unwind;
			gpu->clocks_enabled++;
		}
		error=icc_set_bw(gpu->bus,0U,gpu->boot_bw);
		if(error)goto unwind;
		if(gpu->cx_misc&&(gpu->llc_slice||gpu->htw_llc_slice)){
			uint32_t cntl1=0;
			if(gpu->llc_slice&&!llcc_slice_activate(gpu->llc_slice)){
				uint32_t scid=(uint32_t)llcc_get_slice_id(gpu->llc_slice)&0x1fU;
				gpu->llc_on=true;
				cntl1|=scid|(scid<<5)|(scid<<10)|(scid<<15)|(scid<<20);
			}
			if(gpu->htw_llc_slice&&!llcc_slice_activate(gpu->htw_llc_slice)){
				uint32_t scid=(uint32_t)llcc_get_slice_id(gpu->htw_llc_slice)&0x1fU;
				gpu->htw_llc_on=true;
				cntl1|=scid<<25;
			}
			if(cntl1){
				uint32_t cntl0=mmio_read32((uint8_t*)gpu->cx_misc+4U);
				mmio_write32((uint8_t*)gpu->cx_misc+8U,cntl1);
				mmio_write32((uint8_t*)gpu->cx_misc+4U,(cntl0&~0xfU)|0x3U);
				adreno_barrier();
				dev_dbg(gpu->dev,"Adreno LLCC active gpu=%u htw=%u cntl0=%#x cntl1=%#x bw=%u",
					gpu->llc_on,gpu->htw_llc_on,
					mmio_read32((uint8_t*)gpu->cx_misc+4U),
					mmio_read32((uint8_t*)gpu->cx_misc+8U),gpu->boot_bw);
			}
		}
		return 0;
unwind:
		if(gpu->htw_llc_on){(void)llcc_slice_deactivate(gpu->htw_llc_slice);gpu->htw_llc_on=false;}
		if(gpu->llc_on){(void)llcc_slice_deactivate(gpu->llc_slice);gpu->llc_on=false;}
		(void)icc_set_bw(gpu->bus,0U,0U);
		while(gpu->clocks_enabled)clk_disable_unprepare(gpu->clocks[--gpu->clocks_enabled]);
		if(gpu->gx_on&&!gx_power(gpu,false))gpu->gx_on=false;
		if(gpu->cx_on&&!cx_power(gpu,false))gpu->cx_on=false;
		return error;
	}
	if(gpu->htw_llc_on){
		(void)llcc_slice_deactivate(gpu->htw_llc_slice);
		gpu->htw_llc_on=false;
	}
	if(gpu->llc_on){
		(void)llcc_slice_deactivate(gpu->llc_slice);
		gpu->llc_on=false;
	}
	if(gpu->gx_on){
		if((error=gx_power(gpu,false)))first=error;
		else gpu->gx_on=false;
	}
	if((error=icc_set_bw(gpu->bus,0U,0U))&&!first)first=error;
	while(gpu->clocks_enabled)clk_disable_unprepare(gpu->clocks[--gpu->clocks_enabled]);
	if(gpu->cx_on){
		error=cx_power(gpu,false);
		if(error&&!first)first=error;
		if(!error)gpu->cx_on=false;
	}
	return first;
}
static int reset(void*context){
	adreno_platform*gpu=context;
	uint32_t value;
	int error=adreno_read(&gpu->exec,A6_GMU_POWER,&value);
	if(error||value&BIT(6))return error;
	if(gpu->gx_reg){
		if(!gpu->gx_on){
			if((error=gx_power(gpu,true)))return error;
			gpu->gx_on=true;
		}
		if(!(error=gx_power(gpu,false)))gpu->gx_on=false;
		return error;
	}
	if((error=adreno_write(&gpu->exec,0x43U,1U)))return error;
	usleep(100U);
	return adreno_write(&gpu->exec,0x43U,0U);
}
const adreno_platform_ops adreno_gen6_platform_ops={
	.resources=resources,.power=power,.secure_init=adreno_native_aperture,.zap=adreno_native_zap,.reset=reset,
};
