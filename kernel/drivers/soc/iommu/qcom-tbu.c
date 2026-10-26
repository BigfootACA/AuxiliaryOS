/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm SMMU-500 Translation Buffer Unit discovery and resource lifetime.
 */

#define TAG "qcom-tbu"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/interconnect.h>
#include<kernel/soc/clock.h>
#include<kernel/power/regulator.h>
#include<kernel/time/timer.h>
#include<platform.h>

#include"arm-smmu/arm-smmu.h"
#include"qcom-tbu.h"
#include"qcom-qtb500.h"

#define QCOM_TBU_DEBUG_REGISTER_SIZE 0x38U
#define QCOM_TBU_STREAM_IDS          65536U
#define QCOM_TBU_TIMEOUT_US          100U
#define QCOM_TBU_FALLBACK_POLLS      100000U

#define QCOM_TBU_AXUSER_REG          0x30U
#define QCOM_TBU_AXUSER_CDMID        (UINT64_C(0xff)<<36)
#define QCOM_TBU_PAR_REG             0x28U
#define QCOM_TBU_PAR_FAULT           BIT(0)
#define QCOM_TBU_PAR_PA              UINT64_C(0x0000fffffffff000)
#define QCOM_TBU_SID_HALT_REG        0x00U
#define QCOM_TBU_SID_HALT            BIT(16)
#define QCOM_TBU_SID_MASK            0x3ffU
#define QCOM_TBU_STATUS_REG          0x20U
#define QCOM_TBU_STATUS_HALT_ACK     BIT(1)
#define QCOM_TBU_STATUS_ATOS_RUNNING BIT(0)
#define QCOM_TBU_TRANSACTION_REG     0x18U
#define QCOM_TBU_TRANSACTION_VALUE   ((UINT64_C(0xf)<<2)|(UINT64_C(3)<<6)|BIT(0))
#define QCOM_TBU_VA_REG              0x08U

typedef struct qcom_tbu qcom_tbu;
struct qcom_tbu{
	device*dev;
	arm_smmu_hw*smmu;
	uint8_t*base;
	size_t size;
	uint32_t sid_base;
	uint32_t sid_count;
	clk*clock;
	icc_path*path;
	regulator**regulators;
	unsigned regulator_count;
	unsigned regulator_enabled;
	qcom_tbu*next;
	spinlock halt_lock;
	unsigned users;
	unsigned halt_count;
	unsigned ports;
	bool qtb;
	bool no_halt;
	bool registered;
	bool removing;
	bool clock_enabled;
	bool path_voted;
};

static spinlock qcom_tbu_lock=spinlock_initiator;
static spinlock qcom_tbu_atos_lock=spinlock_initiator;
static qcom_tbu*qcom_tbus;

