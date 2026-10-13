/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMIC-GLINK battery-manager registration and teardown. */

#define TAG "qcom-battmgr"
#include "qcom-battmgr.h"

static qcom_battmgr_variant qcom_battmgr_variant_for_device(device *dev){
	if(of_is_compatible(&dev->of,"qcom,glymur-pmic-glink"))return QCOM_BATTMGR_X1E80100;
	if(of_is_compatible(&dev->of,"qcom,kaanapali-pmic-glink"))return QCOM_BATTMGR_SM8550;
	if(of_is_compatible(&dev->of,"qcom,sc8180x-pmic-glink"))return QCOM_BATTMGR_SC8280XP;
	if(of_is_compatible(&dev->of,"qcom,sc8280xp-pmic-glink"))return QCOM_BATTMGR_SC8280XP;
	if(of_is_compatible(&dev->of,"qcom,sm8550-pmic-glink"))return QCOM_BATTMGR_SM8550;
	if(of_is_compatible(&dev->of,"qcom,x1e80100-pmic-glink"))return QCOM_BATTMGR_X1E80100;
	return QCOM_BATTMGR_SM8350;
}

static int qcom_battmgr_read_charge_thresholds(qcom_pmic_glink_battmgr *battmgr){
	uint8_t delta,enabled,end,start;
	int r;
	r=nvmem_cell_read_u8(battmgr->dev,"charge_limit_en",&enabled);
	if(r||!enabled)return 0;
	if((r=nvmem_cell_read_u8(battmgr->dev,"charge_limit_end",&end))!=0)return r;
	if((r=nvmem_cell_read_u8(battmgr->dev,"charge_limit_delta",&delta))!=0)return r;
	if(delta>=end)return EINVAL;
	start=end-delta;
	end=MAX((uint8_t)BATTMGR_CHARGE_END_MIN,MIN(end,(uint8_t)BATTMGR_CHARGE_END_MAX));
	start=MAX((uint8_t)BATTMGR_CHARGE_START_MIN,MIN(start,(uint8_t)BATTMGR_CHARGE_START_MAX));
	battmgr->info.charge_control_start=start;
	battmgr->info.charge_control_end=end;
	return 0;
}

qcom_pmic_glink_battmgr *qcom_pmic_glink_battmgr_register(qcom_pmic_glink *glink,device *dev){
	qcom_pmic_glink_battmgr *battmgr;
	int r;
	if(unlikely(!glink||!dev))return PSETERR(EINVAL);
	if(!(battmgr=zalloc(sizeof(*battmgr))))return NULL;
	battmgr->dev=dev;
	battmgr->glink=glink;
	battmgr->variant=qcom_battmgr_variant_for_device(dev);
	battmgr->status.percent=UINT_MAX;
	mutex_init(&battmgr->request_lock,"qcom-battmgr-request");
	completion_init(&battmgr->response,"qcom-battmgr-response");
	completion_init(&battmgr->event,"qcom-battmgr-event");
	spinlock_init(&battmgr->state_lock);
	if((r=qcom_battmgr_read_charge_thresholds(battmgr))!=0)goto fail;
	if((r=qcom_battmgr_register_supplies(battmgr))!=0)goto fail;
	battmgr->worker=task_create_kernel_ex(
		"qcom-battmgr",
		qcom_battmgr_worker,
		battmgr,
		TASK_PRIORITY_DEFAULT,
		false
	);
	if(!battmgr->worker){
		r=errno?:ENOMEM;
		goto fail_supplies;
	}
	battmgr->client=qcom_pmic_glink_client_register(
		glink,
		PMIC_GLINK_OWNER_BATTMGR,
		qcom_battmgr_receive,
		qcom_battmgr_state_change,
		battmgr
	);
	if(!battmgr->client){
		r=errno?:ENOMEM;
		goto fail_worker;
	}
	if((r=task_start(battmgr->worker))!=0)goto fail_client;
	battmgr->worker_started=true;
	dev_info(dev,"PMIC GLINK battery manager registered, variant %u",(unsigned)battmgr->variant);
	return battmgr;
fail_client:
	(void)qcom_pmic_glink_client_unregister(battmgr->client);
	battmgr->client=NULL;
fail_worker:
	task_free(battmgr->worker);
	battmgr->worker=NULL;
fail_supplies:
	(void)qcom_battmgr_unregister_supplies(battmgr);
fail:
	free(battmgr);
	SETERR(r);
	return NULL;
}

int qcom_pmic_glink_battmgr_unregister(qcom_pmic_glink_battmgr *battmgr){
	uintn_t flags;
	int first=0,r;
	if(unlikely(!battmgr))return EINVAL;
	flags=spinlock_lock_irqsave(&battmgr->state_lock);
	battmgr->stopping=true;
	battmgr->online=false;
	battmgr->enable_pending=false;
	if(battmgr->pending){
		battmgr->pending=false;
		battmgr->response_error=ECANCELED;
	}
	spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
	complete_all(&battmgr->response);
	complete_all(&battmgr->event);
	if(battmgr->worker){
		if(battmgr->worker_started){
			do{
				r=task_join(battmgr->worker,NULL);
			}while(r==EINTR);
			if(r)return r;
		}else task_free(battmgr->worker);
		battmgr->worker=NULL;
		battmgr->worker_started=false;
	}
	if(battmgr->client){
		r=qcom_pmic_glink_client_unregister(battmgr->client);
		if(r&&!first)first=r;
		else if(!r)battmgr->client=NULL;
	}
	r=qcom_battmgr_unregister_supplies(battmgr);
	if(r&&!first)first=r;
	if(first)return first;
	free(battmgr);
	return 0;
}
