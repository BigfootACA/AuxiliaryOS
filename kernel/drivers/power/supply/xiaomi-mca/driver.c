/* SPDX-License-Identifier: GPL-2.0-only */
/* Xiaomi MCA worker, GLINK callbacks, and lifecycle. */

#define TAG "xiaomi-mca"
#include "xiaomi-mca.h"

static int mca_set_property(power_supply*psy,enum power_supply_property property,const union power_supply_propval*value){
	qcom_pmic_glink_mca*mca=power_supply_get_drvdata(psy);
	uint32_t milliamp;
	int r;
	if(unlikely(!mca||!value))return EINVAL;
	if(property!=POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT)return ENOTSUP;
	if(value->intval<0)return EINVAL;
	milliamp=(uint32_t)value->intval/1000U;
	if((r=mca_write_u32(mca,MCA_PROP_BUCK_INPUT_CURR_LIMIT,milliamp))==0)
		mca->input_current_ma=milliamp;
	return r;
}

static int mca_property_is_writeable(power_supply*psy,enum power_supply_property property){
	(void)psy;
	return property==POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT;
}

static mutex mca_instance_lock=mutex_initiator("xiaomi-mca-instance");
static qcom_pmic_glink_mca*mca_instance;

int qcom_pmic_glink_mca_set_reverse_supply(bool enable){
	qcom_pmic_glink_mca*mca;
	uintn_t flags;
	int r;
	if((r=mutex_lock(&mca_instance_lock))!=0)return r;
	if((mca=mca_instance)){
		flags=spinlock_lock_irqsave(&mca->state_lock);
		mca->reverse_wanted=enable;
		mca->reverse_pending=true;
		spinlock_unlock_irqrestore(&mca->state_lock,flags);
		complete(&mca->event);
	}else r=ENODEV;
	mutex_unlock(&mca_instance_lock);
	return r;
}

static int mca_worker(void*argument){
	qcom_pmic_glink_mca*mca=argument;
	for(;;){
		bool online,setup,monitoring,reverse;
		uintn_t flags;
		int r;
		flags=spinlock_lock_irqsave(&mca->state_lock);
		monitoring=mca->monitoring;
		spinlock_unlock_irqrestore(&mca->state_lock,flags);
		if(monitoring){
			do{
				r=wait_for_completion_handoff_timeout(&mca->event,MCA_MONITOR_INTERVAL_MS);
			}while(r==EINTR);
		}else{
			do{
				r=wait_for_completion_handoff(&mca->event);
			}while(r==EINTR);
		}
		flags=spinlock_lock_irqsave(&mca->state_lock);
		if(mca->stopping){
			spinlock_unlock_irqrestore(&mca->state_lock,flags);
			break;
		}
		online=mca->online;
		setup=mca->setup_pending;
		reverse=mca->reverse_pending;
		mca->setup_pending=false;
		mca->reverse_pending=false;
		spinlock_unlock_irqrestore(&mca->state_lock,flags);
		if(!online){
			mca->monitoring=false;
			mca->charging=false;
			if(mca->psy)power_supply_changed(mca->psy);
			mca_apply_reverse(mca,false);
			continue;
		}
		if(setup||(r!=ETIMEDOUT&&!reverse))(void)mca_setup(mca);
		else if(r==ETIMEDOUT)mca_monitor(mca);
		mca_apply_reverse(mca,true);
	}
	if(mca->reverse_on)mca_reverse_off(mca);
	return 0;
}

static void mca_receive(const void*data,size_t length,void*private){
	qcom_pmic_glink_mca*mca=private;
	const qcom_pmic_glink_header*header=data;
	uint32_t type,opcode;
	uintn_t flags;
	if(unlikely(!mca||!data||length<sizeof(*header)))return;
	if(
		qcom_pmic_glink_le32_to_cpu(header->owner)!=
		PMIC_GLINK_OWNER_BATTMGR
	)return;
	type=qcom_pmic_glink_le32_to_cpu(header->type);
	opcode=qcom_pmic_glink_le32_to_cpu(header->opcode);
	if(type==PMIC_GLINK_NOTIFY){
		const mca_notification*notification=data;
		uint32_t event;
		if(length<offsetof(mca_notification,data))return;
		event=mca_get_le32(&notification->notification);
		if(
			event!=MCA_NOTIF_CHARGER_TYPE_CHANGE&&
			event!=MCA_NOTIF_TYPEC_CHANGE
		)return;
		flags=spinlock_lock_irqsave(&mca->state_lock);
		if(mca->online&&!mca->stopping)mca->setup_pending=true;
		spinlock_unlock_irqrestore(&mca->state_lock,flags);
		complete(&mca->event);
		return;
	}
	if(type==PMIC_GLINK_REQ_RESP&&length==sizeof(mca_response)){
		const mca_response*response=data;
		uint32_t sequence=mca_get_le32(&response->seq_num);
		uint32_t property=mca_get_le32(&response->property_id);
		uint32_t firmware_code=mca_get_le32(&response->return_code);
		flags=spinlock_lock_irqsave(&mca->state_lock);
		if(
			mca->pending&&mca->online&&!mca->stopping&&
			mca->pending_generation==mca->generation&&
			mca->pending_sequence==sequence&&
			mca->pending_property==property&&
			mca->pending_opcode==opcode
		){
			mca->firmware_code=firmware_code;
			mca->response_error=firmware_code?EIO:0;
			if(!mca->response_error&&opcode==MCA_OPCODE_READ)
				memcpy(mca->response_data,response->data,MCA_DATA_LEN);
			mca->pending=false;
			spinlock_unlock_irqrestore(&mca->state_lock,flags);
			complete(&mca->response);
			return;
		}
		spinlock_unlock_irqrestore(&mca->state_lock,flags);
	}
}

