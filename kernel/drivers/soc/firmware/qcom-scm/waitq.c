/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<smccc.h>

#define QCOM_SCM_WAITQ_WAKE_ONE      BIT(0)
#define QCOM_SCM_MAX_WAITQS          256U
#define QCOM_SCM_MAX_PENDING_WAKEUPS 256U
#define QCOM_SCM_GIC_SPI_MIN         32U
#define QCOM_SCM_GIC_SPI_MAX         1019U
#define QCOM_SCM_GIC_ESPI_MIN        4096U
#define QCOM_SCM_GIC_ESPI_MAX        5119U

int qcom_scm_wait_for_wq_completion_state(qcom_scm_state*scm,uint32_t wq_ctx){
	int r;
	if(unlikely(!scm||!scm->irq_registered))return ENOTSUP;
	if(unlikely(wq_ctx>=scm->waitq_count||!scm->waitq))return EINVAL;
	__atomic_add_fetch(&scm->waitq_waiters,1U,__ATOMIC_ACQ_REL);
	do{
		r=wait_for_completion(&scm->waitq[wq_ctx]);
	}while(r==EINTR);
	__atomic_sub_fetch(&scm->waitq_waiters,1U,__ATOMIC_ACQ_REL);
	return r;
}

int qcom_scm_wait_for_wq_completion(uint32_t wq_ctx){
	return qcom_scm_wait_for_wq_completion_state(qcom_scm_state_get(false),wq_ctx);
}

static bool qcom_scm_waitq_irq(unsigned irq,void*argument){
	qcom_scm_state*scm=argument;
	uint32_t context,flags,more;
	unsigned pending=0;
	int r;
	(void)irq;
	do{
		r=qcom_scm_smc_get_waitq(&context,&flags,&more);
		if(r){
			dev_error(scm->dev,"wait-queue context query failed: %s",strerror(r));
			break;
		}
		if(flags!=QCOM_SCM_WAITQ_WAKE_ONE||context>=scm->waitq_count){
			dev_error(scm->dev,"invalid wait-queue wake context %u flags %#x",context,flags);
			break;
		}
		complete(&scm->waitq[context]);
	}while(more&&++pending<QCOM_SCM_MAX_PENDING_WAKEUPS);
	return true;
}

static bool qcom_scm_valid_waitq_hwirq(uint32_t hwirq){
	return (hwirq>=QCOM_SCM_GIC_SPI_MIN&&hwirq<=QCOM_SCM_GIC_SPI_MAX)||(hwirq>=QCOM_SCM_GIC_ESPI_MIN&&hwirq<=QCOM_SCM_GIC_ESPI_MAX);
}

int qcom_scm_setup_waitq(qcom_scm_state*scm){
	qcom_scm_desc desc={
		.svc=QCOM_SCM_SVC_WAITQ,
		.cmd=QCOM_SCM_WAITQ_GET_INFO,
		.arginfo=QCOM_SCM_ARGS(0),
		.owner=ARM_SMCCC_OWNER_SIP,
	};
	qcom_scm_res result={0};
	irq_domain*domain;
	irq_type type=IRQ_TYPE_EDGE_RISING;
	fdt tree=device_get_fdt(scm->dev);
	const void*interrupts;
	const void*extended;
	uint32_t hwirq=0;
	unsigned irq=IRQ_SPURIOUS,existing;
	bool explicit_irq;
	int r;
	/* The wait-queue ABI itself uses SMC64 function IDs. */
	if(scm->convention!=QCOM_SCM_CONVENTION_ARM_64)return 0;
	if(qcom_scm_call_state(scm,&desc,&result,true,false)==0){
		scm->waitq_count=(unsigned)(result.result[0]&0xffU);
		hwirq=(uint32_t)(result.result[1]&0xffffU);
	}
	if(!scm->waitq_count)scm->waitq_count=1;
	if(scm->waitq_count>QCOM_SCM_MAX_WAITQS)return E2BIG;
	scm->waitq=zalloc(sizeof(*scm->waitq)*scm->waitq_count);
	if(!scm->waitq)return ENOMEM;
	for(unsigned index=0;index<scm->waitq_count;index++)completion_init(&scm->waitq[index],"qcom-scm-waitq");
	interrupts=NULL;
	extended=NULL;
	if(tree){
		interrupts=fdt_getprop(tree,scm->dev->of.node,"interrupts",NULL);
		extended=fdt_getprop(tree,scm->dev->of.node,"interrupts-extended",NULL);
	}
	explicit_irq=interrupts||extended;
	if(explicit_irq){
		if((r=of_irq_get(&scm->dev->of,0,&irq,&type))!=0)return r;
	}else if(qcom_scm_valid_waitq_hwirq(hwirq)){
		if(!(domain=irq_get_primary_domain()))return EPROBE_DEFER;
		existing=irq_find_mapping(domain,hwirq);
		if(existing)irq=existing;
		else{
			if((r=irq_domain_create_mapping(domain,hwirq,type,&irq))!=0)return r;
			scm->irq_mapping_owned=true;
		}
	}else return 0;
	scm->waitq_irq=irq;
	if((r=irq_register(irq,qcom_scm_waitq_irq,scm,"qcom-scm-waitq"))!=0)return r;
	scm->irq_registered=true;
	if((r=irq_set_type(irq,type))!=0){
		int cleanup_r=irq_unregister_handler(irq,qcom_scm_waitq_irq,scm);
		if(cleanup_r)return cleanup_r;
		scm->irq_registered=false;
		return r;
	}
	irq_enable(irq);
	return 0;
}


int qcom_scm_release_waitq(qcom_scm_state*scm){
	int r;
	if(unlikely(!scm))return EINVAL;
	if(scm->irq_registered){
		irq_disable(scm->waitq_irq);
		if((r=irq_unregister_handler(scm->waitq_irq,qcom_scm_waitq_irq,scm))!=0)
			return r;
		scm->irq_registered=false;
	}
	if(scm->irq_mapping_owned){
		if((r=irq_domain_dispose_mapping(scm->waitq_irq))!=0)return r;
		scm->irq_mapping_owned=false;
	}
	free(scm->waitq);
	scm->waitq=NULL;
	scm->waitq_count=0;
	return 0;
}
