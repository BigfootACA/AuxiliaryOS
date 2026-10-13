/* SPDX-License-Identifier: GPL-2.0-only */
/* Linux power-supply property access for Qualcomm PMIC-GLINK battery manager. */

#define TAG "qcom-battmgr"
#include "qcom-battmgr.h"

static bool qcom_battmgr_is_online(qcom_pmic_glink_battmgr *battmgr){
	uintn_t flags=spinlock_lock_irqsave(&battmgr->state_lock);
	bool online=battmgr->online&&!battmgr->stopping;
	spinlock_unlock_irqrestore(&battmgr->state_lock,flags);
	return online;
}

int qcom_battmgr_battery_get(power_supply *supply,enum power_supply_property property,union power_supply_propval *value){
	qcom_pmic_glink_battmgr *battmgr=power_supply_get_drvdata(supply);
	int r;
	if(unlikely(!battmgr||!value))return EINVAL;
	if(!qcom_battmgr_is_online(battmgr))return EAGAIN;
	if(battmgr->variant==QCOM_BATTMGR_SC8280XP||battmgr->variant==QCOM_BATTMGR_X1E80100)
		r=qcom_battmgr_update_sc8280xp(battmgr,property);
	else r=qcom_battmgr_update_sm8350_battery(battmgr,property);
	if(r)return r;
	switch(property){
		case POWER_SUPPLY_PROP_STATUS:value->intval=(int)battmgr->status.status;break;
		case POWER_SUPPLY_PROP_CHARGE_TYPE:value->intval=(int)battmgr->info.charge_type;break;
		case POWER_SUPPLY_PROP_HEALTH:value->intval=(int)battmgr->status.health;break;
		case POWER_SUPPLY_PROP_PRESENT:value->intval=battmgr->info.present;break;
		case POWER_SUPPLY_PROP_TECHNOLOGY:value->intval=battmgr->info.technology;break;
		case POWER_SUPPLY_PROP_CYCLE_COUNT:value->intval=(int)battmgr->info.cycle_count;break;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:value->intval=(int)battmgr->info.voltage_max_design;break;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX:value->intval=(int)battmgr->info.voltage_max;break;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:value->intval=(int)battmgr->status.voltage_now;break;
		case POWER_SUPPLY_PROP_VOLTAGE_OCV:value->intval=(int)battmgr->status.voltage_ocv;break;
		case POWER_SUPPLY_PROP_CURRENT_NOW:value->intval=battmgr->status.current_now;break;
		case POWER_SUPPLY_PROP_POWER_NOW:value->intval=battmgr->status.power_now;break;
		case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
			if(battmgr->unit!=QCOM_BATTMGR_UNIT_MAH)return ENODATA;
			value->intval=(int)battmgr->info.design_capacity;
			break;
		case POWER_SUPPLY_PROP_CHARGE_FULL:
			if(battmgr->unit!=QCOM_BATTMGR_UNIT_MAH)return ENODATA;
			value->intval=(int)battmgr->info.last_full_capacity;
			break;
		case POWER_SUPPLY_PROP_CHARGE_EMPTY:
			if(battmgr->unit!=QCOM_BATTMGR_UNIT_MAH)return ENODATA;
			value->intval=(int)battmgr->info.capacity_low;
			break;
		case POWER_SUPPLY_PROP_CHARGE_NOW:
			if(battmgr->unit!=QCOM_BATTMGR_UNIT_MAH)return ENODATA;
			value->intval=(int)battmgr->status.capacity;
			break;
		case POWER_SUPPLY_PROP_CHARGE_COUNTER:value->intval=(int)battmgr->info.charge_count;break;
		case POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN:
			if(battmgr->unit!=QCOM_BATTMGR_UNIT_MWH)return ENODATA;
			value->intval=(int)battmgr->info.design_capacity;
			break;
		case POWER_SUPPLY_PROP_ENERGY_FULL:
			if(battmgr->unit!=QCOM_BATTMGR_UNIT_MWH)return ENODATA;
			value->intval=(int)battmgr->info.last_full_capacity;
			break;
		case POWER_SUPPLY_PROP_ENERGY_EMPTY:
			if(battmgr->unit!=QCOM_BATTMGR_UNIT_MWH)return ENODATA;
			value->intval=(int)battmgr->info.capacity_low;
			break;
		case POWER_SUPPLY_PROP_ENERGY_NOW:
			if(battmgr->unit!=QCOM_BATTMGR_UNIT_MWH)return ENODATA;
			value->intval=(int)battmgr->status.capacity;
			break;
		case POWER_SUPPLY_PROP_CAPACITY:
			if(battmgr->status.percent==UINT_MAX)return ENODATA;
			value->intval=(int)battmgr->status.percent;
			break;
		case POWER_SUPPLY_PROP_TEMP:value->intval=(int)battmgr->status.temperature;break;
		case POWER_SUPPLY_PROP_INTERNAL_RESISTANCE:value->intval=(int)battmgr->status.resistance;break;
		case POWER_SUPPLY_PROP_STATE_OF_HEALTH:value->intval=(int)battmgr->status.state_of_health;break;
		case POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG:value->intval=(int)battmgr->status.discharge_time;break;
		case POWER_SUPPLY_PROP_TIME_TO_FULL_AVG:value->intval=(int)battmgr->status.charge_time;break;
		case POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD:value->intval=(int)battmgr->info.charge_control_start;break;
		case POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD:value->intval=(int)battmgr->info.charge_control_end;break;
		case POWER_SUPPLY_PROP_MANUFACTURE_YEAR:value->intval=battmgr->info.year;break;
		case POWER_SUPPLY_PROP_MANUFACTURE_MONTH:value->intval=battmgr->info.month;break;
		case POWER_SUPPLY_PROP_MANUFACTURE_DAY:value->intval=battmgr->info.day;break;
		case POWER_SUPPLY_PROP_MODEL_NAME:value->strval=battmgr->info.model_number;break;
		case POWER_SUPPLY_PROP_MANUFACTURER:value->strval=battmgr->info.oem_info;break;
		case POWER_SUPPLY_PROP_SERIAL_NUMBER:value->strval=battmgr->info.serial_number;break;
		default:return ENOTSUP;
	}
	return 0;
}

