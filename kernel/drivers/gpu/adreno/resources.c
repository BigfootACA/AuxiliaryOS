/* SPDX-License-Identifier: GPL-2.0-only */
#include"platform.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/soc/qcom/firmware.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>

int adreno_resource_error(device*dev,const char*kind,const char*name,int error){
	if(error==EPROBE_DEFER)dev_dbg(dev,"waiting for %s %s",kind,name);
	else dev_err(dev,"%s %s: %s",kind,name,strerror(error));
	return error;
}

static uint16_t le16(const uint8_t*bytes){return bytes[0]|((uint16_t)bytes[1]<<8);}
static int arc_vote(const char*primary,const char*secondary,uint32_t level,uint32_t*vote){
	const void*p,*s;
	size_t np,ns;
	unsigned pi,si=0;
	int error;
	if((error=qcom_cmd_db_read_aux_data(primary,&p,&np))!=0){
		log_debug("Adreno ARC %s: %s",primary,strerror(error));
		return error;
	}
	if((error=qcom_cmd_db_read_aux_data(secondary,&s,&ns))!=0){
		log_debug("Adreno ARC %s: %s",secondary,strerror(error));
		return error;
	}
	if(!np||!ns||(np&1U)||(ns&1U)||np>512U||ns>512U)return EPROTO;
	for(pi=0;pi<np/2U;pi++)if(le16((const uint8_t*)p+pi*2U)>=level)break;
	if(pi==np/2U){
		log_debug("Adreno ARC %s level %u unavailable in %zu entries",primary,level,np/2U);
		return ERANGE;
	}
	for(unsigned i=0;i<ns/2U;i++){
		uint16_t current=le16((const uint8_t*)s+i*2U);
		if(current)si=i;
		if(current>=level){si=i;break;}
	}
	*vote=((uint32_t)le16((const uint8_t*)p+pi*2U)<<16)|(si<<8)|pi;
	return 0;
}
int adreno_levels(adreno_level*out,unsigned capacity,unsigned*count,bool gx,bool dependencies,
	const adreno_dt_level*table,unsigned entries){
	int error;
	const void*unused;
	size_t length;
	const char*secondary="mx.lvl";
	*count=1U;
	out[0]=(adreno_level){.dependency=UINT32_MAX};
	if(gx&&!qcom_cmd_db_read_aux_data("gmxc.lvl",&unused,&length))secondary="gmxc.lvl";
	for(unsigned i=0;i<entries;i++){
		uint32_t level=table[i].level,vote,dependency=0U;
		if(*count>=capacity)return E2BIG;
		if((error=arc_vote(gx?"gfx.lvl":"cx.lvl",gx?secondary:"mx.lvl",level,&vote))!=0)return error;
		if(dependencies&&(error=arc_vote("mx.lvl","mx.lvl",level,&dependency))!=0)return error;
		out[(*count)++]=(adreno_level){.vote=vote,.dependency=dependencies?
			0x0fffc0ffU|((dependency&255U)<<8):UINT32_MAX,.khz=table[i].khz};
	}
	for(unsigned i=1U;i<*count;i++)for(unsigned j=i+1U;j<*count;j++)if(out[j].khz<out[i].khz){
		adreno_level swap=out[i];out[i]=out[j],out[j]=swap;
	}
	return *count>1U?0:EINVAL;
}
void*adreno_region_map(device*dev,const adreno_dt_region*region){
	for(device_mem*res=dev->res;res;res=res->next){
		if(region->address<res->real||region->address-res->real>res->length)continue;
		uint64_t offset=region->address-res->real;
		if(region->size<=res->length-offset)return (void*)(uintptr_t)(res->base+offset);
	}
	return NULL;
}
int adreno_zap_describe(const adreno_platform*gpu,const char*none_reason,char*buffer,size_t size){
	if(gpu->zap_remote)return snprintf(buffer,size,"own (zap remoteproc)");
	if(gpu->zap_name)return snprintf(buffer,size,"own (%s)",gpu->zap_name);
	if(gpu->zap_inherited)return snprintf(buffer,size,"inherited (zap-shader memory-region, no zap image)");
	return snprintf(buffer,size,"none (%s)",none_reason?:"no zap configured");
}
static void zap_classified(adreno_platform*gpu,const char*none_reason){
	char kind[96];
	adreno_zap_describe(gpu,none_reason,kind,sizeof(kind));
	dev_info(gpu->dev,"GPU zap: %s",kind);
}
int adreno_zap_resources(adreno_platform*gpu){
	fdt tree=of_node_get_fdt(&gpu->dev->of);
	of_node node;
	of_phandle_args args;
	uint64_t physical,size;
	int child=fdt_subnode_offset(tree,gpu->dev->of.node,"zap-shader"),error;
	if(child<0&&gpu->binding.legacy){
		if((error=adreno_dt_legacy_zap(&gpu->dev->of,&node))){
			if(error!=ENOENT||adreno_zap_override()[0])return error;
			zap_classified(gpu,"no zap-shader node");
			return 0;
		}
		device*owner=device_find_by_node(tree,node.node);
		if(!owner||owner->status!=DEVICE_STARTED)
			return adreno_resource_error(gpu->dev,"zap remoteproc",fdt_get_name(tree,node.node,NULL),EPROBE_DEFER);
		gpu->zap_remote=remoteproc_get_by_device(owner);
		if(!gpu->zap_remote)return adreno_resource_error(gpu->dev,"zap remoteproc",owner->id,EPROBE_DEFER);
		zap_classified(gpu,NULL);
		return 0;
	}
	if(child<0){
		if(adreno_zap_override()[0])return ENOENT;
		zap_classified(gpu,"no zap-shader node");
		return 0;
	}
	node=(of_node){.fdt=&tree,.node=child};
	gpu->zap_name=of_read_string(&node,"firmware-name",NULL);
	if(!gpu->zap_name&&adreno_zap_override()[0])gpu->zap_name=strdup(adreno_zap_override());
	if(!gpu->zap_name&&gpu->config.info->firmware[ADRENO_FW_ZAP])
		gpu->zap_name=strdup(gpu->config.info->firmware[ADRENO_FW_ZAP]);
	/* Without a zap image of its own, the zap a previous OS loaded keeps the region locked. */
	gpu->zap_inherited=gpu->zap_name==NULL;
	if(!gpu->zap_name){
		zap_classified(gpu,NULL);
		return 0;
	}
	if((error=of_parse_phandle_with_fixed_args(&node,"memory-region",0,0,&args))!=0)return error;
	if((error=of_reserved_memory_claim(&args.node))!=0)return error;
	if(!of_get_reg(&args.node,0,&physical,&size)||!size||size>SIZE_MAX||physical>UINTN_MAX)return ERANGE;
	gpu->zap_memory=vmap_phys((uintn_t)physical,(size_t)size,MEM_RESERVED,(memory_map_flags){.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED});
	if(!gpu->zap_memory)return errno?:ENOMEM;
	if((error=qcom_scm_pas_context_init(&gpu->zap,gpu->dev,13U,physical,(size_t)size))!=0)return error;
	if((error=adreno_firmware_get(gpu,3U,gpu->zap_name))==0)zap_classified(gpu,NULL);
	return error;
}
int adreno_native_aperture(void*context){
	adreno_platform*gpu=context;
	unsigned bank,gmu_bank;
	int error=iommu_device_context_bank(gpu->dev,&bank);
	if(error)return error;
	if((error=iommu_device_context_bank(gpu->gmu->dev,&gmu_bank)))return error;
	dev_dbg(gpu->dev,"GPU context %u; GMU context %u",bank,gmu_bank);
	error=qcom_scm_set_gpu_smmu_aperture(bank);
	if(!error)dev_dbg(gpu->dev,"GPU SMMU aperture configured");
	return error;
}
int adreno_native_secure(void*context){
	int error=adreno_native_aperture(context);
	if(error)return error;
	return qcom_scm_gpu_init_regs(QCOM_SCM_GPU_ALWAYS_EN_REQ|QCOM_SCM_GPU_TSENSE_EN_REQ);
}
static int zap_shutdown(adreno_platform*gpu){
	if(gpu->zap_remote)return remoteproc_shutdown(gpu->zap_remote);
	return gpu->pas_shutdown?gpu->pas_shutdown(13U):qcom_scm_pas_shutdown(13U);
}
int adreno_native_zap(void*context,bool on){
	adreno_platform*gpu=context;
	int error;
	if(!on){
		error=zap_shutdown(gpu);
		if(error)dev_warn(gpu->dev,"GPU zap release (PAS 13) failed: %s",strerror(error));
		else dev_dbg(gpu->dev,"GPU zap released (PAS 13)");
		return error;
	}
	if(gpu->exec.zap_on){
		if(!gpu->config.info->zap_resume)return 0;
		error=qcom_scm_set_remote_state(0U,13U);
		if(error)dev_warn(gpu->dev,"GPU zap resume (PAS 13) failed: %s",strerror(error));
		else dev_dbg(gpu->dev,"GPU zap resumed (PAS 13)");
		return error;
	}
	if(gpu->zap_remote)error=remoteproc_boot(gpu->zap_remote);
	else{
		error=qcom_mdt_pas_load(&gpu->zap,gpu->fw[3],gpu->zap_name,
			gpu->zap_memory,&gpu->zap_relocation);
		if(!error)error=qcom_scm_pas_prepare_and_auth_reset(&gpu->zap);
	}
	if(error)dev_warn(gpu->dev,"GPU zap load (PAS 13) failed: %s",strerror(error));
	else dev_dbg(gpu->dev,"GPU zap loaded (PAS 13)");
	return error;
}

