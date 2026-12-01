/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm MSM reboot and power-off driver, based on Linux msm-poweroff.c.
 */

#define TAG "msm-pshold"
#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<limits.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/reboot.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>

static const struct{
	const char*compatible;
	uint64_t priority;
}msm_pshold_priorities[]={
	{"qcom,sdm845",REBOOT_PRIO_FIRMWARE_FALLBACK},
};

typedef struct msm_pshold{
	device*dev;
	void*io;
	uint64_t tcsr;
	uint64_t priority;
	bool notifier_registered;
}msm_pshold;

static void msm_pshold_reboot(kern_reboot_notify_data*data){
	msm_pshold*pshold=data?data->data:NULL;
	if(unlikely(!pshold))return;
	switch(data->mode){
		case REBOOT_REBOOT_COLD:
		case REBOOT_REBOOT_WARM:
		case REBOOT_POWER_OFF:break;
		default:return;
	}
	dev_info(pshold->dev,"request %s via PS_HOLD",
		data->mode==REBOOT_REBOOT_WARM?"warm reset":
		data->mode==REBOOT_REBOOT_COLD?"cold reset":"power off");
	bool arbiter_scm=qcom_scm_is_call_available(QCOM_SCM_SVC_PWR,QCOM_SCM_PWR_DISABLE_PMIC_ARBITER);
	bool pshold_scm=qcom_scm_is_call_available(QCOM_SCM_SVC_PWR,QCOM_SCM_PWR_DEASSERT_PS_HOLD);
	if(pshold->tcsr){
		int r=qcom_scm_io_writel(pshold->tcsr,0);
		dev_debug(pshold->dev,"firmware download state clear returned %d",r);
	}
	if(arbiter_scm){
		dev_debug(pshold->dev,"halt PMIC arbiter through firmware");
		int r=qcom_scm_disable_pmic_arbiter();
		dev_debug(pshold->dev,"PMIC arbiter halt returned %d",r);
	}
	mem_barrier();
	if(pshold_scm){
		dev_debug(pshold->dev,"deassert PS_HOLD through firmware");
		int r=qcom_scm_deassert_ps_hold();
		dev_debug(pshold->dev,"PS_HOLD firmware returned %d",r);
	}
	dev_debug(pshold->dev,"deassert PS_HOLD register");
	mmio_write32(pshold->io,0);
	mem_barrier();
	sleep(10);
}

static int msm_pshold_probe(device*dev){
	msm_pshold*pshold;
	int r;
	if(unlikely(!dev||!dev->driver||!(pshold=dev->data)))return EINVAL;
	if(unlikely(!dev->res||dev->res->length<=0))return ENODEV;
	if(unlikely(dev->res->length<sizeof(uint32_t)))return ERANGE;
	pshold->dev=dev;
	pshold->io=(void*)(uintptr_t)dev->res->base;
	pshold->priority=REBOOT_PRIO_ACTION;
	of_node root=dev->of;
	root.node=0;
	for(unsigned i=0;i<ARRAY_SIZE(msm_pshold_priorities);i++)
		if(of_is_compatible(&root,msm_pshold_priorities[i].compatible)){
			pshold->priority=msm_pshold_priorities[i].priority;
			break;
		}
	if(dev->res->next){
		if(dev->res->next->length<sizeof(uint32_t))return ERANGE;
		pshold->tcsr=dev->res->next->real;
	}
	if((r=kern_reboot_notify_register(pshold->priority,msm_pshold_reboot,pshold))!=0)return r;
	pshold->notifier_registered=true;
	dev_info(dev,"Qualcomm PS_HOLD at 0x%"FMT_H64" (0x%"FMT_HN")",dev->res->real,(uintn_t)pshold->io);
	return 0;
}

static int msm_pshold_remove(device*dev){
	msm_pshold*pshold;
	int r;
	if(unlikely(!dev||!(pshold=dev->data)))return EINVAL;
	if(!pshold->notifier_registered)return 0;
	r=kern_reboot_notify_unregister(pshold->priority,msm_pshold_reboot,pshold);
	if(r&&r!=ENOENT)return r;
	pshold->notifier_registered=false;
	return 0;
}

static const of_match msm_pshold_matches[]={
	{"qcom,pshold",NULL},
	{NULL,NULL},
};

static driver msm_pshold_driver={
	.id="msm-pshold",
	.name="Qualcomm MSM reboot and power-off driver",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(msm_pshold),
	.probe=msm_pshold_probe,
	.remove=msm_pshold_remove,
	.of=(of_match*)msm_pshold_matches,
	.features={
		.mmio=true,
		.translatable=true,
	},
};
REGISTER_DRIVER(msm_pshold_driver);