static int qcom_battmgr_set_charge_control(qcom_pmic_glink_battmgr *battmgr,uint32_t target,uint32_t delta){
	qcom_battmgr_charge_control_request request;
	request=(qcom_battmgr_charge_control_request){
		.header={
			.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
			.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP),
			.opcode=qcom_pmic_glink_cpu_to_le32(BATTMGR_CHG_CTRL_LIMIT_EN),
		},
		.enable=qcom_pmic_glink_cpu_to_le32(1U),
		.target_soc=qcom_pmic_glink_cpu_to_le32(target),
		.delta_soc=qcom_pmic_glink_cpu_to_le32(delta),
	};
	return qcom_battmgr_request(battmgr,&request,sizeof(request),UINT32_MAX);
}

static int qcom_battmgr_set_charge_start(qcom_pmic_glink_battmgr *battmgr,int requested){
	uint32_t delta,target;
	int r;
	requested=MAX((int)BATTMGR_CHARGE_START_MIN,MIN(requested,(int)BATTMGR_CHARGE_START_MAX));
	if((unsigned)requested>battmgr->info.charge_control_end){
		target=MIN((uint32_t)requested+BATTMGR_CHARGE_DELTA,BATTMGR_CHARGE_END_MAX);
		delta=MIN(target-(uint32_t)requested,BATTMGR_CHARGE_DELTA);
	}else{
		target=battmgr->info.charge_control_end;
		delta=target-(uint32_t)requested;
	}
	if((r=qcom_battmgr_set_charge_control(battmgr,target,delta))!=0)return r;
	battmgr->info.charge_control_start=(unsigned)requested;
	battmgr->info.charge_control_end=target;
	return 0;
}

static int qcom_battmgr_set_charge_end(qcom_pmic_glink_battmgr *battmgr,int requested){
	uint32_t delta=BATTMGR_CHARGE_DELTA;
	int r;
	requested=MAX((int)BATTMGR_CHARGE_END_MIN,MIN(requested,(int)BATTMGR_CHARGE_END_MAX));
	if(battmgr->info.charge_control_start&&(unsigned)requested>battmgr->info.charge_control_start)
		delta=(unsigned)requested-battmgr->info.charge_control_start;
	if((r=qcom_battmgr_set_charge_control(battmgr,(uint32_t)requested,delta))!=0)return r;
	battmgr->info.charge_control_start=(unsigned)requested-delta;
	battmgr->info.charge_control_end=(unsigned)requested;
	return 0;
}