static void mca_state_change(bool online,void*private){
	qcom_pmic_glink_mca*mca=private;
	bool cancel=false;
	uintn_t flags;
	if(!mca)return;
	flags=spinlock_lock_irqsave(&mca->state_lock);
	if(!mca->stopping){
		mca->online=online;
		mca->generation++;
		mca->setup_pending=online;
		if(!online){
			mca->monitoring=false;
			mca->charging=false;
			if(mca->pending){
				mca->pending=false;
				mca->response_error=ECANCELED;
				cancel=true;
			}
		}
	}
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
	if(cancel)complete_all(&mca->response);
	complete(&mca->event);
}

/* A new grant reruns setup with it; this runs locked and must not sleep. */
void mca_usb_grant(power_supply*psy,unsigned milliamps){
	qcom_pmic_glink_mca*mca=power_supply_get_drvdata(psy);
	if(!mca)return;
	uintn_t flags=spinlock_lock_irqsave(&mca->state_lock);
	mca->usb_grant_ma=milliamps;
	if(mca->online&&!mca->stopping)mca->setup_pending=true;
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
	complete(&mca->event);
}

qcom_pmic_glink_mca*qcom_pmic_glink_mca_register(qcom_pmic_glink*glink,device*dev){
	qcom_pmic_glink_mca*mca;
	int r;
	if(unlikely(!glink||!dev))return PSETERR(EINVAL);
	if(!(mca=zalloc(sizeof(*mca))))return NULL;
	mca->dev=dev;
	mca->glink=glink;
	mca->input_current_ma=MCA_DEFAULT_INPUT_CURRENT_MA;
	mca->usb_grant_ma=power_supply_usb_grant_get();
	mca->desc=(power_supply_desc){
		.name="mca-usb",
		.type=POWER_SUPPLY_TYPE_USB,
		.properties=mca_properties,
		.num_properties=ARRAY_SIZE(mca_properties),
		.get_property=mca_get_property,
		.set_property=mca_set_property,
		.property_is_writeable=mca_property_is_writeable,
		.usb_grant=mca_usb_grant,
	};
	mutex_init(&mca->request_lock,"xiaomi-mca-request");
	completion_init(&mca->response,"xiaomi-mca-response");
	completion_init(&mca->event,"xiaomi-mca-event");
	spinlock_init(&mca->state_lock);
	mca->worker=task_create_kernel_ex(
		"xiaomi-mca",mca_worker,mca,TASK_PRIORITY_DEFAULT,false
	);
	if(!mca->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	mca->client=qcom_pmic_glink_client_register(
		glink,PMIC_GLINK_OWNER_BATTMGR,mca_receive,mca_state_change,mca
	);
	if(!mca->client){
		r=errno?:ENOMEM;
		goto fail_worker;
	}
	if((r=task_start(mca->worker))!=0)goto fail_client;
	mca->worker_started=true;
	if(mutex_lock(&mca_instance_lock)==0){
		if(!mca_instance)mca_instance=mca;
		mutex_unlock(&mca_instance_lock);
	}
	dev_info(dev,"Xiaomi MCA charger client registered");
	return mca;
fail_client:
	(void)qcom_pmic_glink_client_unregister(mca->client);
	mca->client=NULL;
fail_worker:
	task_free(mca->worker);
	mca->worker=NULL;
fail:
	free(mca);
	SETERR(r);
	return NULL;
}

int qcom_pmic_glink_mca_unregister(qcom_pmic_glink_mca*mca){
	uintn_t flags;
	int r=0;
	if(unlikely(!mca))return EINVAL;
	if((r=mutex_lock(&mca_instance_lock))!=0)return r;
	if(mca_instance==mca)mca_instance=NULL;
	mutex_unlock(&mca_instance_lock);
	flags=spinlock_lock_irqsave(&mca->state_lock);
	mca->stopping=true;
	mca->online=false;
	mca->generation++;
	mca->monitoring=false;
	mca->setup_pending=false;
	if(mca->pending){
		mca->pending=false;
		mca->response_error=ECANCELED;
	}
	spinlock_unlock_irqrestore(&mca->state_lock,flags);
	complete_all(&mca->response);
	complete_all(&mca->event);
	if(mca->worker){
		if(mca->worker_started){
			do{
				r=task_join(mca->worker,NULL);
			}while(r==EINTR);
			if(r)return r;
		}else task_free(mca->worker);
		mca->worker=NULL;
		mca->worker_started=false;
	}
	if(mca->psy){
		if((r=power_supply_unregister(mca->psy))!=0)return r;
		mca->psy=NULL;
	}
	if(mca->client){
		if((r=qcom_pmic_glink_client_unregister(mca->client))!=0)return r;
		mca->client=NULL;
	}
	free(mca);
	return 0;
}
