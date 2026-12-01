/* SPDX-License-Identifier: GPL-2.0-only */
#include"exec.h"
#include<crc.h>

static int discard(void*context,unsigned region,size_t offset,const void*data,size_t size){
	(void)context;(void)region;(void)offset;(void)data;(void)size;
	return 0;
}
int adreno_block_memory_valid(const adreno_exec_config*cfg){
	if(!adreno_memory_valid(&cfg->hfi,16384U,4096U,true)||
		cfg->hfi.iova<0x60004000U||cfg->hfi.iova+cfg->hfi.size>0x80000000U||
		!adreno_memory_valid(&cfg->log,4096U,4096U,true)||cfg->log.size>256U*4096U||
		cfg->log.iova<0x60004000U||cfg->log.iova+cfg->log.size>0x80000000U||
		!adreno_memory_valid(&cfg->icache,0xffc000U,4096U,true)||cfg->icache.iova!=0x4000U||
		!adreno_memory_valid(&cfg->dummy,16384U,4096U,true)||cfg->dummy.iova!=0x60000000U||
		!adreno_memory_valid(&cfg->debug,7U*4096U,4096U,true)||cfg->debug.iova!=0x60400000U)
		return ERANGE;
	adreno_gmu_fw_region regions[]={
		{0U,16384U},{0x10004000U,16384U},{(uint32_t)cfg->icache.iova,cfg->icache.size},
		{(uint32_t)cfg->dummy.iova,cfg->dummy.size},{(uint32_t)cfg->debug.iova,cfg->debug.size},
	};
	return adreno_gmu_fw_load(cfg->firmware,cfg->firmware_size,regions,ARRAY_SIZE(regions),discard,NULL);
}

static int write_firmware(void*context,unsigned region,size_t offset,const void*data,size_t size){
	adreno_exec*exec=context;
	const adreno_exec_config*cfg=exec->config;
	const adreno_mem*memory[]={&cfg->icache,&cfg->dummy,&cfg->debug};
	if(region<2U){
		uint32_t reg=(region?AD_GMU_DTCM:AD_GMU_ITCM)+(uint32_t)(offset/4U),value;
		int error;
		for(size_t i=0;i<size;i+=4U){
			memcpy(&value,(const uint8_t*)data+i,4U);
			if((error=adreno_write(exec,reg+(uint32_t)(i/4U),value)))return error;
		}
		adreno_barrier();
		for(unsigned end=0;end<2U;end++){
			size_t i=end?size-4U:0U;
			uint32_t actual;
			memcpy(&value,(const uint8_t*)data+i,4U);
			if((error=adreno_read(exec,reg+(uint32_t)(i/4U),&actual)))return error;
			if(actual!=value){
				log_error("GMU TCM %#x read %#x instead of %#x",reg+(uint32_t)(i/4U),actual,value);
				return EIO;
			}
		}
	}else{
		if(region-2U>=ARRAY_SIZE(memory)||offset>memory[region-2U]->size||
			size>memory[region-2U]->size-offset)return ERANGE;
		void*dest=(uint8_t*)memory[region-2U]->cpu+offset;
		memcpy(dest,data,size);
		adreno_barrier();
		uint32_t expected=crc32(data,size),actual=crc32(dest,size);
		log_debug("GMU firmware region %u bytes %zu CRC %#x / %#x",region,size,actual,expected);
		if(actual!=expected)return EIO;
	}
	return 0;
}
int adreno_block_fw_load(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	adreno_gmu_fw_region regions[]={
		{0U,16384U},{0x10004000U,16384U},
		{(uint32_t)cfg->icache.iova,cfg->icache.size},
		{(uint32_t)cfg->dummy.iova,cfg->dummy.size},
		{(uint32_t)cfg->debug.iova,cfg->debug.size},
	};
	return adreno_gmu_fw_load(cfg->firmware,cfg->firmware_size,regions,
		ARRAY_SIZE(regions),write_firmware,exec);
}
int adreno_block_oob(adreno_exec*exec,bool on){
	int error;
	if((error=adreno_write(exec,AD_GMU_INTR_SET,on?BIT(30):BIT(31))))return error;
	if(on){
		if((error=adreno_poll(exec,AD_GMU_INTR_INFO,BIT(31),BIT(31),10U)))return error;
		if((error=adreno_write(exec,AD_GMU_INTR_CLR,BIT(31))))return error;
	}
	exec->oob=on;
	return 0;
}
int adreno_block_active(adreno_exec*exec,bool active){
	uint32_t vote[]={0U,1U,1U,0U};
	if(!exec||!exec->config||exec->config->gx_count<2U)return EINVAL;
	const adreno_exec_config*cfg=exec->config;
	if(active){
		vote[2]=cfg->gx_count-1U;
		if(cfg->bw_table&&cfg->bw_words>1U&&cfg->bw_table[1])vote[3]=cfg->bw_table[1]-1U;
	}
	int error=adreno_hfi_command(exec,30U,vote,ARRAY_SIZE(vote));
	if(!error&&active)exec->active_gx=vote[2],exec->active_bw=vote[3];
	return error;
}
