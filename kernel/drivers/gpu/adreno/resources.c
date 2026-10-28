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

static int firmware_get(adreno_platform*gpu,unsigned index,const char*name){
	char path[160];
	int error;
	if(snprintf(path,sizeof(path),strchr(name,'/')?"%s":"qcom/%s",name)>=(int)sizeof(path))return ENAMETOOLONG;
	error=request_firmware(&gpu->fw[index],path,gpu->dev);
	if(firmware_missing(error))error=request_firmware_in(&gpu->fw[index],QCOM_FIRMWARE_PARTITION_DIR,name,gpu->dev);
	return firmware_missing(error)?EPROBE_DEFER:error;
}
static int allocate(adreno_platform*gpu,device*dev,adreno_mem*mem,size_t size,uint64_t fixed,unsigned prot){
	adreno_allocation*allocation;
	uint64_t physical,last;
	int error;
	if(gpu->allocation_count>=ARRAY_SIZE(gpu->allocations))return E2BIG;
	if(size>dma_max_coherent_size(dev))return E2BIG;
	mem->cpu=dma_alloc_coherent(dev,size,&mem->iova);
	if(!mem->cpu)return errno?:ENOMEM;
	mem->size=size;
	allocation=&gpu->allocations[gpu->allocation_count++];
	*allocation=(adreno_allocation){.dev=dev,.memory=mem,.original=mem->iova,
		.prot=prot};
	if(!fixed||fixed==mem->iova)return prot?ENOTSUP:0;
	for(size_t off=0;off<size;off+=4096U)
		if(iommu_iova_to_phys_device(dev,fixed+off)!=UINT64_MAX)return EADDRINUSE;
	physical=iommu_iova_to_phys_device(dev,mem->iova);
	last=iommu_iova_to_phys_device(dev,mem->iova+size-1U);
	if(physical==UINT64_MAX||physical>UINT64_MAX-(size-1U)||last!=physical+size-1U)return ENOTSUP;
	if((error=iommu_map_device(dev,fixed,physical,size,allocation->prot))!=0)return error;
	mem->iova=fixed;
	allocation->alias=true;
	return 0;
}
static int free_allocations(adreno_platform*gpu){
	while(gpu->allocation_count){
		adreno_allocation*allocation=&gpu->allocations[gpu->allocation_count-1U];
		adreno_mem*memory=allocation->memory;
		int error;
		if(allocation->alias){
			size_t left=memory->size-allocation->retired;
			size_t retired=iommu_unmap_device(allocation->dev,memory->iova+allocation->retired,left);
			allocation->retired+=retired;
			if(retired!=left)return EIO;
			allocation->alias=false;
		}
		error=dma_free_coherent_checked(allocation->dev,memory->size,memory->cpu,allocation->original);
		if(error)return error;
		memzero(memory,sizeof(*memory));
		gpu->allocation_count--;
	}
	return 0;
}
static uint16_t le16(const uint8_t*bytes){return bytes[0]|((uint16_t)bytes[1]<<8);}
static uint32_t le32(const uint8_t*bytes){
	return bytes[0]|((uint32_t)bytes[1]<<8)|((uint32_t)bytes[2]<<16)|((uint32_t)bytes[3]<<24);
}
static int arc_vote(const char*primary,const char*secondary,uint32_t level,uint32_t*vote){
	const void*p,*s;
	size_t np,ns;
	unsigned pi,si=0;
	int error;
	if((error=qcom_cmd_db_read_aux_data(primary,&p,&np))!=0)return error;
	if((error=qcom_cmd_db_read_aux_data(secondary,&s,&ns))!=0)return error;
	if(!np||!ns||(np&1U)||(ns&1U)||np>512U||ns>512U)return EPROTO;
	for(pi=0;pi<np/2U;pi++)if(le16((const uint8_t*)p+pi*2U)>=level)break;
	if(pi==np/2U)return ERANGE;
	for(unsigned i=0;i<ns/2U;i++){
		uint16_t current=le16((const uint8_t*)s+i*2U);
		if(current)si=i;
		if(current>=level){si=i;break;}
	}
	*vote=((uint32_t)le16((const uint8_t*)p+pi*2U)<<16)|(si<<8)|pi;
	return 0;
}
int adreno_gmu_boot_rate(const adreno_level*table,unsigned count,uint32_t*khz){
	uint32_t minimum=0;
	if(!table||!khz)return EINVAL;
	for(unsigned i=0;i<count;i++)
		if(table[i].khz&&(!minimum||table[i].khz<minimum))minimum=table[i].khz;
	if(!minimum)return ENOENT;
	*khz=minimum;
	return 0;
}
static int levels(adreno_level*out,unsigned capacity,unsigned*count,bool gx,
	const adreno_dt_level*table,unsigned entries){
	int error;
	const void*unused;
	size_t length;
	const char*secondary="mx.lvl";
	*count=1U;
	out[0]=(adreno_level){.dependency=UINT32_MAX};
	if(gx&&!qcom_cmd_db_read_aux_data("gmxc.lvl",&unused,&length))secondary="gmxc.lvl";
	for(unsigned i=0;i<entries;i++){
		uint32_t level=table[i].level,vote,dependency;
		if(*count>=capacity)return E2BIG;
		if((error=arc_vote(gx?"gfx.lvl":"cx.lvl",gx?secondary:"mx.lvl",level,&vote))!=0)return error;
		if((error=arc_vote("mx.lvl","mx.lvl",level,&dependency))!=0)return error;
		out[(*count)++]=(adreno_level){.vote=vote,.dependency=0x0fffc0ffU|((dependency&255U)<<8),.khz=table[i].khz};
	}
	for(unsigned i=1U;i<*count;i++)for(unsigned j=i+1U;j<*count;j++)if(out[j].khz<out[i].khz){
		adreno_level swap=out[i];out[i]=out[j],out[j]=swap;
	}
	return *count>1U?0:EINVAL;
}
static int bus_table(adreno_platform*gpu,const adreno_dt_level*table,unsigned entries){
	static const struct{const char*name;unsigned width;bool fixed;}bcms[]={
		{"SH0",16U,false},{"MC0",4U,false},{"ACV",0U,true},
	};
	const void*aux[ARRAY_SIZE(bcms)];
	size_t length[ARRAY_SIZE(bcms)];
	uint32_t address[ARRAY_SIZE(bcms)],bandwidth[16]={0U};
	unsigned count=1U;
	int error;
	for(unsigned i=0;i<entries;i++){
		uint32_t peak=table[i].bandwidth;
		if(!peak||count>=ARRAY_SIZE(bandwidth))return E2BIG;
		bandwidth[count++]=peak;
	}
	if(count<2U)return ENOTSUP;
	for(unsigned i=1U;i<count;i++)for(unsigned j=i+1U;j<count;j++)if(bandwidth[j]<bandwidth[i]){
		uint32_t swap=bandwidth[i];bandwidth[i]=bandwidth[j],bandwidth[j]=swap;
	}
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
static int zap_resources(adreno_platform*gpu){
	fdt tree=of_node_get_fdt(&gpu->dev->of);
	of_node node;
	of_phandle_args args;
	uint64_t physical,size;
	int child=fdt_subnode_offset(tree,gpu->dev->of.node,"zap-shader"),error;
	if(child<0)return adreno_zap_override()[0]?ENOENT:0;
	node=(of_node){.fdt=&tree,.node=child};
	gpu->zap_name=of_read_string(&node,"firmware-name",NULL);
	if(!gpu->zap_name&&adreno_zap_override()[0])gpu->zap_name=strdup(adreno_zap_override());
	if(!gpu->zap_name)return 0;
	if((error=of_parse_phandle_with_fixed_args(&node,"memory-region",0,0,&args))!=0)return error;
	if(!of_get_reg(&args.node,0,&physical,&size)||!size||size>SIZE_MAX||physical>UINTN_MAX)return ERANGE;
	gpu->zap_memory=vmap_phys((uintn_t)physical,(size_t)size,MEM_RESERVED,(memory_map_flags){.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED});
	if(!gpu->zap_memory)return errno?:ENOMEM;
	if((error=qcom_scm_pas_context_init(&gpu->zap,gpu->dev,13U,physical,(size_t)size))!=0)return error;
	return firmware_get(gpu,3U,gpu->zap_name);
}
static void*region_map(device*dev,const adreno_dt_region*region){
	for(device_mem*res=dev->res;res;res=res->next){
		if(region->address<res->real||region->address-res->real>res->length)continue;
		uint64_t offset=region->address-res->real;
		if(region->size<=res->length-offset)return (void*)(uintptr_t)(res->base+offset);
	}
	return NULL;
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

int adreno_resources(adreno_platform*gpu){
	adreno_exec_config*cfg=&gpu->config;
	adreno_dt_binding*binding=&gpu->binding;
	adreno_dt_level gx[15],cx[3];
	unsigned ng,nc;
	uint32_t speed=0,soc=0;
	device*gmu=gpu->gmu->dev;
	const char*names[]={"ahb","gmu","cxo","memnoc","hub"};
	const char*downstream[]={"ahb_clk","gmu_clk","cxo_clk","memnoc_clk","hub_clk","axi_clk"};
	void*gpu_regs=region_map(gpu->dev,&binding->gpu_regs);
	void*gmu_regs=region_map(gmu,&binding->gmu_regs);
	void*rscc=region_map(binding->downstream?gpu->dev:gmu,&binding->rscc);
	int error;
	if(!gpu_regs||!gmu_regs||!rscc)return ERANGE;
	cfg->mmio[0]=(adreno_mmio){.base=gpu_regs,.size=binding->gpu_regs.size};
	cfg->mmio[1]=(adreno_mmio){.base=rscc,
		.offset=binding->rscc.address-binding->gpu_regs.address,.size=binding->rscc.size};
	cfg->mmio[2]=(adreno_mmio){.base=gmu_regs,
		.offset=binding->gmu_regs.address-binding->gpu_regs.address,.size=binding->gmu_regs.size};
	cfg->mmio_count=3U,cfg->chipid=0x8000100U;
	cfg->gbif_halt_clear=BIT(3);
	cfg->gbif=adreno_a830_gbif,cfg->gbif_count=ARRAY_SIZE(adreno_a830_gbif);
	gpu->boot_hub_khz=150000U;
	gpu->clock_count=binding->downstream?ARRAY_SIZE(downstream):ARRAY_SIZE(names);
	for(unsigned i=0;i<gpu->clock_count;i++){
		gpu->clocks[i]=clk_get(gmu,binding->downstream?downstream[i]:names[i]);
		if(!gpu->clocks[i])return errno?:EPROBE_DEFER;
	}
	const char*cx_name=binding->downstream&&
		fdt_stringlist_search(of_node_get_fdt(&gmu->of),gmu->of.node,"power-domain-names","gmu_cx")>=0?"gmu_cx":"cx";
	gpu->cx=power_domain_get(gmu,cx_name),gpu->gx=power_domain_get(gmu,"gx");
	if(!gpu->cx||!gpu->gx)return errno?:EPROBE_DEFER;
	gpu->bus=icc_get(gpu->dev,binding->downstream?"gpu_icc_path":"gfx-mem");
	if(!gpu->bus)return errno?:EPROBE_DEFER;
	if(binding->downstream){
		if((error=speed_bin(gpu->dev,&speed)))return error;
		error=qcom_smem_get_soc_code(&soc);
		if(error&&error!=ENOTSUP)return error;
		dev_info(gpu->dev,"GPU speed bin %#x SoC code %#x",speed,soc);
	}
	if((error=adreno_dt_levels(&gpu->dev->of,true,speed,soc,gx,ARRAY_SIZE(gx),&ng))||
		(error=adreno_dt_levels(&gmu->of,false,0,0,cx,ARRAY_SIZE(cx),&nc)))return error;
	if((error=levels(cfg->gx,ARRAY_SIZE(cfg->gx),&cfg->gx_count,true,gx,ng))||
		(error=levels(cfg->cx,ARRAY_SIZE(cfg->cx),&cfg->cx_count,false,cx,nc)))return error;
	if((error=adreno_gmu_boot_rate(cfg->cx,cfg->cx_count,&gpu->boot_gmu_khz)))return error;
	if((error=bus_table(gpu,gx,ng))!=0)return error;
	if((error=firmware_get(gpu,0U,"gen80000_gmu.bin"))!=0)return error;
	if((error=firmware_get(gpu,1U,"gen80000_sqe.fw"))!=0)return error;
	if((error=firmware_get(gpu,2U,"gen80000_aqe.fw"))!=0)return error;
	if((error=zap_resources(gpu))!=0)return error;
	cfg->zap=gpu->zap_name!=NULL;
	/* Firmware uses fixed GMU aliases; backing pages need not be DMA32. */
	if((error=dma_set_mask_and_coherent(gpu->dev,UINT64_MAX))||
		(error=dma_set_mask_and_coherent(gmu,UINT64_MAX)))return error;
	#define ALLOC(d,m,n,f,p) do{if((error=allocate(gpu,d,&cfg->m,n,f,p))!=0)return error;}while(0)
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
	if(cmdline_lookup("adreno_gfx2d")>=0){
		size_t size=round_up(adreno_paint_library_size(),4096U);
		if((error=allocate(gpu,gpu->dev,&gpu->shaders,size,0x3000000U,IOMMU_READ)))return error;
		adreno_paint_library_copy(gpu->shaders.cpu,gpu->shader_offsets);
	}
	memcpy(cfg->sqe.cpu,gpu->fw[1]->data+4U,gpu->fw[1]->size-4U);
	memcpy(cfg->aqe.cpu,gpu->fw[2]->data+4U,gpu->fw[2]->size-4U);
	dev_info(gpu->dev,"GPU ring %#llx SQE %#llx (PA %#llx) AQE %#llx (PA %#llx)",
		(unsigned long long)cfg->ring.iova,(unsigned long long)cfg->sqe.iova,
		(unsigned long long)iommu_iova_to_phys_device(gpu->dev,cfg->sqe.iova),
		(unsigned long long)cfg->aqe.iova,
		(unsigned long long)iommu_iova_to_phys_device(gpu->dev,cfg->aqe.iova));
	cfg->firmware=gpu->fw[0]->data,cfg->firmware_size=gpu->fw[0]->size;
	dev_info(gpu->dev,"GMU buffer CPU %p IOVA %#llx coherent %u FDT %u type %u",
		cfg->icache.cpu,(unsigned long long)cfg->icache.iova,(unsigned)dma_is_coherent(gmu),
		device_get_fdt_locked(gmu)!=NULL,(unsigned)gmu->driver->type);
	dev_info(gpu->dev,"GMU backing address %#llx",
		(unsigned long long)iommu_iova_to_phys_device(gmu,cfg->icache.iova));
	adreno_barrier();
	return 0;
}
int adreno_native_power(void*context,bool on){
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
			dev_info(gpu->dev,"GMU clock %"FMT_U64" Hz; hub clock %"FMT_U64" Hz",
				clk_get_rate(gpu->clocks[1]),clk_get_rate(gpu->clocks[4]));
			for(unsigned i=0;i<gpu->clock_count;i++)
				dev_info(gpu->dev,"clock %s enabled %d rate %"FMT_U64,
					gpu->clocks[i]->hw->name?:"unnamed",clk_is_enabled(gpu->clocks[i]),
					clk_get_rate(gpu->clocks[i]));
			clk clock={.hw=gpu->clocks[1]->hw};
			for(unsigned depth=0;clock.hw&&depth<8U;depth++){
				dev_info(gpu->dev,"clock %s enabled %d rate %"FMT_U64,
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
int adreno_native_secure(void*context){
	adreno_platform*gpu=context;
	unsigned bank,gmu_bank;
	int error=iommu_device_context_bank(gpu->dev,&bank);
	if(error)return error;
	if((error=iommu_device_context_bank(gpu->gmu->dev,&gmu_bank)))return error;
	dev_info(gpu->dev,"GPU context %u; GMU context %u",bank,gmu_bank);
	if((error=qcom_scm_set_gpu_smmu_aperture(bank)))return error;
	return qcom_scm_gpu_init_regs(QCOM_SCM_GPU_ALWAYS_EN_REQ|QCOM_SCM_GPU_TSENSE_EN_REQ);
}
int adreno_native_zap(void*context,bool on){
	adreno_platform*gpu=context;
	int error;
	if(!on)return qcom_scm_pas_shutdown(13U);
	error=qcom_mdt_pas_load(&gpu->zap,gpu->fw[3],gpu->zap_name,gpu->zap_memory,&gpu->zap_relocation);
	return error?:qcom_scm_pas_prepare_and_auth_reset(&gpu->zap);
}
int adreno_native_reset(void*context){
	adreno_platform*gpu=context;
	int error;
	if(!gpu->gx_on){
		if((error=power_domain_power_on(gpu->gx)))return error;
		gpu->gx_on=true;
	}
	return qcom_gxclkctl_force_off(gpu->gx);
}
int adreno_aliases_retire(adreno_platform*gpu){
	for(unsigned i=0;i<gpu->allocation_count;i++){
		adreno_allocation*a=&gpu->allocations[i];
		if(!a->alias)continue;
		size_t left=a->memory->size-a->retired;
		size_t done=iommu_unmap_device(a->dev,a->memory->iova+a->retired,left);
		a->retired+=done;
		if(done!=left)return EIO;
		a->alias=false;
	}
	return 0;
}
int adreno_aliases_restore(adreno_platform*gpu){
	for(unsigned i=0;i<gpu->allocation_count;i++){
		adreno_allocation*a=&gpu->allocations[i];
		if(!a->retired)continue;
		uint64_t physical=iommu_iova_to_phys_device(a->dev,a->original);
		if(physical==UINT64_MAX)return EFAULT;
		int error=iommu_map_device(a->dev,a->memory->iova,physical,a->retired,a->prot);
		if(error)return error;
		a->alias=true,a->retired=0U;
	}
	return 0;
}
int adreno_native_release(void*context){
	adreno_platform*gpu=context;
	for(unsigned i=0;i<gpu->allocation_count;i++)if(gpu->allocations[i].alias)return EBUSY;
	int error=dma_shutdown_unmap(gpu->dev);
	if(!error)error=dma_shutdown_unmap(gpu->gmu->dev);
	if(!error)error=iommu_handoff_release(gpu->dev);
	if(!error)error=iommu_handoff_release(gpu->gmu->dev);
	return error;
}
int adreno_resources_put(adreno_platform*gpu){
	int error;
	if(gpu->exec.power_on||gpu->exec.zap_on||gpu->cx_on||gpu->gx_on||gpu->clocks_enabled)return EBUSY;
	if((error=free_allocations(gpu)))return error;
	for(unsigned i=0;i<ARRAY_SIZE(gpu->fw);i++)if(gpu->fw[i])release_firmware(gpu->fw[i]),gpu->fw[i]=NULL;
	qcom_scm_pas_context_cleanup(&gpu->zap);
	if(gpu->zap_memory)vfree(gpu->zap_memory),gpu->zap_memory=NULL;
	free(gpu->zap_name),gpu->zap_name=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(gpu->clocks);i++)if(gpu->clocks[i])clk_put(gpu->clocks[i]),gpu->clocks[i]=NULL;
	if(gpu->cx)power_domain_put(gpu->cx),gpu->cx=NULL;
	if(gpu->gx)power_domain_put(gpu->gx),gpu->gx=NULL;
	if(gpu->bus)icc_put(gpu->bus),gpu->bus=NULL;
	return 0;
}
