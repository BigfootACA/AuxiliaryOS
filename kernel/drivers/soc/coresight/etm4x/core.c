/* SPDX-License-Identifier: GPL-2.0-only */

#include"etm4x.h"

spinlock etm4_work_lock=spinlock_initiator;
etm4_work_request etm4_work[ETM4_CPU_COUNT];

#define ETM4_UCI_ID(_id) \
	{ \
		.id=(_id), \
		.mask=0x000fffffU, \
		.devarch=ETM4_DEVARCH, \
		.devarch_mask=ETM4_DEVARCH_MASK, \
		.devtype=ETM4_DEVTYPE, \
	}

const amba_id etm4_ids[ETM4_ID_COUNT]={
	{
		.id=0x000bb95dU,
		.mask=0x000fffffU,
	},
	{
		.id=0x000bb95eU,
		.mask=0x000fffffU,
	},
	{
		.id=0x000bb95aU,
		.mask=0x000fffffU,
	},
	{
		.id=0x000bb959U,
		.mask=0x000fffffU,
	},
	ETM4_UCI_ID(0x000bb9daU),
	ETM4_UCI_ID(0x000bbd05U),
	ETM4_UCI_ID(0x000bbd0aU),
	ETM4_UCI_ID(0x000bbd0cU),
	ETM4_UCI_ID(0x000bbd41U),
	ETM4_UCI_ID(0x000f0205U),
	ETM4_UCI_ID(0x000f0211U),
	ETM4_UCI_ID(0x000bb802U),
	ETM4_UCI_ID(0x000bb803U),
	ETM4_UCI_ID(0x000bb805U),
	ETM4_UCI_ID(0x000bb804U),
	ETM4_UCI_ID(0x000bbd0dU),
	ETM4_UCI_ID(0x000cc0afU),
	ETM4_UCI_ID(0x000b6d01U),
	ETM4_UCI_ID(0x000b6d02U),
	{
		.id=0x00080000U,
		.mask=0x00080000U,
		.devarch=ETM4_DEVARCH,
		.devarch_mask=ETM4_DEVARCH_MASK,
		.devtype=ETM4_DEVTYPE,
	},
};

