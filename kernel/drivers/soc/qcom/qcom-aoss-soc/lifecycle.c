/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm AOSS QMP removal and driver registration. */

#define TAG "qcom-aoss-qmp"
#include"qcom-aoss-soc.h"

static int qmp_remove(device*dev){
	qmp*handle;
	uintn_t flags;
	int rollback,r;
	if(unlikely(!dev||!(handle=dev->data)))return EINVAL;
	if(handle->mailbox)return qmp_mailbox_remove(handle);
	flags=spinlock_lock_irqsave(&handle->state_lock);
	if(handle->removing||handle->users||handle->active_calls){
		spinlock_unlock_irqrestore(&handle->state_lock,flags);
		return EBUSY;
	}
	handle->removing=true;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
	if((r=qmp_clock_unregister(handle))!=0)goto restore;
	if((r=qmp_cooling_unregister(handle))!=0){
		rollback=qmp_clock_register(handle);
		if(rollback)dev_error(handle->dev,"failed to restore QDSS clock: %s",strerror(rollback));
		goto restore;
	}
	flags=spinlock_lock_irqsave(&handle->state_lock);
	handle->ready=false;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
	qmp_probe_cleanup(handle);
	return 0;
restore:
	flags=spinlock_lock_irqsave(&handle->state_lock);
	handle->removing=false;
	spinlock_unlock_irqrestore(&handle->state_lock,flags);
	return r;
}

static const of_match qcom_aoss_matches[]={
	{"qcom,qmp-mbox",NULL},
	{"qcom,kalama-aoss-qmp",NULL},
	{"qcom,glymur-aoss-qmp",NULL},
	{"qcom,kaanapali-aoss-qmp",NULL},
	{"qcom,milos-aoss-qmp",NULL},
	{"qcom,qcs615-aoss-qmp",NULL},
	{"qcom,qcs8300-aoss-qmp",NULL},
	{"qcom,qdu1000-aoss-qmp",NULL},
	{"qcom,sa8255p-aoss-qmp",NULL},
	{"qcom,sa8775p-aoss-qmp",NULL},
	{"qcom,sar2130p-aoss-qmp",NULL},
	{"qcom,sc7180-aoss-qmp",NULL},
	{"qcom,sc7280-aoss-qmp",NULL},
	{"qcom,sc8180x-aoss-qmp",NULL},
	{"qcom,sc8280xp-aoss-qmp",NULL},
	{"qcom,sdx75-aoss-qmp",NULL},
	{"qcom,sdm845-aoss-qmp",NULL},
	{"qcom,sm6350-aoss-qmp",NULL},
	{"qcom,sm7150-aoss-qmp",NULL},
	{"qcom,sm8150-aoss-qmp",NULL},
	{"qcom,sm8250-aoss-qmp",NULL},
	{"qcom,sm8350-aoss-qmp",NULL},
	{"qcom,sm8450-aoss-qmp",NULL},
	{"qcom,sm8550-aoss-qmp",NULL},
	{"qcom,sm8650-aoss-qmp",NULL},
	{"qcom,sm8750-aoss-qmp",NULL},
	{"qcom,x1e80100-aoss-qmp",NULL},
	{"qcom,aoss-qmp",NULL},
	{NULL,NULL},
};

driver qcom_aoss_driver={
	.id="qcom-aoss-qmp",
	.name="Qualcomm AOSS QMP",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qmp),
	.probe=qmp_probe,
	.remove=qmp_remove,
	.of=(of_match*)qcom_aoss_matches,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(qcom_aoss_driver);