/*
 * At the handoff, with the GPU powered off: the next OS loads its own zap
 * into the same region, which TZ keeps locked while PAS 13 is up. Shut down
 * the zap AuxOS loaded, then, once, the one a previous OS may have left when
 * AuxOS has no zap image of its own. Only SCM calls; the region is never
 * touched from the CPU. A failure warns and the handoff goes on.
 */
void adreno_handoff_zap(adreno_platform*gpu){
	bool attempted=false;
	int error,first=0;
	if(gpu->exec.zap_on){
		attempted=true;
		if((error=adreno_native_zap(gpu,false))!=0){
			dev_warn(gpu->dev,"GPU zap (PAS 13) still up at the handoff: %s",strerror(error));
			first=error;
		}else gpu->exec.zap_on=false;
	}
	if(gpu->zap_inherited){
		attempted=true;
		gpu->zap_inherited=false;
		error=zap_shutdown(gpu);
		dev_info(gpu->dev,"GPU zap left by the previous OS shut down (PAS 13): r=%d",error);
		if(error)dev_warn(gpu->dev,"GPU zap of the previous OS not shut down: %s (none may have been loaded)",strerror(error));
		if(!first)first=error;
	}
	device_handoff_report("gpu-zap",attempted,first);
}

static int firmware_get(const firmware**out,device*dev,const char*name){
	char path[160];
	int error;
	if(snprintf(path,sizeof(path),strchr(name,'/')?"%s":"qcom/%s",name)>=(int)sizeof(path))return ENAMETOOLONG;
	error=request_firmware(out,path,dev);
	if(firmware_missing(error))error=qcom_request_firmware_partitions(out,name,dev);
	if(!error)return 0;
	return adreno_firmware_unavailable(dev,name,error);
}
int adreno_firmware_unavailable(device*dev,const char*name,int error){
	if(!firmware_missing(error)&&error!=EPROBE_DEFER)return error;
	device_defer_supplier(dev,NULL,name);
	if(!firmware_storage_available())return EPROBE_DEFER;
	/* Missing firmware must not make detected hardware appear absent. */
	return ENOENT;
}