#define ETM4_SYSREG_READ_CASE(_offset,_register) \
	case _offset:__asm__ volatile("mrs %0, "#_register:"=r"(value));break
#define ETM4_SYSREG_WRITE_CASE(_offset,_register) \
	case _offset:__asm__ volatile("msr "#_register", %0"::"r"(wide):"memory");break

uint32_t etm4_read(coresight_etm4*etm,unsigned offset){
	uint64_t value=0;
	if(etm->access==ETM4_ACCESS_MMIO)
		return mmio_read32(etm->amba.base+offset);
#if defined(__aarch64__)
	switch(offset){
		ETM4_SYSREG_READ_CASE(TRCPRGCTLR,S2_1_C0_C1_0);
		ETM4_SYSREG_READ_CASE(TRCSTATR,S2_1_C0_C3_0);
		ETM4_SYSREG_READ_CASE(TRCCONFIGR,S2_1_C0_C4_0);
		ETM4_SYSREG_READ_CASE(TRCAUXCTLR,S2_1_C0_C6_0);
		ETM4_SYSREG_READ_CASE(TRCEVENTCTL0R,S2_1_C0_C8_0);
		ETM4_SYSREG_READ_CASE(TRCEVENTCTL1R,S2_1_C0_C9_0);
		ETM4_SYSREG_READ_CASE(TRCSTALLCTLR,S2_1_C0_C11_0);
		ETM4_SYSREG_READ_CASE(TRCTSCTLR,S2_1_C0_C12_0);
		ETM4_SYSREG_READ_CASE(TRCSYNCPR,S2_1_C0_C13_0);
		ETM4_SYSREG_READ_CASE(TRCCCCTLR,S2_1_C0_C14_0);
		ETM4_SYSREG_READ_CASE(TRCBBCTLR,S2_1_C0_C15_0);
		ETM4_SYSREG_READ_CASE(TRCTRACEIDR,S2_1_C0_C0_1);
		ETM4_SYSREG_READ_CASE(TRCVICTLR,S2_1_C0_C0_2);
		ETM4_SYSREG_READ_CASE(TRCVIIECTLR,S2_1_C0_C1_2);
		ETM4_SYSREG_READ_CASE(TRCVISSCTLR,S2_1_C0_C2_2);
		ETM4_SYSREG_READ_CASE(TRCOSLAR,S2_1_C1_C0_4);
		ETM4_SYSREG_READ_CASE(TRCIDR3,S2_1_C0_C11_7);
		ETM4_SYSREG_READ_CASE(TRCCLAIMSET,S2_1_C7_C8_6);
		ETM4_SYSREG_READ_CASE(TRCCLAIMCLR,S2_1_C7_C9_6);
		ETM4_SYSREG_READ_CASE(TRCDEVARCH,S2_1_C7_C15_6);
		default:break;
	}
#else
	(void)offset;
#endif
	return (uint32_t)value;
}

void etm4_write(coresight_etm4*etm,unsigned offset,uint32_t value){
	#if defined(__aarch64__)
	uint64_t wide=value;
	#endif
	if(etm->access==ETM4_ACCESS_MMIO){
		mmio_write32(etm->amba.base+offset,value);
		return;
	}
#if defined(__aarch64__)
	switch(offset){
		ETM4_SYSREG_WRITE_CASE(TRCPRGCTLR,S2_1_C0_C1_0);
		ETM4_SYSREG_WRITE_CASE(TRCCONFIGR,S2_1_C0_C4_0);
		ETM4_SYSREG_WRITE_CASE(TRCAUXCTLR,S2_1_C0_C6_0);
		ETM4_SYSREG_WRITE_CASE(TRCEVENTCTL0R,S2_1_C0_C8_0);
		ETM4_SYSREG_WRITE_CASE(TRCEVENTCTL1R,S2_1_C0_C9_0);
		ETM4_SYSREG_WRITE_CASE(TRCSTALLCTLR,S2_1_C0_C11_0);
		ETM4_SYSREG_WRITE_CASE(TRCTSCTLR,S2_1_C0_C12_0);
		ETM4_SYSREG_WRITE_CASE(TRCSYNCPR,S2_1_C0_C13_0);
		ETM4_SYSREG_WRITE_CASE(TRCCCCTLR,S2_1_C0_C14_0);
		ETM4_SYSREG_WRITE_CASE(TRCBBCTLR,S2_1_C0_C15_0);
		ETM4_SYSREG_WRITE_CASE(TRCTRACEIDR,S2_1_C0_C0_1);
		ETM4_SYSREG_WRITE_CASE(TRCVICTLR,S2_1_C0_C0_2);
		ETM4_SYSREG_WRITE_CASE(TRCVIIECTLR,S2_1_C0_C1_2);
		ETM4_SYSREG_WRITE_CASE(TRCVISSCTLR,S2_1_C0_C2_2);
		ETM4_SYSREG_WRITE_CASE(TRCOSLAR,S2_1_C1_C0_4);
		ETM4_SYSREG_WRITE_CASE(TRCCLAIMSET,S2_1_C7_C8_6);
		ETM4_SYSREG_WRITE_CASE(TRCCLAIMCLR,S2_1_C7_C9_6);
		default:return;
	}
	__asm__ volatile("isb":::"memory");
#else
	(void)offset;
	(void)value;
#endif
}

static uint64_t etm4_read_dfr0(void){
#if defined(__aarch64__)
	uint64_t value;
	__asm__ volatile("mrs %0, S3_0_C0_C5_0":"=r"(value));
	return value;
#else
	return 0;
#endif
}

static int etm4_identify(coresight_etm4*etm){
	uint32_t expected,devarch;
	if(etm->identified)return 0;
	if(etm->access==ETM4_ACCESS_MMIO)return EINVAL;
	if(!((etm4_read_dfr0()>>4)&0xfU))return ENODEV;
	devarch=etm4_read(etm,TRCDEVARCH);
	expected=etm->access==ETM4_ACCESS_ETE?ETE_DEVARCH:ETM4_DEVARCH;
	if((devarch&ETM4_DEVARCH_MASK)!=expected)return ENODEV;
	etm->idr3=etm4_read(etm,TRCIDR3);
	etm4_write(etm,TRCCLAIMCLR,2U);
	etm->identified=true;
	return 0;
}

static int etm4_power_get(coresight_etm4*etm){
	if(etm->access==ETM4_ACCESS_MMIO)return amba_device_power_get(&etm->amba);
	return 0;
}

static int etm4_power_put(coresight_etm4*etm){
	if(etm->access==ETM4_ACCESS_MMIO)return amba_device_power_put(&etm->amba);
	return 0;
}

static int etm4_claim_hw(coresight_etm4*etm){
	uint32_t tags;
	if(etm->access==ETM4_ACCESS_MMIO)
		return coresight_claim_device(etm->csdev);
	tags=etm4_read(etm,TRCCLAIMCLR)&3U;
	if(tags)return EBUSY;
	etm4_write(etm,TRCCLAIMSET,2U);
	if((etm4_read(etm,TRCCLAIMCLR)&3U)==2U)return 0;
	etm4_write(etm,TRCCLAIMCLR,2U);
	return EBUSY;
}

static void etm4_disclaim_hw(coresight_etm4*etm){
	if(etm->access==ETM4_ACCESS_MMIO){
		coresight_disclaim_device(etm->csdev);
		return;
	}
	etm4_write(etm,TRCCLAIMCLR,2U);
}

void etm4_unlock(coresight_etm4*etm){
	if(etm->access==ETM4_ACCESS_MMIO)coresight_unlock(etm->amba.base);
}

void etm4_lock(coresight_etm4*etm){
	if(etm->access==ETM4_ACCESS_MMIO)coresight_lock(etm->amba.base);
}

static int etm4_wait_bits(
	coresight_etm4*etm,unsigned offset,uint32_t mask,uint32_t value
){
	if(unlikely(!mask||(value&~mask)))return EINVAL;
	for(unsigned count=0;count<100000U;count++){
		if((etm4_read(etm,offset)&mask)==value)return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

bool etm4_property(device*dev,const char*name){
	fdt tree=of_node_get_fdt(&dev->of);
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL);
}

static int etm4_enable_hw(coresight_etm4*etm){
	uint32_t secure_exclude,vinst,value;
	int r;
	if(etm->access!=ETM4_ACCESS_MMIO&&
	(r=etm4_identify(etm))!=0)return r;
	if((r=etm4_power_get(etm))!=0)return r;
	if((r=etm4_claim_hw(etm))!=0)goto fail_power;
	etm4_unlock(etm);
	if(etm->access!=ETM4_ACCESS_ETE)etm4_write(etm,TRCOSLAR,0);
	etm4_write(etm,TRCPRGCTLR,0);
	mem_barrier();
	if((r=etm4_wait_bits(etm,TRCSTATR,TRCSTATR_IDLE,TRCSTATR_IDLE))!=0)goto fail_claim;
	secure_exclude=(etm->idr3>>16)&0xfU;
	vinst=TRCVICTLR_ALWAYS_ON|TRCVICTLR_STARTED|(secure_exclude<<16);
	etm4_write(etm,TRCCONFIGR,0);
	etm4_write(etm,TRCAUXCTLR,0);
	etm4_write(etm,TRCEVENTCTL0R,0);
	etm4_write(etm,TRCEVENTCTL1R,0);
	if(etm->idr3&BIT(26))etm4_write(etm,TRCSTALLCTLR,0);
	etm4_write(etm,TRCTSCTLR,0);
	if(!(etm->idr3&BIT(25)))etm4_write(etm,TRCSYNCPR,0xcU);
	etm4_write(etm,TRCCCCTLR,0);
	etm4_write(etm,TRCBBCTLR,0);
	etm4_write(etm,TRCTRACEIDR,etm->trace_id);
	etm4_write(etm,TRCVICTLR,vinst);
	etm4_write(etm,TRCVIIECTLR,0);
	etm4_write(etm,TRCVISSCTLR,0);
	if(etm->access==ETM4_ACCESS_MMIO&&!etm->skip_power_up){
		value=etm4_read(etm,TRCPDCR);
		etm4_write(etm,TRCPDCR,value|TRCPDCR_POWERUP);
	}
	mem_barrier();
	etm4_write(etm,TRCPRGCTLR,1);
	mem_barrier();
	if((r=etm4_wait_bits(etm,TRCSTATR,TRCSTATR_IDLE,0))!=0)goto fail_claim;
	etm4_lock(etm);
	return 0;

	fail_claim:
	etm4_write(etm,TRCPRGCTLR,0);
	etm4_lock(etm);
	etm4_disclaim_hw(etm);
	fail_power:
	etm4_power_put(etm);
	return r;
}

static int etm4_disable_hw(coresight_etm4*etm){
	uint32_t value;
	etm4_unlock(etm);
	etm4_write(etm,TRCPRGCTLR,0);
	mem_barrier();
	if(etm4_wait_bits(etm,TRCSTATR,TRCSTATR_PMSTABLE,TRCSTATR_PMSTABLE)!=0)
		dev_warn(etm->dev,"ETM4 did not reach PM stable state");
	if(etm->access==ETM4_ACCESS_MMIO&&!etm->skip_power_up){
		value=etm4_read(etm,TRCPDCR);
		etm4_write(etm,TRCPDCR,value&~TRCPDCR_POWERUP);
	}
	etm4_lock(etm);
	etm4_disclaim_hw(etm);
	return etm4_power_put(etm);
}

static int etm4_cpu_work(void*argument){
	cpu*processor=argument;
	etm4_work_request*request;
	coresight_etm4*etm;
	bool cancelled;
	int result,rollback=0;
	if(unlikely(!processor||processor->index>=ETM4_CPU_COUNT))return EINVAL;
	request=&etm4_work[processor->index];
	spinlock_lock(&etm4_work_lock);
	if(unlikely(!request->pending||!(etm=request->etm)||
	etm->processor!=processor)){
		spinlock_unlock(&etm4_work_lock);
		return EINVAL;
	}
	if(request->cancelled){
		request->result=ETIMEDOUT;
		mem_barrier();
		request->done=true;
		spinlock_unlock(&etm4_work_lock);
		return ETIMEDOUT;
	}
	spinlock_unlock(&etm4_work_lock);
	if(request->enable)result=etm4_enable_hw(etm);
	else result=etm4_disable_hw(etm);
	spinlock_lock(&etm4_work_lock);
	cancelled=request->cancelled;
	if(!cancelled){
		request->result=result;
		mem_barrier();
		request->done=true;
		spinlock_unlock(&etm4_work_lock);
		return result;
	}
	spinlock_unlock(&etm4_work_lock);
	if(!result){
		if(request->enable)rollback=etm4_disable_hw(etm);
		else rollback=etm4_enable_hw(etm);
	}
	else rollback=result;
	if(rollback){
		etm->faulted=true;
		mem_barrier();
		dev_err(etm->dev,"ETM4 timed-out work rollback failed: %s",strerror(rollback));
	}
	spinlock_lock(&etm4_work_lock);
	request->result=rollback?:ETIMEDOUT;
	mem_barrier();
	request->done=true;
	spinlock_unlock(&etm4_work_lock);
	return rollback?:ETIMEDOUT;
}

int etm4_run_on_cpu(coresight_etm4*etm,bool enable){
	etm4_work_request*request;
	cpu*current=cpu_get_current(),*target=etm->processor;
	uint64_t start;
	int result;
	if(unlikely(!target||target->status!=CPU_RUNNING))return ENODEV;
	if(current==target){
		if(enable)
			return etm4_enable_hw(etm);
		return etm4_disable_hw(etm);
	}
	if(unlikely(target->index>=ETM4_CPU_COUNT))return EOVERFLOW;
	request=&etm4_work[target->index];
	spinlock_lock(&etm4_work_lock);
	if(request->pending&&request->done)memzero(request,sizeof(*request));
	if(request->pending||target->todo){
		spinlock_unlock(&etm4_work_lock);
		cpu_send();
		return EBUSY;
	}
	*request=(etm4_work_request){
		.etm=etm,
		.enable=enable,
		.pending=true,
	};
	mem_barrier();
	target->todo=etm4_cpu_work;
	spinlock_unlock(&etm4_work_lock);
	sched_kick_cpu(target->index);
	start=timer_read_milliseconds();
	while(!request->done){
		if(timer_read_milliseconds()-start>=ETM4_WORK_TIMEOUT_MS){
			spinlock_lock(&etm4_work_lock);
			if(request->done){
				result=request->result;
				memzero(request,sizeof(*request));
				spinlock_unlock(&etm4_work_lock);
				return result;
			}
			request->cancelled=true;
			spinlock_unlock(&etm4_work_lock);
			return ETIMEDOUT;
		}
		cpu_relax();
	}
	spinlock_lock(&etm4_work_lock);
	result=request->result;
	memzero(request,sizeof(*request));
	spinlock_unlock(&etm4_work_lock);
	return result;
}

int etm4_source_enable(coresight_device*csdev){
	coresight_etm4*etm=coresight_get_private(csdev);
	int r=0;
	if(unlikely(!etm))return EINVAL;
	spinlock_lock(&etm->lock);
	if(etm->faulted){
		r=EIO;
		goto done;
	}
	if(etm->enable_refs==UINT_MAX){
		r=EOVERFLOW;
		goto done;
	}
	if(etm->enable_refs++==0&&(r=etm4_run_on_cpu(etm,true))!=0)
		etm->enable_refs--;
	done:
	spinlock_unlock(&etm->lock);
	return r;
}
