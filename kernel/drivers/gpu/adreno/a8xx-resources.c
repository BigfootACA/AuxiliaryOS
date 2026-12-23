/* SPDX-License-Identifier: GPL-2.0-only */

#include"platform.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/soc/qcom/gxclkctl.h>
#include<kernel/soc/qcom/smem.h>
#include<kernel/storage/eeprom.h>

extern int adreno_resource_error(device*dev,const char*kind,const char*name,int error);

static uint16_t le16(const uint8_t*bytes){return bytes[0]|((uint16_t)bytes[1]<<8);}
static uint32_t le32(const uint8_t*bytes){
	return bytes[0]|((uint32_t)bytes[1]<<8)|((uint32_t)bytes[2]<<16)|((uint32_t)bytes[3]<<24);
}
int adreno_bus_table(adreno_platform*gpu,const adreno_dt_level*table,unsigned entries){
	static const struct{const char*name;unsigned width;bool fixed;}bcms[]={
		{"SH0",16U,false},{"MC0",4U,false},{"ACV",0U,true},
	};
	const void*aux[ARRAY_SIZE(bcms)];
	size_t length[ARRAY_SIZE(bcms)];
	uint32_t address[ARRAY_SIZE(bcms)],bandwidth[16]={0U};
	static_assert(32U+(ARRAY_SIZE(bandwidth)-1U)*8U+ARRAY_SIZE(bcms)<=
		ARRAY_SIZE(gpu->bw_table),"Gen8 bandwidth rows fit in the HFI table");
	unsigned count=0U;
	int error;
	if((error=adreno_gen8_bandwidths(table,entries,bandwidth,ARRAY_SIZE(bandwidth),&count)))return error;
	for(unsigned i=0;i<ARRAY_SIZE(bcms);i++){
		if((error=qcom_cmd_db_read_addr(bcms[i].name,&address[i]))||
			(error=qcom_cmd_db_read_aux_data(bcms[i].name,&aux[i],&length[i])))return error;
		if(length[i]<8U||(!bcms[i].fixed&&
			(!le32(aux[i])||!le16((const uint8_t*)aux[i]+4U))))return EPROTO;
	}
	memzero(gpu->bw_table,sizeof(gpu->bw_table));
	gpu->bw_table[1]=count;
	gpu->bw_table[2]=1U;
	gpu->bw_table[3]=3U;
	gpu->bw_table[4]=1U;
	if((error=qcom_cmd_db_read_addr("CN0",&gpu->bw_table[6])))return error;
	gpu->bw_table[12]=0x40000000U;
	gpu->bw_table[18]=0x60000001U;
	for(unsigned i=0;i<ARRAY_SIZE(bcms);i++)gpu->bw_table[24U+i]=address[i];
	for(unsigned level=0;level<count;level++)for(unsigned i=0;i<ARRAY_SIZE(bcms);i++){
		bool commit=i+1U==ARRAY_SIZE(bcms)||((const uint8_t*)aux[i])[6]!=((const uint8_t*)aux[i+1U])[6];
		uint32_t value=commit?BIT(30):0U;
		if(commit)gpu->bw_table[5]|=BIT(i);
		if(bandwidth[level]){
			if(bcms[i].fixed)value|=BIT(29)|BIT(2);
			else{
				uint64_t peak=(uint64_t)bandwidth[level]*le16((const uint8_t*)aux[i]+4U)*1000U;
				peak/=bcms[i].width;
				peak/=le32(aux[i]);
				uint32_t vote=(uint32_t)MIN(0x3fffU,MAX(UINT64_C(1),peak));
				value|=BIT(29)|(vote<<14)|vote;
			}
		}
		gpu->bw_table[32U+level*8U+i]=value;
	}
	gpu->boot_bw=bandwidth[count-1U];
	gpu->config.bw_table=gpu->bw_table;
	gpu->config.bw_words=ARRAY_SIZE(gpu->bw_table);
	return 0;
}

int adreno_gen8_levels(adreno_platform*gpu,uint32_t speed,uint32_t soc){
	adreno_exec_config*cfg=&gpu->config;
	adreno_dt_level gx[18],cx[3];
	unsigned ng,nc;
	int error;
	if((error=adreno_dt_levels(&gpu->dev->of,true,speed,soc,gx,ARRAY_SIZE(gx),&ng))||
		(error=adreno_dt_levels(&gpu->gmu->dev->of,false,0,0,cx,ARRAY_SIZE(cx),&nc)))return error;
	if((error=adreno_levels(cfg->gx,ARRAY_SIZE(cfg->gx),&cfg->gx_count,true,true,gx,ng))||
		(error=adreno_levels(cfg->cx,ARRAY_SIZE(cfg->cx),&cfg->cx_count,false,true,cx,nc)))return error;
	if((error=adreno_gmu_boot_rate(cfg->cx,cfg->cx_count,&gpu->boot_gmu_khz)))return error;
	return adreno_bus_table(gpu,gx,ng);
}

