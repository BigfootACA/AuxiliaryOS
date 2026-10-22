/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm LLCC error detection and correction support. */

#define TAG "qcom-llcc-edac"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/asm.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/soc/qcom/llcc.h>
#include<kernel/task/wait-event.h>
#include<platform.h>

#define LLCC_EDAC_TRP_SYN_REGS             6U
#define LLCC_EDAC_DRP_SYN_REGS             8U
#define LLCC_EDAC_POLL_MS                   5000U

#define LLCC_EDAC_SB_ERROR                  BIT(0)
#define LLCC_EDAC_DB_ERROR                  BIT(1)
#define LLCC_EDAC_ERROR_MASK                (LLCC_EDAC_SB_ERROR|LLCC_EDAC_DB_ERROR)
#define LLCC_EDAC_CLEAR                     0x3U

#define LLCC_EDAC_SB_COUNT_MASK             (0xffU<<16)
#define LLCC_EDAC_SB_COUNT_SHIFT            16U
#define LLCC_EDAC_SB_WAYS_MASK              0xffffU
#define LLCC_EDAC_DB_COUNT_MASK             0x1fU
#define LLCC_EDAC_DB_WAYS_MASK              (0xffffU<<16)
#define LLCC_EDAC_DB_WAYS_SHIFT             16U

#define LLCC_EDAC_SB_THRESHOLD              (1U<<24)
#define LLCC_EDAC_TRP_INTERRUPT_ENABLE      0x3U
#define LLCC_EDAC_DRP_INTERRUPT_ENABLE      0x3U
#define LLCC_EDAC_CMN_TRP_ENABLE            BIT(0)
#define LLCC_EDAC_CMN_DRP_ENABLE            BIT(6)
#define LLCC_EDAC_CMN_ENABLE_MASK \
	(LLCC_EDAC_CMN_TRP_ENABLE|LLCC_EDAC_CMN_DRP_ENABLE)

typedef enum llcc_edac_error_type{
	LLCC_EDAC_DRP_CE,
	LLCC_EDAC_DRP_UE,
	LLCC_EDAC_TRP_CE,
	LLCC_EDAC_TRP_UE,
}llcc_edac_error_type;

typedef struct llcc_edac_error_regs{
	const char*name;
	uint32_t syndrome;
	uint32_t count_status;
	uint32_t ways_status;
	uint32_t count_mask;
	uint32_t ways_mask;
	unsigned syndrome_count;
	unsigned count_shift;
	unsigned ways_shift;
	bool uncorrectable;
}llcc_edac_error_regs;

typedef struct llcc_edac_register_range{
	uint32_t offset;
	size_t length;
}llcc_edac_register_range;

struct qcom_llcc_edac{
	device*dev;
	llcc_mmio_region banks[QCOM_LLCC_MAX_BANKS];
	llcc_mmio_region broadcast;
	const llcc_edac_reg_offset*offsets;
	size_t num_banks;
	task*poller;
	wait_queue poll_wait;
	spinlock state_lock;
	unsigned irq;
	irq_type irq_type;
	uint64_t corrected;
	uint64_t uncorrected;
	bool irq_registered;
	bool irq_configured;
	bool stopping;
};

static bool llcc_edac_region_has(const llcc_mmio_region*region,size_t offset,size_t length){
	return region&&region->base&&offset<=region->size&&
		length<=region->size-offset;
}

static int llcc_edac_read(const llcc_mmio_region*region,size_t offset,uint32_t*value){
	if(unlikely(!value||!llcc_edac_region_has(region,offset,sizeof(*value))))
		return ERANGE;
	*value=mmio_read32(region->base+offset);
	return 0;
}

static int llcc_edac_write(const llcc_mmio_region*region,size_t offset,uint32_t value){
	if(unlikely(!llcc_edac_region_has(region,offset,sizeof(value))))return ERANGE;
	mmio_write32(region->base+offset,value);
	return 0;
}

static int llcc_edac_update(const llcc_mmio_region*region,size_t offset,uint32_t mask,uint32_t value){
	uint32_t old;
	CHKRET(llcc_edac_read(region,offset,&old));
	return llcc_edac_write(region,offset,(old&~mask)|(value&mask));
}