int qcom_battmgr_battery_set(power_supply *supply,enum power_supply_property property,const union power_supply_propval *value){
	qcom_pmic_glink_battmgr *battmgr=power_supply_get_drvdata(supply);
	if(unlikely(!battmgr||!value))return EINVAL;
	if(!qcom_battmgr_is_online(battmgr))return EAGAIN;
	if(property==POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD)
		return qcom_battmgr_set_charge_start(battmgr,value->intval);
	if(property==POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD)
		return qcom_battmgr_set_charge_end(battmgr,value->intval);
	return ENOTSUP;
}

int qcom_battmgr_battery_writeable(power_supply *supply,enum power_supply_property property){
	(void)supply;
	return property==POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD||
		property==POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD;
}

int qcom_battmgr_ac_get(power_supply *supply,enum power_supply_property property,union power_supply_propval *value){
	qcom_pmic_glink_battmgr *battmgr=power_supply_get_drvdata(supply);
	int r;
	if(unlikely(!battmgr||!value))return EINVAL;
	if(property!=POWER_SUPPLY_PROP_ONLINE)return ENOTSUP;
	if(!qcom_battmgr_is_online(battmgr))return EAGAIN;
	if((r=qcom_battmgr_update_sc8280xp(battmgr,property))!=0)return r;
	value->intval=battmgr->ac.online;
	return 0;
}

int qcom_battmgr_usb_get(power_supply *supply,enum power_supply_property property,union power_supply_propval *value){
	qcom_pmic_glink_battmgr *battmgr=power_supply_get_drvdata(supply);
	int r;
	if(unlikely(!battmgr||!value))return EINVAL;
	if(!qcom_battmgr_is_online(battmgr))return EAGAIN;
	if(battmgr->variant==QCOM_BATTMGR_SC8280XP||battmgr->variant==QCOM_BATTMGR_X1E80100)
		r=qcom_battmgr_update_sc8280xp(battmgr,property);
	else r=qcom_battmgr_update_sm8350_usb(battmgr,property);
	if(r)return r;
	switch(property){
		case POWER_SUPPLY_PROP_ONLINE:value->intval=battmgr->usb.online;break;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:value->intval=(int)battmgr->usb.voltage_now;break;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX:value->intval=(int)battmgr->usb.voltage_max;break;
		case POWER_SUPPLY_PROP_CURRENT_NOW:value->intval=(int)battmgr->usb.current_now;break;
		case POWER_SUPPLY_PROP_CURRENT_MAX:value->intval=(int)battmgr->usb.current_max;break;
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:value->intval=(int)battmgr->usb.current_limit;break;
		case POWER_SUPPLY_PROP_USB_TYPE:value->intval=(int)battmgr->usb.usb_type;break;
		default:return ENOTSUP;
	}
	return 0;
}

int qcom_battmgr_wireless_get(power_supply *supply,enum power_supply_property property,union power_supply_propval *value){
	qcom_pmic_glink_battmgr *battmgr=power_supply_get_drvdata(supply);
	int r;
	if(unlikely(!battmgr||!value))return EINVAL;
	if(!qcom_battmgr_is_online(battmgr))return EAGAIN;
	if(battmgr->variant==QCOM_BATTMGR_SC8280XP||battmgr->variant==QCOM_BATTMGR_X1E80100)
		r=qcom_battmgr_update_sc8280xp(battmgr,property);
	else r=qcom_battmgr_update_sm8350_wireless(battmgr,property);
	if(r)return r;
	switch(property){
		case POWER_SUPPLY_PROP_ONLINE:value->intval=battmgr->wireless.online;break;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:value->intval=(int)battmgr->wireless.voltage_now;break;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX:value->intval=(int)battmgr->wireless.voltage_max;break;
		case POWER_SUPPLY_PROP_CURRENT_NOW:value->intval=(int)battmgr->wireless.current_now;break;
		case POWER_SUPPLY_PROP_CURRENT_MAX:value->intval=(int)battmgr->wireless.current_max;break;
		default:return ENOTSUP;
	}
	return 0;
}
