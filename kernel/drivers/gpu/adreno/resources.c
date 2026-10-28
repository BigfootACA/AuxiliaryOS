/* SPDX-License-Identifier: GPL-2.0-only */
#include"platform.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/fault.h>
#include<kernel/mm/memory.h>

int adreno_firmware_get(adreno_platform*gpu,unsigned index,const char*name){
	char path[160];
	int error;
	if(snprintf(path,sizeof(path),strchr(name,'/')?"%s":"qcom/%s",name)>=(int)sizeof(path))return ENAMETOOLONG;
	error=request_firmware(&gpu->fw[index],path,gpu->dev);
	if(firmware_missing(error))error=request_firmware_in(&gpu->fw[index],QCOM_FIRMWARE_PARTITION_DIR,name,gpu->dev);
	return firmware_missing(error)?EPROBE_DEFER:error;
}
int adreno_allocate(adreno_platform*gpu,device*dev,adreno_mem*mem,size_t size,uint64_t fixed,unsigned prot){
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