static bool qcom_tbu_has_property(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static bool qcom_tbu_ranges_overlap(const qcom_tbu*a,const qcom_tbu*b){
	uint32_t a_end=a->sid_base+a->sid_count;
	uint32_t b_end=b->sid_base+b->sid_count;
	return a->smmu==b->smmu&&a->sid_base<b_end&&b->sid_base<a_end;
}

static int qcom_tbu_register(qcom_tbu*tbu){
	qcom_tbu*it;
	int r=0;
	if(unlikely(!tbu||!tbu->dev||!tbu->smmu||!tbu->smmu->dev))return EINVAL;
	spinlock_lock(&qcom_tbu_lock);
	if(tbu->registered||tbu->removing)r=EEXIST;
	else if(tbu->smmu->dev->status!=DEVICE_STARTED||!tbu->smmu->configured)r=EPROBE_DEFER;
	else{
		for(it=qcom_tbus;it;it=it->next)
			if(it==tbu||it->dev==tbu->dev||qcom_tbu_ranges_overlap(it,tbu))break;
		if(it)r=EEXIST;
		else{
			tbu->next=qcom_tbus;
			qcom_tbus=tbu;
			tbu->registered=true;
		}
	}
	spinlock_unlock(&qcom_tbu_lock);
	return r;
}

static int qcom_tbu_begin_unregister(qcom_tbu*tbu){
	int r;
	spinlock_lock(&qcom_tbu_lock);
	if(!tbu->registered)r=ENOENT;
	else if(tbu->removing||tbu->users)r=EBUSY;
	else tbu->removing=true,r=0;
	spinlock_unlock(&qcom_tbu_lock);
	return r;
}

static void qcom_tbu_cancel_unregister(qcom_tbu*tbu){
	spinlock_lock(&qcom_tbu_lock);
	if(tbu->registered)tbu->removing=false;
	spinlock_unlock(&qcom_tbu_lock);
}

static void qcom_tbu_finish_unregister(qcom_tbu*tbu){
	qcom_tbu**at;
	spinlock_lock(&qcom_tbu_lock);
	for(at=&qcom_tbus;*at&&*at!=tbu;at=&(*at)->next);
	if(*at)*at=tbu->next;
	tbu->next=NULL;
	tbu->registered=false;
	tbu->removing=false;
	spinlock_unlock(&qcom_tbu_lock);
}

static int qcom_tbu_power_on(qcom_tbu*tbu){
	int cleanup,r;
	for(;tbu->regulator_enabled<tbu->regulator_count;tbu->regulator_enabled++)
		if((r=regulator_enable(tbu->regulators[tbu->regulator_enabled]))!=0)goto fail;
	if(tbu->path){
		if((r=icc_set_bw(tbu->path,0,UINT32_MAX))!=0)goto fail;
		tbu->path_voted=true;
	}
	if(tbu->clock){
		if((r=clk_prepare_enable(tbu->clock))!=0){
			if(tbu->path_voted&&icc_set_bw(tbu->path,0,0)==0)tbu->path_voted=false;
			goto fail;
		}
		tbu->clock_enabled=true;
	}
	return 0;
fail:
	while(tbu->regulator_enabled){
		cleanup=regulator_disable(tbu->regulators[tbu->regulator_enabled-1U]);
		if(cleanup)break;
		tbu->regulator_enabled--;
	}
	return r;
}

static int qcom_tbu_power_off(qcom_tbu*tbu){
	int first=0,r;
	if(tbu->clock_enabled){
		clk_disable_unprepare(tbu->clock);
		tbu->clock_enabled=false;
	}
	if(tbu->path_voted){
		if((r=icc_set_bw(tbu->path,0,0))!=0)first=r;
		else tbu->path_voted=false;
	}
	while(tbu->regulator_enabled){
		r=regulator_disable(tbu->regulators[tbu->regulator_enabled-1U]);
		if(r){
			if(!first)first=r;
			break;
		}
		tbu->regulator_enabled--;
	}
	return first;
}

static void qcom_tbu_release(qcom_tbu*tbu){
	if(!tbu)return;
	if(tbu->clock_enabled){
		clk_disable_unprepare(tbu->clock);
		tbu->clock_enabled=false;
	}
	if(tbu->path_voted){
		(void)icc_set_bw(tbu->path,0,0);
		tbu->path_voted=false;
	}
	while(tbu->regulator_enabled){
		if(regulator_disable(tbu->regulators[tbu->regulator_enabled-1U])!=0)break;
		tbu->regulator_enabled--;
	}
	if(tbu->path){
		icc_put(tbu->path);
		tbu->path=NULL;
	}
	if(tbu->clock){
		clk_put(tbu->clock);
		tbu->clock=NULL;
	}
	while(tbu->regulator_count)regulator_put(tbu->regulators[--tbu->regulator_count]);
	free(tbu->regulators);
	tbu->regulators=NULL;
	tbu->regulator_enabled=0;
	tbu->smmu=NULL;
	tbu->base=NULL;
	tbu->size=0;
}

static int qcom_tbu_get(arm_smmu_hw*hw,uint32_t sid,qcom_tbu**out){
	qcom_tbu*tbu;
	int r=ENODEV;
	if(unlikely(!hw||!out))return EINVAL;
	*out=NULL;
	spinlock_lock(&qcom_tbu_lock);
	for(tbu=qcom_tbus;tbu;tbu=tbu->next)if(
		tbu->registered&&!tbu->removing&&tbu->smmu==hw&&
		tbu->sid_base<=sid&&sid-tbu->sid_base<tbu->sid_count
	){
		if(tbu->users==UINT_MAX)r=EOVERFLOW;
		else tbu->users++,*out=tbu,r=0;
		break;
	}
	spinlock_unlock(&qcom_tbu_lock);
	return r;
}

static void qcom_tbu_put(qcom_tbu*tbu){
	spinlock_lock(&qcom_tbu_lock);
	if(tbu&&tbu->users)tbu->users--;
	spinlock_unlock(&qcom_tbu_lock);
}

int qcom_tbu_ready(arm_smmu_hw*hw,const iommu_fwspec*specs,unsigned count){
	if(!hw||!hw->profile||!hw->profile->qcom)return 0;
	fdt tree=hw&&hw->dev?of_node_get_fdt(&hw->dev->of):NULL;
	int node;
	if(!tree)return 0;
	fdt_for_each_subnode(node,tree,hw->dev->of.node){
		const char*status=fdt_getprop(tree,node,"status",NULL);
		of_node child={.fdt=&tree,.node=node};
		uint32_t base,size;
		bool needed=false,ready=false;
		if(status&&strcmp(status,"okay")&&strcmp(status,"ok"))continue;
		if(fdt_node_check_compatible(tree,node,"qcom,qsmmuv500-tbu")&&
			fdt_node_check_compatible(tree,node,"qcom,qtb500"))continue;
		if(of_read_u32_index(&child,"qcom,stream-id-range",0,&base)||
			of_read_u32_index(&child,"qcom,stream-id-range",1,&size)||
			!size||base>=QCOM_TBU_STREAM_IDS||size>QCOM_TBU_STREAM_IDS-base)return EINVAL;
		for(unsigned i=0;i<count&&!needed;i++){
			if(!specs[i].args_count||specs[i].args_count>2U)return EINVAL;
			uint32_t id=specs[i].args[0],mask=specs[i].args_count>1U?specs[i].args[1]:0U;
			if(id>UINT16_MAX||mask>UINT16_MAX)return EINVAL;
			for(uint32_t sid=base;sid<base+size;sid++)if(!((sid^id)&~mask)){needed=true;break;}
		}
		if(!needed)continue;
		spinlock_lock(&qcom_tbu_lock);
		for(qcom_tbu*tbu=qcom_tbus;tbu;tbu=tbu->next)if(tbu->registered&&!tbu->removing&&
			tbu->smmu==hw&&tbu->dev->of.node==node){ready=true;break;}
		spinlock_unlock(&qcom_tbu_lock);
		if(!ready)return EPROBE_DEFER;
	}
	return 0;
}

bool qcom_tbu_smmu_busy(arm_smmu_hw*hw){
	qcom_tbu*tbu;
	bool busy=false;
	if(!hw)return false;
	spinlock_lock(&qcom_tbu_lock);
	for(tbu=qcom_tbus;tbu;tbu=tbu->next)if(tbu->registered&&tbu->smmu==hw){
		busy=true;
		break;
	}
	spinlock_unlock(&qcom_tbu_lock);
	return busy;
}

static bool qcom_tbu_wait_halt(qcom_tbu*tbu){
	bool timed=timer_is_initialized();
	uint64_t start=0;
	uint64_t ticks=0;
	if(timed){
		start=timer_read_tick();
		ticks=MAX((timer_read_freq()*QCOM_TBU_TIMEOUT_US+999999U)/1000000U,1U);
	}
	for(unsigned poll=0;;poll++){
		if(tbu->qtb?(tbu->no_halt||qcom_qtb500_halted(tbu->base)):
			(mmio_read32(tbu->base+QCOM_TBU_STATUS_REG)&QCOM_TBU_STATUS_HALT_ACK))return true;
		if(timed&&timer_read_tick()-start>=ticks)return false;
		if(!timed&&poll>=QCOM_TBU_FALLBACK_POLLS)return false;
		cpu_relax();
	}
}

static int qcom_tbu_wait_atos(qcom_tbu*tbu){
	bool timed=timer_is_initialized();
	uint64_t start=0;
	uint64_t ticks=0;
	if(timed){
		start=timer_read_tick();
		ticks=MAX((timer_read_freq()*QCOM_TBU_TIMEOUT_US+999999U)/1000000U,1U);
	}
	for(unsigned poll=0;;poll++){
		if(!(mmio_read32(tbu->base+QCOM_TBU_STATUS_REG)&QCOM_TBU_STATUS_ATOS_RUNNING))return 0;
		if(mmio_read32(tbu->base+QCOM_TBU_PAR_REG)&QCOM_TBU_PAR_FAULT)return EFAULT;
		if(timed&&timer_read_tick()-start>=ticks)return ETIMEDOUT;
		if(!timed&&poll>=QCOM_TBU_FALLBACK_POLLS)return ETIMEDOUT;
		cpu_relax();
	}
}

static void qcom_tbu_clear_context_fault(arm_smmu_domain*domain){
	arm_smmu_hw*hw=domain->hw;
	uint32_t cb=smmu_context_base(hw,domain->context_bank);
	uint32_t fsr=smmu_read(hw,cb+SMMU_CB_FSR);
	if(!fsr)return;
	smmu_write(hw,cb+SMMU_CB_FSR,fsr);
	if(fsr&SMMU_FSR_SS)smmu_write(hw,cb+SMMU_CB_RESUME,1);
}

static int qcom_tbu_halt(qcom_tbu*tbu,arm_smmu_domain*domain){
	arm_smmu_hw*hw=domain->hw;
	uint32_t cb=smmu_context_base(hw,domain->context_bank);
	uint32_t value,fsr,sctlr;
	uintn_t flags;
	int r=0;
	flags=spinlock_lock_irqsave(&tbu->halt_lock);
	if(tbu->halt_count){
		if(tbu->halt_count==UINT_MAX)r=EOVERFLOW;
		else tbu->halt_count++;
		spinlock_unlock_irqrestore(&tbu->halt_lock,flags);
		return r;
	}
	if(tbu->qtb){
		if(!tbu->no_halt)qcom_qtb500_halt(tbu->base,true);
	}else{
		value=mmio_read32(tbu->base+QCOM_TBU_SID_HALT_REG);
		mmio_write32(tbu->base+QCOM_TBU_SID_HALT_REG,value|QCOM_TBU_SID_HALT);
	}
	fsr=smmu_read(hw,cb+SMMU_CB_FSR);
	if(fsr&SMMU_FSR_SS){
		sctlr=smmu_read(hw,cb+SMMU_CB_SCTLR);
		smmu_write(hw,cb+SMMU_CB_SCTLR,sctlr&~(SMMU_SCTLR_CFCFG|SMMU_SCTLR_CFIE));
		smmu_write(hw,cb+SMMU_CB_FSR,fsr);
		smmu_write(hw,cb+SMMU_CB_RESUME,1);
		smmu_write(hw,cb+SMMU_CB_SCTLR,sctlr);
	}
	if(qcom_tbu_wait_halt(tbu))tbu->halt_count=1;
	else{
		if(tbu->qtb){
			qcom_qtb500_outstanding(tbu->base,tbu->ports);
			if(!tbu->no_halt)qcom_qtb500_halt(tbu->base,false);
		}else{
			value=mmio_read32(tbu->base+QCOM_TBU_SID_HALT_REG);
			mmio_write32(tbu->base+QCOM_TBU_SID_HALT_REG,value&~QCOM_TBU_SID_HALT);
		}
		r=ETIMEDOUT;
	}
	spinlock_unlock_irqrestore(&tbu->halt_lock,flags);
	return r;
}

static void qcom_tbu_resume(qcom_tbu*tbu){
	uint32_t value;
	uintn_t flags=spinlock_lock_irqsave(&tbu->halt_lock);
	if(tbu->halt_count>1)tbu->halt_count--;
	else if(tbu->halt_count){
		if(tbu->qtb){
			if(!tbu->no_halt)qcom_qtb500_halt(tbu->base,false);
		}else{
			value=mmio_read32(tbu->base+QCOM_TBU_SID_HALT_REG);
			mmio_write32(tbu->base+QCOM_TBU_SID_HALT_REG,value&~QCOM_TBU_SID_HALT);
		}
		tbu->halt_count=0;
	}
	spinlock_unlock_irqrestore(&tbu->halt_lock,flags);
}

static int qcom_tbu_trigger_atos(qcom_tbu*tbu,uint32_t sid,uint64_t iova,uint64_t*phys){
	uint64_t value,par;
	int r;
	value=mmio_read64(tbu->base+QCOM_TBU_SID_HALT_REG);
	value&=~(uint64_t)QCOM_TBU_SID_MASK;
	value|=sid&QCOM_TBU_SID_MASK;
	mmio_write64(tbu->base+QCOM_TBU_SID_HALT_REG,value);
	mmio_write64(tbu->base+QCOM_TBU_VA_REG,iova);
	mmio_write64(tbu->base+QCOM_TBU_AXUSER_REG,QCOM_TBU_AXUSER_CDMID);
	mmio_write64(tbu->base+QCOM_TBU_TRANSACTION_REG,QCOM_TBU_TRANSACTION_VALUE);
	r=qcom_tbu_wait_atos(tbu);
	par=mmio_read64(tbu->base+QCOM_TBU_PAR_REG);
	if(!r&&(par&QCOM_TBU_PAR_FAULT))r=EFAULT;
	if(!r)*phys=(par&QCOM_TBU_PAR_PA)|(iova&0xfffU);
	mmio_write64(tbu->base+QCOM_TBU_TRANSACTION_REG,0);
	mmio_write64(tbu->base+QCOM_TBU_VA_REG,0);
	value=mmio_read32(tbu->base+QCOM_TBU_SID_HALT_REG);
	mmio_write32(tbu->base+QCOM_TBU_SID_HALT_REG,(uint32_t)value&~QCOM_TBU_SID_MASK);
	return r;
}

int qcom_tbu_iova_to_phys(arm_smmu_domain*domain,uint32_t sid,uint64_t iova,uint64_t*phys){
	arm_smmu_hw*hw=domain?domain->hw:NULL;
	qcom_tbu*tbu;
	uint32_t cb,sctlr;
	uintn_t flags;
	int r;
	if(unlikely(!hw||!phys||!domain->attach_refs||!hw->configured||!hw->profile->qcom))return EINVAL;
	*phys=0;
	if((r=qcom_tbu_get(hw,sid,&tbu))!=0)return r;
	cb=smmu_context_base(hw,domain->context_bank);
	if((r=smmu_check(hw,cb+SMMU_CB_FSR,sizeof(uint32_t)))!=0)goto done;
	if((r=qcom_tbu_halt(tbu,domain))!=0)goto done;
	flags=spinlock_lock_irqsave(&qcom_tbu_atos_lock);
	sctlr=smmu_read(hw,cb+SMMU_CB_SCTLR);
	smmu_write(hw,cb+SMMU_CB_SCTLR,sctlr&~(SMMU_SCTLR_CFCFG|SMMU_SCTLR_CFIE));
	qcom_tbu_clear_context_fault(domain);
	for(unsigned attempt=0;attempt<3U;attempt++){
		r=tbu->qtb?qcom_qtb500_translate(tbu->base,tbu->size,sid,iova,phys):
			qcom_tbu_trigger_atos(tbu,sid,iova,phys);
		qcom_tbu_clear_context_fault(domain);
		if(!r)break;
	}
	smmu_write(hw,cb+SMMU_CB_SCTLR,sctlr);
	spinlock_unlock_irqrestore(&qcom_tbu_atos_lock,flags);
	qcom_tbu_resume(tbu);
	(void)mmio_read32(tbu->base+(tbu->qtb?0U:QCOM_TBU_STATUS_REG));
done:
	qcom_tbu_put(tbu);
	return r;
}

static int qcom_tbu_prepare_regulators(qcom_tbu*tbu){
	int count,r;
	count=of_count_string(&tbu->dev->of,"qcom,regulator-names");
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<=0)return EINVAL;
	if((size_t)count>SIZE_MAX/sizeof(*tbu->regulators))return EOVERFLOW;
	tbu->regulators=zalloc((size_t)count*sizeof(*tbu->regulators));
	if(unlikely(!tbu->regulators))return ENOMEM;
	for(int index=0;index<count;index++){
		char*name=of_read_string_index(&tbu->dev->of,"qcom,regulator-names",index,NULL);
		if(!name||!*name)return EINVAL;
		tbu->regulators[tbu->regulator_count]=regulator_get(tbu->dev,name);
		if(!tbu->regulators[tbu->regulator_count]){
			r=errno?:EPROBE_DEFER;
			return r;
		}
		tbu->regulator_count++;
	}
	return 0;
}

