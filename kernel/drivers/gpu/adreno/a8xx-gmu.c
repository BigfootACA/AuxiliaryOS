/* SPDX-License-Identifier: GPL-2.0-only */

#include"exec.h"
#include<errno.h>
#include<string.h>
#include<crc.h>
#include<kernel/soc/iommu.h>

static int feature(adreno_exec*exec,unsigned id,bool enable){
	uint32_t msg[]={0U,id,enable?1U:0U,0U};
	return adreno_hfi_command(exec,11U,msg,ARRAY_SIZE(msg));
}

int adreno_gen8_active(adreno_exec*exec,bool active){
	uint32_t vote[]={0U,1U,1U,0U};
	if(!exec||!exec->config||exec->config->gx_count<2U)return EINVAL;
	const adreno_exec_config*cfg=exec->config;
	if(active){
		vote[2]=cfg->gx_count-1U;
		if(cfg->bw_table&&cfg->bw_words>1U&&cfg->bw_table[1])vote[3]=cfg->bw_table[1]-1U;
	}
	int error=adreno_hfi_command(exec,30U,vote,ARRAY_SIZE(vote));
	if(!active)log_debug("HFI id=30 ack_type=%u freq=%u bw=%u result=%d",
		vote[1],vote[2],vote[3],error);
	if(!error&&active)exec->active_gx=vote[2],exec->active_bw=vote[3];
	return error;
}
static int hfi_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	uint32_t table[7U+ARRAY_SIZE(cfg->gx)*3U+ARRAY_SIZE(cfg->cx)*2U]={0U,0U,1U};
	uint32_t start[]={0U},core[]={0U,0U};
	unsigned n=3U;
	int error;
	table[n++]=cfg->gx_count,table[n++]=3U;
	for(unsigned i=0;i<cfg->gx_count;i++){
		table[n++]=cfg->gx[i].vote;
		table[n++]=cfg->gx[i].dependency;
		table[n++]=cfg->gx[i].khz;
	}
	table[n++]=cfg->cx_count,table[n++]=2U;
	for(unsigned i=0;i<cfg->cx_count;i++)table[n++]=cfg->cx[i].vote,table[n++]=cfg->cx[i].khz;
	if((error=adreno_hfi_command(exec,15U,table,n))!=0)return error;
	if((error=adreno_hfi_command(exec,3U,cfg->bw_table,cfg->bw_words))!=0)return error;
	/* Single-ring mode does not use IFPC register restore or preemption. */
	if((error=feature(exec,9U,false))!=0)return error;
	if((error=adreno_hfi_command(exec,14U,core,ARRAY_SIZE(core)))!=0)return error;
	if((error=adreno_hfi_command(exec,10U,start,ARRAY_SIZE(start)))!=0)return error;
	error=adreno_gmu_active(exec,false);
	if(error==ETIMEDOUT){
		uint32_t status,busy;
		if(!adreno_read(exec,AD_RSCC_STATUS,&status)&&!adreno_read(exec,AD_RSCC_BUSY,&busy))
			log_error("GMU vote timeout RSCC status=%#x busy=%#x",status,busy);
	}
	/* Leave the command sequence free of table logging. */
	log_debug("HFI id=15 words=%u gx=%u cx=%u",n,cfg->gx_count,cfg->cx_count);
	for(unsigned i=0;i<cfg->gx_count;i++)
		log_debug("HFI GX[%u] vote=%#x dep=%#x kHz=%u",i,
			cfg->gx[i].vote,cfg->gx[i].dependency,cfg->gx[i].khz);
	for(unsigned i=0;i<cfg->cx_count;i++)
		log_debug("HFI CX[%u] vote=%#x kHz=%u",i,cfg->cx[i].vote,cfg->cx[i].khz);
	return error;
}

static int fw_write(void*context,unsigned region,size_t offset,const void*data,size_t size){
	adreno_exec*exec=context;
	const adreno_exec_config*cfg=exec->config;
	const adreno_mem*memory[]={&cfg->icache,&cfg->dummy,&cfg->debug};
	if(region<2U){
		uint32_t reg=(region?AD_GMU_DTCM:AD_GMU_ITCM)+(uint32_t)(offset/4U),value;
		int error;
		for(size_t i=0;i<size;i+=4U){
			memcpy(&value,(const uint8_t*)data+i,4U);
			if((error=adreno_write(exec,reg+(uint32_t)(i/4U),value))!=0)return error;
		}
		adreno_barrier();
		for(unsigned end=0;end<2U;end++){
			size_t i=end?size-4U:0U;
			uint32_t actual;
			memcpy(&value,(const uint8_t*)data+i,4U);
			if((error=adreno_read(exec,reg+(uint32_t)(i/4U),&actual))!=0)return error;
			if(actual!=value){
				log_error("GMU TCM %#x read %#x instead of %#x",reg+(uint32_t)(i/4U),actual,value);
				return EIO;
			}
		}
	}else{
		if(region-2U>=ARRAY_SIZE(memory)||offset>memory[region-2U]->size||size>memory[region-2U]->size-offset)return ERANGE;
		void*dest=(uint8_t*)memory[region-2U]->cpu+offset;
		memcpy(dest,data,size);
		adreno_barrier();
		uint32_t expected=crc32(data,size),actual=crc32(dest,size);
		log_debug("GMU firmware region %u bytes %zu CRC %#x / %#x",region,size,actual,expected);
		if(actual!=expected)return EIO;
	}
	return 0;
}