int adreno_firmware_check(device*dev,const adreno_info*info,char*missing,size_t size){
	int result=0;
	if(!size)return EINVAL;
	missing[0]=0;
	if(!firmware_root_available())return adreno_resource_error(dev,"firmware","root filesystem",EPROBE_DEFER);
	for(unsigned i=ADRENO_FW_GMU;i<=ADRENO_FW_AQE;i++){
		const firmware*fw=NULL;
		const char*name=info->firmware[i];
		if(!name)continue;
		int r=firmware_get(&fw,dev,name);
		release_firmware(fw);
		if(r==ENOENT||r==ENOTDIR){
			if(missing[0])strlcat(missing,", ",size);
			strlcat(missing,name,size);
			result=ENOENT;
		}else if(r)return adreno_resource_error(dev,"firmware",name,r);
	}
	return result;
}

int adreno_firmware_get(adreno_platform*gpu,unsigned index,const char*name){
	int error=firmware_get(&gpu->fw[index],gpu->dev,name);
	if(!error)dev_dbg(gpu->dev,"firmware %s loaded from %s (%zu bytes)",
		name,gpu->fw[index]->name,gpu->fw[index]->size);
	return error?adreno_resource_error(gpu->dev,"firmware",name,error):0;
}
int adreno_allocate(adreno_platform*gpu,device*dev,adreno_mem*mem,size_t size,uint64_t fixed,unsigned prot){
	adreno_allocation*allocation;
	uint64_t physical,last;
	int error;
	if(gpu->allocation_count>=ARRAY_SIZE(gpu->allocations))return E2BIG;
	if(size>dma_max_coherent_size(dev))return E2BIG;
	error=adreno_mem_alloc(dev,mem,size);
	allocation=&gpu->allocations[gpu->allocation_count];
	if(mem->cpu){
		*allocation=(adreno_allocation){.dev=dev,.memory=mem,.original=mem->iova,
			.prot=prot};
		gpu->allocation_count++;
	}
	if(error)return error;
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
int adreno_gmu_boot_rate(const adreno_level*table,unsigned count,uint32_t*khz){
	uint32_t minimum=0;
	if(!table||!khz)return EINVAL;
	for(unsigned i=0;i<count;i++)
		if(table[i].khz&&(!minimum||table[i].khz<minimum))minimum=table[i].khz;
	if(!minimum)return ENOENT;
	*khz=minimum;
	return 0;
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
	return error;
}
int adreno_resources_put(adreno_platform*gpu){
	int error;
	if(gpu->exec.power_on||gpu->exec.zap_on||gpu->cx_on||gpu->gx_on||gpu->clocks_enabled)return EBUSY;
	if((error=free_allocations(gpu)))return error;
	for(unsigned i=0;i<ARRAY_SIZE(gpu->fw);i++)if(gpu->fw[i])release_firmware(gpu->fw[i]),gpu->fw[i]=NULL;
	qcom_scm_pas_context_cleanup(&gpu->zap);
	if(gpu->zap_memory)vfree(gpu->zap_memory),gpu->zap_memory=NULL;
	if(gpu->zap_remote)remoteproc_put(gpu->zap_remote),gpu->zap_remote=NULL;
	free(gpu->zap_name),gpu->zap_name=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(gpu->clocks);i++)if(gpu->clocks[i])clk_put(gpu->clocks[i]),gpu->clocks[i]=NULL;
	if(gpu->cx)power_domain_put(gpu->cx),gpu->cx=NULL;
	if(gpu->gx)power_domain_put(gpu->gx),gpu->gx=NULL;
	if(gpu->cx_reg)regulator_put(gpu->cx_reg),gpu->cx_reg=NULL;
	if(gpu->gx_reg)regulator_put(gpu->gx_reg),gpu->gx_reg=NULL;
	if(gpu->bus)icc_put(gpu->bus),gpu->bus=NULL;
	if(gpu->llc_slice)llcc_slice_putd(gpu->llc_slice),gpu->llc_slice=NULL;
	if(gpu->htw_llc_slice)llcc_slice_putd(gpu->htw_llc_slice),gpu->htw_llc_slice=NULL;
	gpu->cx_misc=NULL,gpu->cx_misc_size=0;
	return 0;
}