static int qcom_tbu_probe(device*dev){
	of_phandle_args stream_range;
	qcom_tbu*tbu;
	device*smmu;
	fdt tree;
	int r;
	if(
		unlikely(
			!dev||!(tbu=dev->data)||!dev->res||
			dev->res->length<QCOM_TBU_DEBUG_REGISTER_SIZE
		)
	)return ENODEV;
	memzero(tbu,sizeof(*tbu));
	spinlock_init(&tbu->halt_lock);
	tbu->dev=dev;
	tbu->base=(uint8_t*)(uintptr_t)dev->res->base;
	tbu->size=(size_t)dev->res->length;
	tbu->qtb=of_is_compatible(&dev->of,"qcom,qtb500");
	if(tbu->qtb){
		if(of_read_u32(&dev->of,"qcom,num-qtb-ports",&tbu->ports))return EINVAL;
		size_t required=qcom_qtb500_register_size(tbu->ports);
		if(!required||required>tbu->size)return ERANGE;
		tbu->no_halt=qcom_tbu_has_property(dev,"qcom,no-qtb-atos-halt");
	}
	if(tbu->qtb||of_is_compatible(&dev->of,"qcom,qsmmuv500-tbu")){
		if(
			of_read_u32_index(&dev->of,"qcom,stream-id-range",0,&tbu->sid_base)!=0||
			of_read_u32_index(&dev->of,"qcom,stream-id-range",1,&tbu->sid_count)!=0
		)return EINVAL;
		smmu=dev->parent;
	}else{
		r=of_parse_phandle_with_args(&dev->of,"qcom,stream-id-range","#iommu-cells",0,&stream_range);
		if(r)return r;
		if(stream_range.args_count!=2)return EINVAL;
		tbu->sid_base=stream_range.args[0];
		tbu->sid_count=stream_range.args[1];
		tree=of_node_get_fdt(&stream_range.node);
		smmu=device_find_by_node(tree,stream_range.node.node);
	}
	if(
		unlikely(
			!tbu->sid_count||tbu->sid_base>=QCOM_TBU_STREAM_IDS||
			tbu->sid_count>QCOM_TBU_STREAM_IDS-tbu->sid_base
		)
	)return EINVAL;
	if(!smmu||smmu->status!=DEVICE_STARTED)return EPROBE_DEFER;
	if(!smmu->driver||strcmp(smmu->driver->id,"arm-smmu")!=0)
		return ENODEV;
	tbu->smmu=smmu->data;
	if(!tbu->smmu||!tbu->smmu->configured||!tbu->smmu->profile->qcom)return ENODEV;
	if((r=qcom_tbu_prepare_regulators(tbu))!=0)goto fail;
	errno=0;
	tbu->clock=clk_get_optional(dev,NULL);
	if(!tbu->clock&&errno){
		r=errno;
		goto fail;
	}
	if(qcom_tbu_has_property(dev,"interconnects")){
		tbu->path=icc_get_index(dev,0);
		if(!tbu->path){
			r=errno;
			if(!r)r=EPROBE_DEFER;
			goto fail;
		}
	}
	if((r=qcom_tbu_power_on(tbu))!=0)goto fail;
	if((r=qcom_tbu_register(tbu))!=0)goto fail;
	dev_info(
		dev,
		"Qualcomm TBU streams %#x-%#x associated with %s",
		tbu->sid_base,
		tbu->sid_base+tbu->sid_count-1U,
		tbu->smmu->dev->id
	);
	return 0;
fail:
	qcom_tbu_release(tbu);
	return r;
}

static int qcom_tbu_remove(device*dev){
	qcom_tbu*tbu=dev?dev->data:NULL;
	int r;
	if(unlikely(!tbu))return EINVAL;
	if(tbu->registered){
		if((r=qcom_tbu_begin_unregister(tbu))!=0)return r;
		if((r=qcom_tbu_power_off(tbu))!=0){
			qcom_tbu_cancel_unregister(tbu);
			return r;
		}
		qcom_tbu_finish_unregister(tbu);
	}else if((r=qcom_tbu_power_off(tbu))!=0)return r;
	qcom_tbu_release(tbu);
	return 0;
}

static const of_match qcom_tbu_of_match[]={
	{"qcom,sc7280-tbu",NULL},
	{"qcom,sdm845-tbu",NULL},
	{"qcom,qsmmuv500-tbu",NULL},
	{"qcom,qtb500",NULL},
	{NULL,NULL},
};

static driver qcom_tbu_driver={
	.id="qcom-tbu",
	.name="Qualcomm SMMU translation buffer unit",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_tbu),
	.probe=qcom_tbu_probe,
	.remove=qcom_tbu_remove,
	.of=(of_match*)qcom_tbu_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(qcom_tbu_driver);