static void boot_state(adreno_exec*exec){
	const uint32_t regs[]={AD_GMU_RESET,AD_GMU_BOOT_CONFIG,AD_GMU_CONFIG,
		AD_GMU_ICACHE,AD_GMU_DCACHE,AD_GMU_SYS_BUS,
		AD_GMU_ITCM,AD_GMU_ITCM+1U,AD_GMU_DTCM+0xff7U,AD_GMU_DTCM+0xff8U,
		AD_GMU_NMI_CONTROL,AD_GMU_FW_BUSY,AD_GMU_AO_STATUS,AD_GMU_INTR_INFO,
		AD_GMU_PWR_STATUS,AD_GMU_BUSY,AD_GBIF_HALT,AD_GBIF_ACK};
	for(unsigned i=0;i<ARRAY_SIZE(regs);i++){
		uint32_t value;
		if(!adreno_read(exec,regs[i],&value))log_error("GMU boot register %#x = %#x",regs[i],value);
	}
	log_error("GMU icache word %#x; log words %#x %#x",
		*(volatile uint32_t*)exec->config->icache.cpu,
		((volatile uint32_t*)exec->config->log.cpu)[0],((volatile uint32_t*)exec->config->log.cpu)[1]);
}

int adreno_gen8_oob(adreno_exec*exec,bool on){
	int error;
	if((error=adreno_write(exec,AD_GMU_INTR_SET,on?BIT(30):BIT(31)))!=0)return error;
	if(on){
		if((error=adreno_poll(exec,AD_GMU_INTR_INFO,BIT(31),BIT(31),10U))!=0)return error;
		if((error=adreno_write(exec,AD_GMU_INTR_CLR,BIT(31)))!=0)return error;
	}
	exec->oob=on;
	return 0;
}

/*
 * After a kexec, before anything here is written: with the GMU held in
 * reset and the GX domain off neither can access memory, and nothing starts
 * them again but this driver. So they did not since the jump either, while
 * their context banks still pointed at the old system's tables.
 */
static void check_inherited(adreno_exec*exec){
	static bool checked;
	uint32_t reset=0,power=0;
	if(checked||!iommu_previous_system())return;
	checked=true;
	if(!adreno_read(exec,AD_GMU_RESET,&reset)&&!adreno_read(exec,AD_GMU_PWR_STATUS,&power)&&(reset&1U)&&(power&3U)==3U)
		log_info("the previous system left the GPU stopped");
	else{
		log_error("the previous system left the GPU running (GMU reset %#x, power %#x): what it accessed until now is unknown",reset,power);
		iommu_previous_left_running();
	}
}

