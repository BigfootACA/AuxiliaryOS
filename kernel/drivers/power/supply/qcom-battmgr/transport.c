/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm battery-manager PMIC-GLINK transport and service lifecycle. */

#define TAG "qcom-battmgr"
#include "qcom-battmgr.h"

static_assert(sizeof(qcom_pmic_glink_header)==12,"PMIC GLINK header wire size mismatch");
static_assert(sizeof(qcom_battmgr_enable_request)==28,"battery notification request wire size mismatch");
static_assert(sizeof(qcom_battmgr_property_request)==24,"battery property request wire size mismatch");
static_assert(sizeof(qcom_battmgr_update_request)==16,"battery update request wire size mismatch");
static_assert(sizeof(qcom_battmgr_charge_time_request)==24,"battery charge-time request wire size mismatch");
static_assert(sizeof(qcom_battmgr_discharge_time_request)==24,"battery discharge-time request wire size mismatch");
static_assert(sizeof(qcom_battmgr_charge_control_request)==24,"battery charge-control request wire size mismatch");
static_assert(sizeof(((qcom_battmgr_message*)0)->intval)==12,"integer response wire size mismatch");
static_assert(sizeof(((qcom_battmgr_message*)0)->strval)==132,"string response wire size mismatch");
static_assert(sizeof(((qcom_battmgr_message*)0)->info)==724,"battery information wire size mismatch");
static_assert(sizeof(((qcom_battmgr_message*)0)->status)==28,"battery status wire size mismatch");
static_assert(sizeof(qcom_battmgr_message)==736,"battery-manager message wire size mismatch");

static void qcom_battmgr_clear_pending(qcom_pmic_glink_battmgr *battmgr,int error){
	uintn_t flags;
	bool wake=false;
	flags=spinlock_lock_irqsave(&battmgr->state_lock);
	if(battmgr->pending){
		battmgr->pending=false;
		battmgr->response_error=error;
		wake=true;
	}
	spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
	if(wake)complete(&battmgr->response);
}

static bool qcom_battmgr_response_matches(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t length){
	uint32_t opcode=qcom_pmic_glink_le32_to_cpu(message->header.opcode);
	uint32_t property=UINT32_MAX;
	uintn_t flags;
	bool matches;
	if(
		opcode==BATTMGR_BAT_PROPERTY_GET||opcode==BATTMGR_BAT_PROPERTY_SET||
		opcode==BATTMGR_USB_PROPERTY_GET||opcode==BATTMGR_USB_PROPERTY_SET||
		opcode==BATTMGR_WLS_PROPERTY_GET||opcode==BATTMGR_WLS_PROPERTY_SET
	){
		if(length<sizeof(message->header)+sizeof(message->intval.property))return false;
		property=qcom_pmic_glink_le32_to_cpu(message->intval.property);
	}
	flags=spinlock_lock_irqsave(&battmgr->state_lock);
	matches=battmgr->pending&&battmgr->pending_opcode==opcode&&
		(battmgr->pending_property==UINT32_MAX||battmgr->pending_property==property);
	spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
	return matches;
}

int qcom_battmgr_request(qcom_pmic_glink_battmgr *battmgr,const void *request,size_t length,uint32_t property){
	const qcom_pmic_glink_header *header=request;
	uintn_t flags;
	int r;
	if(unlikely(!battmgr||!request||length<sizeof(*header)))return EINVAL;
	if((r=mutex_lock(&battmgr->request_lock))!=0)return r;
	completion_reinit(&battmgr->response);
	flags=spinlock_lock_irqsave(&battmgr->state_lock);
	if(!battmgr->online||battmgr->stopping){
		spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
		mutex_unlock(&battmgr->request_lock);
		return ENOTCONN;
	}
	battmgr->pending=true;
	battmgr->pending_opcode=qcom_pmic_glink_le32_to_cpu(header->opcode);
	battmgr->pending_property=property;
	battmgr->response_error=0;
	spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
	if((r=qcom_pmic_glink_send(battmgr->client,request,length))!=0){
		qcom_battmgr_clear_pending(battmgr,r);
		mutex_unlock(&battmgr->request_lock);
		return r;
	}
	do{
		r=wait_for_completion_timeout(&battmgr->response,BATTMGR_REQUEST_TIMEOUT_MS);
	}while(r==EINTR);
	if(r==ETIMEDOUT)qcom_battmgr_clear_pending(battmgr,ETIMEDOUT);
	if(r==0||r==ETIMEDOUT){
		flags=spinlock_lock_irqsave(&battmgr->state_lock);
		r=battmgr->response_error;
		spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
	}
	mutex_unlock(&battmgr->request_lock);
	return r;
}