static void trace_arc(const char*name){
	const void*data;
	size_t size;
	int error=qcom_cmd_db_read_aux_data(name,&data,&size);
	if(error){
		log_debug("Adreno ARC %s error=%d",name,error);
		return;
	}
	if(!size||size>512U||(size&1U))return;
	for(unsigned i=0;i<size/2U;i+=8U){
		char line[64]={0};
		unsigned n=0;
		for(unsigned j=i;j<i+8U&&j<size/2U;j++)
			n+=snprintf(line+n,sizeof(line)-n," %u",(unsigned)le16((const uint8_t*)data+2U*j));
		log_debug("Adreno ARC %s[%u]%s",name,i,line);
	}
}

static int speed_bin(device*dev,uint32_t*speed){
	nvmem_cell*cell;
	uint8_t*data;
	size_t length;
	int error=0;
	*speed=0;
	if(!of_read_bool(&dev->of,"nvmem-cells"))return 0;
	if(!(cell=nvmem_cell_get(dev,"speed_bin")))return errno?:EPROBE_DEFER;
	data=nvmem_cell_read(cell,&length);
	nvmem_cell_put(cell);
	if(!data)return errno?:EIO;
	if(!length||length>sizeof(*speed))error=EINVAL;
	else for(size_t i=0;i<length;i++)*speed|=(uint32_t)data[i]<<(i*8);
	free(data);
	return error;
}
static int resources(adreno_platform*gpu){
	adreno_exec_config*cfg=&gpu->config;
	adreno_dt_binding*binding=&gpu->binding;
	uint32_t speed=0,soc=0;
	device*gmu=gpu->gmu->dev;
	const char*names[]={"ahb","gmu","cxo","memnoc","hub"};
	const char*downstream[]={"ahb_clk","gmu_clk","cxo_clk","memnoc_clk","hub_clk","axi_clk"};
	static_assert(ARRAY_SIZE(names)<=ARRAY_SIZE(downstream),
		"Gen8 downstream clock names must retain the default clock prefix");
	void*gpu_regs=adreno_region_map(gpu->dev,&binding->gpu_regs);
	void*gmu_regs=adreno_region_map(gmu,&binding->gmu_regs);
	void*rscc=adreno_region_map(binding->downstream?gpu->dev:gmu,&binding->rscc);
	int error;
	if(!gpu_regs||!gmu_regs||!rscc)return ERANGE;
	cfg->mmio[0]=(adreno_mmio){.base=gpu_regs,.size=binding->gpu_regs.size};
	cfg->mmio[1]=(adreno_mmio){.base=rscc,
		.offset=binding->rscc.address-binding->gpu_regs.address,.size=binding->rscc.size};
	cfg->mmio[2]=(adreno_mmio){.base=gmu_regs,
		.offset=binding->gmu_regs.address-binding->gpu_regs.address,.size=binding->gmu_regs.size};
	cfg->mmio_count=3U,cfg->chipid=cfg->info->gmu_chipid;
	cfg->gbif_halt_clear=BIT(3);
	cfg->gbif=adreno_gen8_gbif,cfg->gbif_count=ARRAY_SIZE(adreno_gen8_gbif);
	gpu->boot_hub_khz=150000U;
	gpu->clock_count=binding->downstream&&cfg->info->family==ADRENO_8XX_GEN1?
		ARRAY_SIZE(downstream):ARRAY_SIZE(names);
	for(unsigned i=0;i<gpu->clock_count;i++){
		const char*name=binding->downstream?downstream[i]:names[i];
		gpu->clocks[i]=clk_get(gmu,name);
		if(!gpu->clocks[i])return adreno_resource_error(gmu,"clock",name,errno?:EPROBE_DEFER);
	}
	const char*cx_name=binding->downstream&&
		fdt_stringlist_search(of_node_get_fdt(&gmu->of),gmu->of.node,"power-domain-names","gmu_cx")>=0?"gmu_cx":"cx";
	gpu->cx=power_domain_get(gmu,cx_name);
	if(!gpu->cx)return adreno_resource_error(gmu,"power domain",cx_name,errno?:EPROBE_DEFER);
	gpu->gx=power_domain_get(gmu,"gx");
	if(!gpu->gx)return adreno_resource_error(gmu,"power domain","gx",errno?:EPROBE_DEFER);
	gpu->bus=icc_get(gpu->dev,binding->downstream?"gpu_icc_path":"gfx-mem");
	if(!gpu->bus)return adreno_resource_error(gpu->dev,"interconnect",
		binding->downstream?"gpu_icc_path":"gfx-mem",errno?:EPROBE_DEFER);
	if(binding->downstream){
		if((error=speed_bin(gpu->dev,&speed)))return error;
		error=qcom_smem_get_soc_code(&soc);
		if(error&&error!=ENOTSUP)return error;
		dev_dbg(gpu->dev,"GPU speed bin %#x SoC code %#x",speed,soc);
	}
	if((error=adreno_gen8_levels(gpu,speed,soc)))return error;
	trace_arc("gfx.lvl");
	trace_arc("gmxc.lvl");
	trace_arc("mx.lvl");
	trace_arc("cx.lvl");
	log_debug("HFI id=3 levels=%u CN0=%#x SH0=%#x MC0=%#x ACV=%#x bw0=%#x/%#x/%#x",
		gpu->bw_table[1],gpu->bw_table[6],gpu->bw_table[24],gpu->bw_table[25],
		gpu->bw_table[26],gpu->bw_table[32],gpu->bw_table[33],gpu->bw_table[34]);
	if((error=adreno_firmware_get(gpu,0U,cfg->info->firmware[ADRENO_FW_GMU]))!=0)return error;
	if((error=adreno_firmware_get(gpu,1U,cfg->info->firmware[ADRENO_FW_SQE]))!=0)return error;
	if((error=adreno_firmware_get(gpu,2U,cfg->info->firmware[ADRENO_FW_AQE]))!=0)return error;
	if((error=adreno_zap_resources(gpu))!=0)return error;
	cfg->zap=gpu->zap_name!=NULL;
	/* Firmware uses fixed GMU aliases; backing pages need not be DMA32. */
	if((error=dma_set_mask_and_coherent(gpu->dev,UINT64_MAX))||
		(error=dma_set_mask_and_coherent(gmu,UINT64_MAX)))
		return adreno_resource_error(gpu->dev,"DMA","address mask",error);
	#define ALLOC(d,m,n,f,p) do{if((error=adreno_allocate(gpu,d,&cfg->m,n,f,p))!=0)\
		return adreno_resource_error(d,"DMA",#m,error);}while(0)
	ALLOC(gmu,hfi,16384U,0x61000000U,IOMMU_READ|IOMMU_WRITE);
	ALLOC(gmu,icache,0xffc000U,0x4000U,IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV);
	ALLOC(gmu,dummy,16384U,0x60000000U,IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV);
	ALLOC(gmu,debug,7U*4096U,0x60400000U,IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV);
	ALLOC(gmu,log,16384U,0x61010000U,IOMMU_READ|IOMMU_WRITE);
	ALLOC(gpu->dev,ring,32768U,0U,0U);
	ALLOC(gpu->dev,memstore,4096U,0U,0U);
	ALLOC(gpu->dev,pwrup,8192U,0U,0U);
	if(gpu->fw[1]->size<=4U||gpu->fw[2]->size<=4U||
		(gpu->fw[1]->size&3U)||(gpu->fw[2]->size&3U)||
		gpu->fw[1]->size>SIZE_MAX-4096U||gpu->fw[2]->size>SIZE_MAX-4096U)return EBADMSG;
	/* Instruction fetches need executable aliases; ordinary DMA stays NX. */
	ALLOC(gpu->dev,sqe,round_up(gpu->fw[1]->size-4U,4096U),0x1000000U,IOMMU_READ);
	ALLOC(gpu->dev,aqe,round_up(gpu->fw[2]->size-4U,4096U),0x2000000U,IOMMU_READ);
	#undef ALLOC
	if(cfg->info->backend->paint){
		unsigned isa=cfg->info->backend->paint_isa;
		size_t size=round_up(adreno_paint_library_size(isa),4096U);
		if((error=adreno_allocate(gpu,gpu->dev,&gpu->shaders,size,0x3000000U,IOMMU_READ)))return error;
		adreno_paint_library_copy(isa,gpu->shaders.cpu,gpu->shader_offsets);
	}
	memcpy(cfg->sqe.cpu,gpu->fw[1]->data+4U,gpu->fw[1]->size-4U);
	memcpy(cfg->aqe.cpu,gpu->fw[2]->data+4U,gpu->fw[2]->size-4U);
	dev_dbg(gpu->dev,"GPU ring %#llx SQE %#llx (PA %#llx) AQE %#llx (PA %#llx)",
		(unsigned long long)cfg->ring.iova,(unsigned long long)cfg->sqe.iova,
		(unsigned long long)iommu_iova_to_phys_device(gpu->dev,cfg->sqe.iova),
		(unsigned long long)cfg->aqe.iova,
		(unsigned long long)iommu_iova_to_phys_device(gpu->dev,cfg->aqe.iova));
	cfg->firmware=gpu->fw[0]->data,cfg->firmware_size=gpu->fw[0]->size;
	dev_dbg(gpu->dev,"GMU buffer CPU %p IOVA %#llx coherent %u FDT %u type %u",
		cfg->icache.cpu,(unsigned long long)cfg->icache.iova,(unsigned)dma_is_coherent(gmu),
		device_get_fdt_locked(gmu)!=NULL,(unsigned)gmu->driver->type);
	dev_dbg(gpu->dev,"GMU backing address %#llx",
		(unsigned long long)iommu_iova_to_phys_device(gmu,cfg->icache.iova));
	adreno_barrier();
	return 0;
}
static int power(void*context,bool on){
	adreno_platform*gpu=context;
	int error,first=0;
	if(on){
		if(!gpu->cx_on){
			if((error=power_domain_power_on(gpu->cx)))return error;
			gpu->cx_on=true;
		}
		if((error=clk_set_rate(gpu->clocks[1],(uint64_t)gpu->boot_gmu_khz*1000U)))goto fail_gmu_rate;
		if((error=clk_set_rate(gpu->clocks[4],(uint64_t)gpu->boot_hub_khz*1000U)))goto fail_hub_rate;
		while(gpu->clocks_enabled<gpu->clock_count){
			if((error=clk_prepare_enable(gpu->clocks[gpu->clocks_enabled])))goto fail_enable;
			gpu->clocks_enabled++;
		}
		if(!(error=icc_set_bw(gpu->bus,0U,gpu->boot_bw))){
			dev_dbg(gpu->dev,"GMU clock %"FMT_U64" Hz; hub clock %"FMT_U64" Hz",
				clk_get_rate(gpu->clocks[1]),clk_get_rate(gpu->clocks[4]));
			for(unsigned i=0;i<gpu->clock_count;i++)
				dev_dbg(gpu->dev,"clock %s enabled %d rate %"FMT_U64,
					gpu->clocks[i]->hw->name?:"unnamed",clk_is_enabled(gpu->clocks[i]),
					clk_get_rate(gpu->clocks[i]));
			clk clock={.hw=gpu->clocks[1]->hw};
			for(unsigned depth=0;clock.hw&&depth<8U;depth++){
				dev_dbg(gpu->dev,"clock %s enabled %d rate %"FMT_U64,
					clock.hw->name?:"unnamed",clk_is_enabled(&clock),clk_get_rate(&clock));
				clock.hw=clk_get_parent(&clock);
			}
			return 0;
		}
		dev_err(gpu->dev,"icc vote: %s",strerror(error));
		goto unwind;
	fail_gmu_rate: dev_err(gpu->dev,"gmu clock rate: %s",strerror(error));goto unwind;
	fail_hub_rate: dev_err(gpu->dev,"hub clock rate: %s",strerror(error));goto unwind;
	fail_enable: dev_err(gpu->dev,"clock %u enable: %s",gpu->clocks_enabled,strerror(error));goto unwind;
unwind:
		(void)icc_set_bw(gpu->bus,0U,0U);
		while(gpu->clocks_enabled)clk_disable_unprepare(gpu->clocks[--gpu->clocks_enabled]);
		if(gpu->cx_on&&!power_domain_power_off(gpu->cx))gpu->cx_on=false;
		return error;
	}
	if(!gpu->gx_on){
		error=power_domain_power_on(gpu->gx);
		if(error)return error;
		gpu->gx_on=true;
	}
	if((error=qcom_gxclkctl_force_off(gpu->gx)))return error;
	error=power_domain_power_off(gpu->gx);
	if(!error)gpu->gx_on=false;
	else first=error;
	if((error=icc_set_bw(gpu->bus,0U,0U))&&!first)first=error;
	while(gpu->clocks_enabled)clk_disable_unprepare(gpu->clocks[--gpu->clocks_enabled]);
	if(gpu->cx_on){
		error=power_domain_power_off(gpu->cx);
		if(!error)gpu->cx_on=false;
		else if(!first)first=error;
	}
	return first;
}
static int reset(void*context){
	adreno_platform*gpu=context;
	int error;
	if(!gpu->gx_on){
		if((error=power_domain_power_on(gpu->gx)))return error;
		gpu->gx_on=true;
	}
	return qcom_gxclkctl_force_off(gpu->gx);
}
const adreno_platform_ops adreno_gen8_platform_ops={
	.resources=resources,.power=power,.secure_init=adreno_native_secure,.zap=adreno_native_zap,.reset=reset,
};
