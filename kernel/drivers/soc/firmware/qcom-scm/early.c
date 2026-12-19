/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 */

#define TAG "qcom-scm"
#include"scm-state.h"
#include<errno.h>

int qcom_scm_early_attach_with(device*dev,const qcom_scm_test_transport*transport){
	(void)dev;
	(void)transport;
	return ENOSYS;
}

qcom_scm_state*qcom_scm_early_state(void){
	return NULL;
}

void qcom_scm_early_release(void){
}