int qcom_battmgr_request_property(qcom_pmic_glink_battmgr *battmgr,uint32_t opcode,uint32_t property,uint32_t value){
	qcom_battmgr_property_request request;
	request=(qcom_battmgr_property_request){
		.header={
			.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
			.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP),
			.opcode=qcom_pmic_glink_cpu_to_le32(opcode),
		},
		.battery=0,
		.property=qcom_pmic_glink_cpu_to_le32(property),
		.value=qcom_pmic_glink_cpu_to_le32(value),
	};
	return qcom_battmgr_request(battmgr,&request,sizeof(request),property);
}

static void qcom_battmgr_notification(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t length){
	uint32_t notification;
	if(length!=sizeof(message->header)+sizeof(message->notification)){
		dev_warn(battmgr->dev,"ignoring malformed battery-manager notification");
		return;
	}
	notification=qcom_pmic_glink_le32_to_cpu(message->notification)&0xffU;
	switch(notification){
		case BATTMGR_NOTIF_BAT_INFO:
			battmgr->info.valid=false;
			/* fall through */
		case BATTMGR_NOTIF_BAT_STATUS:
		case BATTMGR_NOTIF_BAT_PROPERTY:
		case BATTMGR_NOTIF_BAT_CHARGING_STATE:
			if(battmgr->battery_supply)power_supply_changed(battmgr->battery_supply);
			break;
		case BATTMGR_NOTIF_USB_PROPERTY:
			if(battmgr->usb_supply)power_supply_changed(battmgr->usb_supply);
			break;
		case BATTMGR_NOTIF_WLS_PROPERTY:
			if(battmgr->wireless_supply)power_supply_changed(battmgr->wireless_supply);
			break;
		default:
			dev_dbg(battmgr->dev,"ignoring unknown battery-manager notification %#x",notification);
			break;
	}
}

void qcom_battmgr_receive(const void *data,size_t length,void *private){
	qcom_pmic_glink_battmgr *battmgr=private;
	const qcom_battmgr_message *message=data;
	uint32_t opcode;
	int r;
	if(unlikely(!battmgr||!data||length<sizeof(message->header)))return;
	if(qcom_pmic_glink_le32_to_cpu(message->header.owner)!=PMIC_GLINK_OWNER_BATTMGR)return;
	opcode=qcom_pmic_glink_le32_to_cpu(message->header.opcode);
	if(opcode==BATTMGR_NOTIFICATION){
		qcom_battmgr_notification(battmgr,message,length);
		return;
	}
	if(!qcom_battmgr_response_matches(battmgr,message,length))return;
	if(battmgr->variant==QCOM_BATTMGR_SC8280XP||battmgr->variant==QCOM_BATTMGR_X1E80100)
		r=qcom_battmgr_parse_sc8280xp(battmgr,message,length);
	else r=qcom_battmgr_parse_sm8350(battmgr,message,length);
	if(r!=ENOMSG)qcom_battmgr_clear_pending(battmgr,r);
}

void qcom_battmgr_state_change(bool online,void *private){
	qcom_pmic_glink_battmgr *battmgr=private;
	uintn_t flags;
	bool cancel=false;
	if(!battmgr)return;
	flags=spinlock_lock_irqsave(&battmgr->state_lock);
	if(!battmgr->stopping){
		battmgr->online=online;
		battmgr->enable_pending=online;
		if(!online&&battmgr->pending){
			battmgr->pending=false;
			battmgr->response_error=ECANCELED;
			cancel=true;
		}
	}
	spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
	if(cancel)complete_all(&battmgr->response);
	complete(&battmgr->event);
}

static int qcom_battmgr_enable_notifications(qcom_pmic_glink_battmgr *battmgr){
	qcom_battmgr_enable_request request;
	request=(qcom_battmgr_enable_request){
		.header={
			.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
			.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_NOTIFY),
			.opcode=qcom_pmic_glink_cpu_to_le32(BATTMGR_REQUEST_NOTIFICATION),
		},
	};
	return qcom_battmgr_request(battmgr,&request,sizeof(request),UINT32_MAX);
}

int qcom_battmgr_worker(void *argument){
	qcom_pmic_glink_battmgr *battmgr=argument;
	for(;;){
		uintn_t flags;
		bool enable,stopping;
		int r;
		do{
			r=wait_for_completion_handoff(&battmgr->event);
		}while(r==EINTR);
		flags=spinlock_lock_irqsave(&battmgr->state_lock);
		stopping=battmgr->stopping;
		enable=battmgr->online&&battmgr->enable_pending;
		battmgr->enable_pending=false;
		spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
		if(stopping)break;
		if(enable&&(r=qcom_battmgr_enable_notifications(battmgr))!=0)
			dev_warn(battmgr->dev,"failed to enable battery-manager notifications: %s",strerror(r));
	}
	return 0;
}