static int llcc_edac_validate(qcom_llcc_edac*edac){
	const llcc_edac_reg_offset*o=edac->offsets;
	const llcc_edac_register_range bank_registers[]={
		{o->drp_interrupt_status,sizeof(uint32_t)},
		{o->drp_ecc_error_status0,sizeof(uint32_t)},
		{o->drp_ecc_error_status1,sizeof(uint32_t)},
		{o->drp_ecc_sb_err_syn0,LLCC_EDAC_DRP_SYN_REGS*sizeof(uint32_t)},
		{o->drp_ecc_db_err_syn0,LLCC_EDAC_DRP_SYN_REGS*sizeof(uint32_t)},
		{o->trp_interrupt_0_status,sizeof(uint32_t)},
		{o->trp_ecc_error_status0,sizeof(uint32_t)},
		{o->trp_ecc_error_status1,sizeof(uint32_t)},
		{o->trp_ecc_sb_err_syn0,LLCC_EDAC_TRP_SYN_REGS*sizeof(uint32_t)},
		{o->trp_ecc_db_err_syn0,LLCC_EDAC_TRP_SYN_REGS*sizeof(uint32_t)},
	};
	const uint32_t broadcast_registers[]={
		o->cmn_interrupt_0_enable,o->trp_interrupt_0_enable,
		o->drp_ecc_error_cfg,o->drp_interrupt_enable,
		o->drp_interrupt_clear,o->drp_ecc_error_cntr_clear,
		o->trp_interrupt_0_clear,o->trp_ecc_error_cntr_clear,
	};
	for(size_t bank=0;bank<edac->num_banks;bank++)
		for(size_t i=0;i<ARRAY_SIZE(bank_registers);i++)
			if(!llcc_edac_region_has(&edac->banks[bank],bank_registers[i].offset,bank_registers[i].length)){
				dev_warn(edac->dev,"LLCC EDAC bank %zu register %#x is outside MMIO",bank,bank_registers[i].offset);
				return ERANGE;
			}
	for(size_t i=0;i<ARRAY_SIZE(broadcast_registers);i++)
		if(!llcc_edac_region_has(&edac->broadcast,broadcast_registers[i],sizeof(uint32_t))){
			dev_warn(edac->dev,"LLCC EDAC broadcast register %#x is outside MMIO",broadcast_registers[i]);
			return ERANGE;
		}
	return 0;
}

static int llcc_edac_core_setup(qcom_llcc_edac*edac,bool interrupt_mode){
	const llcc_edac_reg_offset*o=edac->offsets;
	uint32_t common_enable=interrupt_mode?LLCC_EDAC_CMN_ENABLE_MASK:0;
	int r;
	r=llcc_edac_update(&edac->broadcast,o->trp_interrupt_0_enable,LLCC_EDAC_TRP_INTERRUPT_ENABLE,LLCC_EDAC_TRP_INTERRUPT_ENABLE);
	if(r)return r;
	r=llcc_edac_write(&edac->broadcast,o->drp_ecc_error_cfg,LLCC_EDAC_SB_THRESHOLD);
	if(r)return r;
	r=llcc_edac_write(&edac->broadcast,o->drp_interrupt_enable,LLCC_EDAC_DRP_INTERRUPT_ENABLE);
	if(r)return r;
	return llcc_edac_update(&edac->broadcast,o->cmn_interrupt_0_enable,LLCC_EDAC_CMN_ENABLE_MASK,common_enable);
}

static void llcc_edac_core_disable(qcom_llcc_edac*edac){
	const llcc_edac_reg_offset*o;
	if(!edac||edac->irq_configured)return;
	o=edac->offsets;
	(void)llcc_edac_update(&edac->broadcast,o->cmn_interrupt_0_enable,LLCC_EDAC_CMN_ENABLE_MASK,0);
	(void)llcc_edac_update(&edac->broadcast,o->trp_interrupt_0_enable,LLCC_EDAC_TRP_INTERRUPT_ENABLE,0);
	(void)llcc_edac_write(&edac->broadcast,o->drp_interrupt_enable,0);
}