int adreno_gen8_gmu_start(adreno_exec*exec){
	const adreno_exec_config*cfg=exec->config;
	adreno_gmu_fw_region regions[]={
		{0U,16384U},{0x10004000U,16384U},
		{(uint32_t)cfg->icache.iova,cfg->icache.size},
		{(uint32_t)cfg->dummy.iova,cfg->dummy.size},
		{(uint32_t)cfg->debug.iova,cfg->debug.size},
	};
	uint32_t version;
	int error;
	#define W(r,v) do{if((error=adreno_write(exec,r,v))!=0)return error;}while(0)
	check_inherited(exec);
	W(AD_GMU_FALNEXT,1U);
	W(AD_GMU_FAL,1U);
	/*
	 * A previous system (a kexec) can leave the RSC asleep, which this
	 * driver's own record does not know: ask the hardware. Asleep, the GMU
	 * boots but never acknowledges its first power vote.
	 */
	if(!exec->sleeping){
		uint32_t status;
		if((error=adreno_read(exec,AD_RSCC_STATUS,&status))!=0)return error;
		log_debug("GMU pre-boot RSCC status=%#x",status);
		exec->sleeping=(status&cfg->info->rscc_sleep)!=0;
	}
	if(exec->sleeping){
		W(AD_GMU_RSCC_REQ,BIT(1));
		if((error=adreno_poll(exec,AD_GMU_RSCC_ACK,BIT(1),BIT(1),10U))!=0)return error;
		if((error=adreno_poll(exec,AD_RSCC_BUSY,UINT32_MAX,0U,10U))!=0)return error;
		W(AD_GMU_RSCC_REQ,0U);
		exec->sleeping=false;
	}
	W(AD_GMU_RESET,1U);
	if((error=adreno_gmu_fw_load(cfg->firmware,cfg->firmware_size,regions,ARRAY_SIZE(regions),fw_write,exec))!=0)return error;
	if((error=adreno_hfi_init(&exec->hfi,cfg->hfi.cpu,cfg->hfi.size,cfg->hfi.iova,true))!=0)return error;
	W(AD_GMU_INIT_RESULT,0U);
	W(AD_GMU_BOOT_CONFIG,2U);
	W(AD_GMU_QTBL_ADDR,(uint32_t)cfg->hfi.iova);
	W(AD_GMU_QTBL_INFO,1U);
	W(AD_GMU_FENCE_RANGE,BIT(31)|(0x32U<<18)|0x8c0U);
	W(AD_GMU_CONFIG,0x4052U);
	W(AD_GMU_CHIPID,cfg->chipid);
	W(AD_GMU_LOG_INFO,(uint32_t)cfg->log.iova|((uint32_t)(cfg->log.size/4096U)-1U));
	/*
	 * The general registers survive the GMU reset: after a kexec they still
	 * hold the previous driver's virtual register bank address, which this
	 * IOMMU does not map, and its log write index. No bank, log from 0.
	 */
	W(AD_GMU_VRB,0U);
	W(AD_GMU_LOG_WPTR,0U);
	for(unsigned i=0;i<cfg->gbif_count;i++)W(cfg->gbif[i].reg,cfg->gbif[i].value);
	/* A retained GDSC can preserve the previous bus halt. */
	W(AD_GBIF_HALT,cfg->gbif_halt_clear);
	W(AD_GMU_SYS_BUS,1U);
	W(AD_GMU_ICACHE,1U);
	W(AD_GMU_DCACHE,1U);
	W(AD_GMU_AO_CLR,UINT32_MAX);
	W(AD_GMU_AO_MASK,UINT32_MAX&~(BIT(0)|BIT(3)|BIT(5)));
	W(AD_GMU_INTR_CLR,UINT32_MAX);
	W(AD_GMU_INTR_MASK,UINT32_MAX&~BIT(23));
	W(AD_GMU_LOG_WPTR,0U);
	adreno_barrier();
	if((error=adreno_read(exec,AD_GMU_DTCM+0xff8U,&version))!=0)return error;
	W(AD_GMU_RESET,0U);
	exec->firmware_started=true;
	if((error=adreno_poll(exec,AD_GMU_INIT_RESULT,version<=0x20010004U?UINT32_MAX:0x1ffU,
		version<=0x20010004U?0xbabefaceU:0x100U,100U))!=0){
		boot_state(exec);
		return error;
	}
	W(AD_GMU_HFI_INIT,1U);
	if((error=adreno_poll(exec,AD_GMU_HFI_STATUS,1U,1U,10U))!=0)return error;
	log_info("GMU firmware ready, HFI initialized");
	#undef W
	return hfi_start(exec);
}

static int halt_bus(adreno_exec*exec){
	int error;
	for(unsigned bit=0;bit<2U;bit++){
		if((error=adreno_write(exec,AD_GBIF_HALT,BIT(bit)))!=0)return error;
		if((error=adreno_poll(exec,AD_GBIF_ACK,BIT(bit),BIT(bit),10U))!=0)return error;
	}
	return adreno_write(exec,AD_GBIF_HALT,0U);
}
int adreno_gen8_gmu_stop(adreno_exec*exec,bool force){
	uint32_t slumber[]={0U,0U,0U},power=3U;
	int error=0,first=0;
	if(!exec->power_on)return 0;
	#define TRY(x) do{error=(x);if(error){if(!force)return error;if(!first)first=error;}}while(0)
	TRY(adreno_read(exec,AD_GMU_PWR_STATUS,&power));
	if(!(power&3U)){
		TRY(adreno_write(exec,AD_RBBM_INT_MASK,0U));
		if(force)TRY(adreno_write(exec,AD_CP_SQE_CNTL,3U));
	}
	if(exec->firmware_started&&!force){
		if(exec->oob&&(error=adreno_oob(exec,false))!=0)return error;
		if((error=adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U))!=0)return error;
		if((error=adreno_write(exec,AD_GMU_POWER_COUNTER,0U))!=0)return error;
		if((error=adreno_hfi_command(exec,33U,slumber,ARRAY_SIZE(slumber)))!=0)return error;
		if((error=adreno_poll(exec,AD_GMU_BUSY,BIT(23),0U,100U))!=0)return error;
	}
	TRY(adreno_write(exec,AD_GMU_KEEPALIVE,0U));
	TRY(adreno_write(exec,AD_GMU_INTR_MASK,UINT32_MAX));
	TRY(adreno_write(exec,AD_GMU_AO_MASK,UINT32_MAX));
	TRY(adreno_write(exec,AD_GMU_FENCE_CTRL,0U));
	TRY(adreno_write(exec,AD_GMU_RESET,1U));
	if(force)TRY(exec->config->ops->reset(exec->config->context));
	if(exec->firmware_started){
		TRY(adreno_write(exec,AD_GMU_RSCC_REQ,1U));
		uint32_t mask=exec->config->info->rscc_sleep;
		TRY(adreno_poll(exec,AD_RSCC_STATUS,mask,mask,10U));
		exec->sleeping=!error;
		TRY(adreno_write(exec,AD_GMU_RSCC_REQ,0U));
	}
	TRY(halt_bus(exec));
	TRY(adreno_poll(exec,AD_GMU_PWR_STATUS,3U,3U,10U));
	exec->firmware_started=false,exec->oob=false;
	#undef TRY
	return first;
}
