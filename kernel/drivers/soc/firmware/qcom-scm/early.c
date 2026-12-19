/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include<errno.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

static qcom_scm_state qcom_scm_early;
static bool qcom_scm_early_active;

qcom_scm_state*qcom_scm_early_state(void){
	return qcom_scm_early_active?&qcom_scm_early:NULL;
}

int qcom_scm_early_attach_with(device*dev,const qcom_scm_test_transport*transport){
	qcom_scm_state*scm=&qcom_scm_early;
	int r;
	if(qcom_scm_early_active)return 0;
	if(!dev)return ENODEV;
	*scm=(qcom_scm_state){.dev=dev};
	if((r=qcom_scm_probe_convention_with_transport(scm,transport))!=0)return r;
	(void)qcom_scm_find_dload_address(scm);
	scm->dload_service_available=!scm->dload_dt_error&&
		qcom_scm_is_call_available_state_with_transport(scm,
			QCOM_SCM_SVC_BOOT,QCOM_SCM_BOOT_SET_DLOAD_MODE,transport);
	if(!scm->dload_address&&!scm->dload_service_available){
		dev_debug(dev,"early download-mode clearing has no register or service");
		return ENODEV;
	}
	(void)qcom_scm_apply_download_policy(scm,cmdline_get());
	if((r=kern_reboot_notify_register(REBOOT_PRIO_PRE,qcom_scm_reboot,scm))!=0){
		dev_debug(dev,"early reboot hook registration failed: %d",r);
		return r;
	}
	scm->reboot_registered=true;
	qcom_scm_early_active=true;
	dev_debug(dev,"early reboot hook ready, method=%s",scm->dload_address?"tcsr":"scm");
	return 0;
}

void qcom_scm_early_release(void){
	qcom_scm_state*scm=&qcom_scm_early;
	if(!qcom_scm_early_active)return;
	if(scm->reboot_registered)
		(void)kern_reboot_notify_unregister(REBOOT_PRIO_PRE,qcom_scm_reboot,scm);
	scm->reboot_registered=false;
	qcom_scm_early_active=false;
	if(scm->dev)dev_debug(scm->dev,"early reboot hook released to the SCM probe");
}

static void qcom_scm_early_task_init(void){
	device*dev=device_find_by_driver_id("qcom-scm");
	if(dev)(void)qcom_scm_early_attach_with(dev,NULL);
}

REGISTER_TASK_INIT(qcom_scm_early_task_init);