static int llcc_edac_get_error_regs(qcom_llcc_edac*edac,llcc_edac_error_type type,llcc_edac_error_regs*regs){
	const llcc_edac_reg_offset*o=edac->offsets;
	if(unlikely(!regs))return EINVAL;
	*regs=(llcc_edac_error_regs){
		.count_mask=(type==LLCC_EDAC_DRP_CE||type==LLCC_EDAC_TRP_CE)?
			LLCC_EDAC_SB_COUNT_MASK:LLCC_EDAC_DB_COUNT_MASK,
		.ways_mask=(type==LLCC_EDAC_DRP_CE||type==LLCC_EDAC_TRP_CE)?
			LLCC_EDAC_SB_WAYS_MASK:LLCC_EDAC_DB_WAYS_MASK,
		.count_shift=(type==LLCC_EDAC_DRP_CE||type==LLCC_EDAC_TRP_CE)?
			LLCC_EDAC_SB_COUNT_SHIFT:0,
		.ways_shift=(type==LLCC_EDAC_DRP_UE||type==LLCC_EDAC_TRP_UE)?
			LLCC_EDAC_DB_WAYS_SHIFT:0,
		.uncorrectable=type==LLCC_EDAC_DRP_UE||type==LLCC_EDAC_TRP_UE,
	};
	switch(type){
		case LLCC_EDAC_DRP_CE:
			regs->name="Data RAM single-bit";
			regs->syndrome=o->drp_ecc_sb_err_syn0;
			regs->count_status=o->drp_ecc_error_status1;
			regs->ways_status=o->drp_ecc_error_status0;
			regs->syndrome_count=LLCC_EDAC_DRP_SYN_REGS;
			break;
		case LLCC_EDAC_DRP_UE:
			regs->name="Data RAM double-bit";
			regs->syndrome=o->drp_ecc_db_err_syn0;
			regs->count_status=o->drp_ecc_error_status1;
			regs->ways_status=o->drp_ecc_error_status0;
			regs->syndrome_count=LLCC_EDAC_DRP_SYN_REGS;
			break;
		case LLCC_EDAC_TRP_CE:
			regs->name="Tag RAM single-bit";
			regs->syndrome=o->trp_ecc_sb_err_syn0;
			regs->count_status=o->trp_ecc_error_status1;
			regs->ways_status=o->trp_ecc_error_status0;
			regs->syndrome_count=LLCC_EDAC_TRP_SYN_REGS;
			break;
		case LLCC_EDAC_TRP_UE:
			regs->name="Tag RAM double-bit";
			regs->syndrome=o->trp_ecc_db_err_syn0;
			regs->count_status=o->trp_ecc_error_status1;
			regs->ways_status=o->trp_ecc_error_status0;
			regs->syndrome_count=LLCC_EDAC_TRP_SYN_REGS;
			break;
		default:return EINVAL;
	}
	return 0;
}

static int llcc_edac_report(qcom_llcc_edac*edac,size_t bank,llcc_edac_error_type type){
	llcc_edac_error_regs regs;
	uint32_t value,count,ways;
	uint64_t total;
	int r;
	CHKRET(llcc_edac_get_error_regs(edac,type,&regs));
	for(unsigned i=0;i<regs.syndrome_count;i++){
		if((r=llcc_edac_read(&edac->banks[bank],regs.syndrome+4U*i,&value))!=0)return r;
		log_printf(LOG_CRITICAL,"%s: LLCC bank %zu %s syndrome%u = 0x%08x",edac->dev->id,bank,regs.name,i,value);
	}
	if((r=llcc_edac_read(&edac->banks[bank],regs.count_status,&value))!=0)return r;
	count=(value&regs.count_mask)>>regs.count_shift;
	if(!count)count=1;
	if((r=llcc_edac_read(&edac->banks[bank],regs.ways_status,&value))!=0)return r;
	ways=(value&regs.ways_mask)>>regs.ways_shift;
	total=regs.uncorrectable?
		__atomic_add_fetch(&edac->uncorrected,count,__ATOMIC_RELAXED):
		__atomic_add_fetch(&edac->corrected,count,__ATOMIC_RELAXED);
	log_printf(
		regs.uncorrectable?LOG_EMERG:LOG_WARNING,
		"%s: LLCC bank %zu %s ECC error, count %u, ways 0x%04x, total %llu",
		edac->dev->id,bank,regs.name,count,ways,(unsigned long long)total
	);
	return 0;
}

static int llcc_edac_clear(qcom_llcc_edac*edac,bool data_ram){
	const llcc_edac_reg_offset*o=edac->offsets;
	int r;
	if(data_ram){
		if((r=llcc_edac_write(&edac->broadcast,o->drp_interrupt_clear,LLCC_EDAC_CLEAR))!=0)return r;
		return llcc_edac_write(&edac->broadcast,o->drp_ecc_error_cntr_clear,LLCC_EDAC_CLEAR);
	}
	if((r=llcc_edac_write(&edac->broadcast,o->trp_interrupt_0_clear,LLCC_EDAC_CLEAR))!=0)return r;
	return llcc_edac_write(&edac->broadcast,o->trp_ecc_error_cntr_clear,LLCC_EDAC_CLEAR);
}

static bool llcc_edac_check_class(qcom_llcc_edac*edac,bool data_ram){
	const llcc_edac_reg_offset*o=edac->offsets;
	llcc_edac_error_type ce=data_ram?LLCC_EDAC_DRP_CE:LLCC_EDAC_TRP_CE;
	llcc_edac_error_type ue=data_ram?LLCC_EDAC_DRP_UE:LLCC_EDAC_TRP_UE;
	uint32_t status[QCOM_LLCC_MAX_BANKS]={0};
	uint32_t status_offset=data_ram?o->drp_interrupt_status:o->trp_interrupt_0_status;
	size_t first_ue=QCOM_LLCC_MAX_BANKS;
	bool handled=false;
	int r;
	for(size_t bank=0;bank<edac->num_banks;bank++){
		r=llcc_edac_read(&edac->banks[bank],status_offset,&status[bank]);
		if(r){
			dev_err(edac->dev,"failed to read LLCC EDAC bank %zu status: %s",bank,strerror(r));
			status[bank]=0;
		}else status[bank]&=LLCC_EDAC_ERROR_MASK;
	}
	for(size_t bank=0;bank<edac->num_banks;bank++){
		if(!status[bank])continue;
		handled=true;
		if((status[bank]&LLCC_EDAC_SB_ERROR)&&(r=llcc_edac_report(edac,bank,ce))!=0)
			dev_err(edac->dev,"failed to report LLCC bank %zu correctable error: %s",bank,strerror(r));
		if(status[bank]&LLCC_EDAC_DB_ERROR){
			if(first_ue==QCOM_LLCC_MAX_BANKS)first_ue=bank;
			if((r=llcc_edac_report(edac,bank,ue))!=0)
				dev_err(edac->dev,"failed to report LLCC bank %zu uncorrectable error: %s",bank,strerror(r));
		}
	}
	if(!handled)return false;
	if((r=llcc_edac_clear(edac,data_ram))!=0)
		dev_err(edac->dev,"failed to clear LLCC %s error status: %s",data_ram?"Data RAM":"Tag RAM",strerror(r));
	if(first_ue!=QCOM_LLCC_MAX_BANKS)
		panic("LLCC bank %zu uncorrectable %s ECC error",first_ue,data_ram?"Data RAM":"Tag RAM");
	return true;
}

static bool llcc_edac_check(qcom_llcc_edac*edac){
	bool handled=false;
	if(unlikely(!edac||__atomic_load_n(&edac->stopping,__ATOMIC_ACQUIRE)))
		return false;
	handled=llcc_edac_check_class(edac,true)||handled;
	handled=llcc_edac_check_class(edac,false)||handled;
	return handled;
}

static bool llcc_edac_irq(unsigned irq,void*arg){
	(void)irq;
	return llcc_edac_check(arg);
}

static bool llcc_edac_stopping(qcom_llcc_edac*edac){
	return __atomic_load_n(&edac->stopping,__ATOMIC_ACQUIRE);
}

static int llcc_edac_poll(void*arg){
	qcom_llcc_edac*edac=arg;
	while(!llcc_edac_stopping(edac)){
		/*
		 * A prepared wait, which a handoff freezes, as the watchdog's is,
		 * rather than a timed sched_handoff_wait in a loop; its time up is
		 * the usual way out, not an error.
		 */
		int r=wait_event_timeout(&edac->poll_wait,llcc_edac_stopping(edac),LLCC_EDAC_POLL_MS);
		if(llcc_edac_stopping(edac))break;
		// a wait that could not be had at all, as before the scheduler runs: not a spin
		if(r&&r!=ETIMEDOUT&&r!=EINTR)task_msleep(LLCC_EDAC_POLL_MS);
		(void)llcc_edac_check(edac);
	}
	return 0;
}

static int llcc_edac_start_poller(qcom_llcc_edac*edac){
	int r;
	edac->poller=task_create_kernel_ex("qcom-llcc-edac",llcc_edac_poll,edac,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!edac->poller))return errno?:ENOMEM;
	if((r=task_start(edac->poller))!=0){
		task_free(edac->poller),edac->poller=NULL;
		return r;
	}
	return 0;
}

int qcom_llcc_edac_register(
	device*dev,const llcc_mmio_region*banks,size_t num_banks,const llcc_mmio_region*broadcast,
	const llcc_edac_reg_offset*offsets,bool irq_configured,
	qcom_llcc_edac**result
){
	qcom_llcc_edac*edac;
	bool interrupt_mode=false;
	int irq_error,r;
	if(result)*result=NULL;
	if(unlikely(!dev||!banks||!broadcast||!offsets||!result||!num_banks||num_banks>QCOM_LLCC_MAX_BANKS))return EINVAL;
	edac=zalloc(sizeof(*edac));
	if(unlikely(!edac))return ENOMEM;
	edac->dev=dev,edac->broadcast=*broadcast,edac->offsets=offsets;
	edac->num_banks=num_banks,edac->irq_configured=irq_configured;
	for(size_t i=0;i<num_banks;i++)edac->banks[i]=banks[i];
	edac->poll_wait=(wait_queue)wait_queue_initiator("qcom-llcc-edac");
	spinlock_init(&edac->state_lock);
	if((r=llcc_edac_validate(edac))!=0)goto fail;
	irq_error=of_irq_get(&dev->of,0,&edac->irq,&edac->irq_type);
	if(!irq_error){
		r=irq_register(edac->irq,llcc_edac_irq,edac,"qcom-llcc-edac");
		if(!r){
			edac->irq_registered=true;
			if(edac->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(edac->irq,edac->irq_type))!=0&&r!=ENOTSUP){
				(void)irq_unregister_handler(edac->irq,llcc_edac_irq,edac);
				edac->irq_registered=false,irq_error=r;
			}else interrupt_mode=true;
		}else irq_error=r;
	}
	if(irq_error&&irq_error!=ENOENT)
		dev_warn(dev,"LLCC EDAC IRQ unavailable (%s), using polling",strerror(irq_error));
	if(!edac->irq_configured&&(r=llcc_edac_core_setup(edac,interrupt_mode))!=0)goto fail;
	if(interrupt_mode)irq_enable(edac->irq);
	else if((r=llcc_edac_start_poller(edac))!=0)goto fail;
	*result=edac;
	dev_info(dev,"LLCC EDAC enabled for %zu banks in %s mode",num_banks,interrupt_mode?"interrupt":"polling");
	return 0;
fail:
	llcc_edac_core_disable(edac);
	if(edac->irq_registered)
		(void)irq_unregister_handler(edac->irq,llcc_edac_irq,edac);
	free(edac);
	return r;
}

void qcom_llcc_edac_unregister(qcom_llcc_edac*edac){
	task*poller;
	uintn_t flags;
	if(!edac)return;
	flags=spinlock_lock_irqsave(&edac->state_lock);
	__atomic_store_n(&edac->stopping,true,__ATOMIC_RELEASE);
	poller=edac->poller;
	(void)wait_queue_wake_all(&edac->poll_wait);
	spinlock_unlock_irqrestore(&edac->state_lock,flags);
	if(poller)(void)task_join(poller,NULL);
	llcc_edac_core_disable(edac);
	if(edac->irq_registered)
		(void)irq_unregister_handler(edac->irq,llcc_edac_irq,edac);
	free(edac);
}
