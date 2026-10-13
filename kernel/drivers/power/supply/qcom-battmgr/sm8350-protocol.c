/* SPDX-License-Identifier: GPL-2.0-only */
/* Property battery-manager protocol used by SM8350, SM8550 and fallback SoCs. */

#define TAG "qcom-battmgr"
#include "qcom-battmgr.h"

static int qcom_battmgr_battery_property_id(enum power_supply_property property,uint32_t *id){
	switch(property){
		case POWER_SUPPLY_PROP_STATUS:*id=BATTMGR_BATT_STATUS;break;
		case POWER_SUPPLY_PROP_HEALTH:*id=BATTMGR_BATT_HEALTH;break;
		case POWER_SUPPLY_PROP_PRESENT:*id=BATTMGR_BATT_PRESENT;break;
		case POWER_SUPPLY_PROP_CHARGE_TYPE:*id=BATTMGR_BATT_CHARGE_TYPE;break;
		case POWER_SUPPLY_PROP_CAPACITY:*id=BATTMGR_BATT_CAPACITY;break;
		case POWER_SUPPLY_PROP_STATE_OF_HEALTH:*id=BATTMGR_BATT_SOH;break;
		case POWER_SUPPLY_PROP_VOLTAGE_OCV:*id=BATTMGR_BATT_VOLTAGE_OCV;break;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:*id=BATTMGR_BATT_VOLTAGE_NOW;break;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX:*id=BATTMGR_BATT_VOLTAGE_MAX;break;
		case POWER_SUPPLY_PROP_CURRENT_NOW:*id=BATTMGR_BATT_CURRENT_NOW;break;
		case POWER_SUPPLY_PROP_TEMP:*id=BATTMGR_BATT_TEMPERATURE;break;
		case POWER_SUPPLY_PROP_TECHNOLOGY:*id=BATTMGR_BATT_TECHNOLOGY;break;
		case POWER_SUPPLY_PROP_CHARGE_COUNTER:*id=BATTMGR_BATT_CHARGE_COUNTER;break;
		case POWER_SUPPLY_PROP_CYCLE_COUNT:*id=BATTMGR_BATT_CYCLE_COUNT;break;
		case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:*id=BATTMGR_BATT_CHARGE_FULL_DESIGN;break;
		case POWER_SUPPLY_PROP_CHARGE_FULL:*id=BATTMGR_BATT_CHARGE_FULL;break;
		case POWER_SUPPLY_PROP_MODEL_NAME:*id=BATTMGR_BATT_MODEL_NAME;break;
		case POWER_SUPPLY_PROP_TIME_TO_FULL_AVG:*id=BATTMGR_BATT_TIME_TO_FULL_AVG;break;
		case POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG:*id=BATTMGR_BATT_TIME_TO_EMPTY_AVG;break;
		case POWER_SUPPLY_PROP_INTERNAL_RESISTANCE:*id=BATTMGR_BATT_RESISTANCE;break;
		case POWER_SUPPLY_PROP_POWER_NOW:*id=BATTMGR_BATT_POWER_NOW;break;
		case POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD:*id=BATTMGR_BATT_CHARGE_CONTROL_START;break;
		case POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD:*id=BATTMGR_BATT_CHARGE_CONTROL_END;break;
		default:return ENOTSUP;
	}
	return 0;
}

int qcom_battmgr_update_sm8350_battery(qcom_pmic_glink_battmgr *battmgr,enum power_supply_property property){
	uint32_t id;
	int r;
	if((r=qcom_battmgr_battery_property_id(property,&id))!=0)return r;
	return qcom_battmgr_request_property(battmgr,BATTMGR_BAT_PROPERTY_GET,id,0);
}

int qcom_battmgr_update_sm8350_usb(qcom_pmic_glink_battmgr *battmgr,enum power_supply_property property){
	uint32_t id;
	switch(property){
		case POWER_SUPPLY_PROP_ONLINE:id=BATTMGR_USB_ONLINE;break;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:id=BATTMGR_USB_VOLTAGE_NOW;break;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX:id=BATTMGR_USB_VOLTAGE_MAX;break;
		case POWER_SUPPLY_PROP_CURRENT_NOW:id=BATTMGR_USB_CURRENT_NOW;break;
		case POWER_SUPPLY_PROP_CURRENT_MAX:id=BATTMGR_USB_CURRENT_MAX;break;
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:id=BATTMGR_USB_INPUT_CURRENT_LIMIT;break;
		case POWER_SUPPLY_PROP_USB_TYPE:id=BATTMGR_USB_TYPE;break;
		default:return ENOTSUP;
	}
	return qcom_battmgr_request_property(battmgr,BATTMGR_USB_PROPERTY_GET,id,0);
}

int qcom_battmgr_update_sm8350_wireless(qcom_pmic_glink_battmgr *battmgr,enum power_supply_property property){
	uint32_t id;
	switch(property){
		case POWER_SUPPLY_PROP_ONLINE:id=BATTMGR_WLS_ONLINE;break;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:id=BATTMGR_WLS_VOLTAGE_NOW;break;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX:id=BATTMGR_WLS_VOLTAGE_MAX;break;
		case POWER_SUPPLY_PROP_CURRENT_NOW:id=BATTMGR_WLS_CURRENT_NOW;break;
		case POWER_SUPPLY_PROP_CURRENT_MAX:id=BATTMGR_WLS_CURRENT_MAX;break;
		default:return ENOTSUP;
	}
	return qcom_battmgr_request_property(battmgr,BATTMGR_WLS_PROPERTY_GET,id,0);
}

static int qcom_battmgr_parse_battery_property(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t payload_length){
	uint32_t property=qcom_pmic_glink_le32_to_cpu(message->intval.property);
	uint32_t value;
	if(property==BATTMGR_BATT_MODEL_NAME){
		if(payload_length<sizeof(message->strval))return ENODATA;
		memcpy(battmgr->info.model_number,message->strval.model,BATTMGR_STRING_LEN);
		battmgr->info.model_number[BATTMGR_STRING_LEN-1U]=0;
		return 0;
	}
	if(payload_length<sizeof(message->intval))return ENODATA;
	if(qcom_pmic_glink_le32_to_cpu(message->intval.result))return EIO;
	value=qcom_pmic_glink_le32_to_cpu(message->intval.value);
	switch(property){
		case BATTMGR_BATT_STATUS:battmgr->status.status=value;break;
		case BATTMGR_BATT_HEALTH:battmgr->status.health=value;break;
		case BATTMGR_BATT_PRESENT:battmgr->info.present=value;break;
		case BATTMGR_BATT_CHARGE_TYPE:battmgr->info.charge_type=value;break;
		case BATTMGR_BATT_CAPACITY:battmgr->status.percent=value/100U;break;
		case BATTMGR_BATT_SOH:battmgr->status.state_of_health=value;break;
		case BATTMGR_BATT_VOLTAGE_OCV:battmgr->status.voltage_ocv=value;break;
		case BATTMGR_BATT_VOLTAGE_NOW:battmgr->status.voltage_now=value;break;
		case BATTMGR_BATT_VOLTAGE_MAX:battmgr->info.voltage_max=value;break;
		case BATTMGR_BATT_CURRENT_NOW:battmgr->status.current_now=(int32_t)value;break;
		case BATTMGR_BATT_TEMPERATURE:battmgr->status.temperature=(value+5U)/10U;break;
		case BATTMGR_BATT_TECHNOLOGY:battmgr->info.technology=(unsigned char)value;break;
		case BATTMGR_BATT_CHARGE_COUNTER:battmgr->info.charge_count=value;break;
		case BATTMGR_BATT_CYCLE_COUNT:battmgr->info.cycle_count=value;break;
		case BATTMGR_BATT_CHARGE_FULL_DESIGN:battmgr->info.design_capacity=value;break;
		case BATTMGR_BATT_CHARGE_FULL:battmgr->info.last_full_capacity=value;break;
		case BATTMGR_BATT_TIME_TO_FULL_AVG:battmgr->status.charge_time=value;break;
		case BATTMGR_BATT_TIME_TO_EMPTY_AVG:battmgr->status.discharge_time=value;break;
		case BATTMGR_BATT_RESISTANCE:battmgr->status.resistance=value;break;
		case BATTMGR_BATT_POWER_NOW:battmgr->status.power_now=(int32_t)value;break;
		case BATTMGR_BATT_CHARGE_CONTROL_START:battmgr->info.charge_control_start=value;break;
		case BATTMGR_BATT_CHARGE_CONTROL_END:battmgr->info.charge_control_end=value;break;
		default:return ENOMSG;
	}
	return 0;
}

static int qcom_battmgr_parse_usb_property(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t payload_length){
	uint32_t property,value;
	if(payload_length<sizeof(message->intval))return ENODATA;
	if(qcom_pmic_glink_le32_to_cpu(message->intval.result))return EIO;
	property=qcom_pmic_glink_le32_to_cpu(message->intval.property);
	value=qcom_pmic_glink_le32_to_cpu(message->intval.value);
	switch(property){
		case BATTMGR_USB_ONLINE:battmgr->usb.online=value;break;
		case BATTMGR_USB_VOLTAGE_NOW:battmgr->usb.voltage_now=value;break;
		case BATTMGR_USB_VOLTAGE_MAX:battmgr->usb.voltage_max=value;break;
		case BATTMGR_USB_CURRENT_NOW:battmgr->usb.current_now=value;break;
		case BATTMGR_USB_CURRENT_MAX:battmgr->usb.current_max=value;break;
		case BATTMGR_USB_INPUT_CURRENT_LIMIT:battmgr->usb.current_limit=value;break;
		case BATTMGR_USB_TYPE:battmgr->usb.usb_type=value;break;
		default:return ENOMSG;
	}
	return 0;
}

static int qcom_battmgr_parse_wireless_property(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t payload_length){
	uint32_t property,value;
	if(payload_length<sizeof(message->intval))return ENODATA;
	if(qcom_pmic_glink_le32_to_cpu(message->intval.result))return EIO;
	property=qcom_pmic_glink_le32_to_cpu(message->intval.property);
	value=qcom_pmic_glink_le32_to_cpu(message->intval.value);
	switch(property){
		case BATTMGR_WLS_ONLINE:battmgr->wireless.online=value;break;
		case BATTMGR_WLS_VOLTAGE_NOW:battmgr->wireless.voltage_now=value;break;
		case BATTMGR_WLS_VOLTAGE_MAX:battmgr->wireless.voltage_max=value;break;
		case BATTMGR_WLS_CURRENT_NOW:battmgr->wireless.current_now=value;break;
		case BATTMGR_WLS_CURRENT_MAX:battmgr->wireless.current_max=value;break;
		default:return ENOMSG;
	}
	return 0;
}

int qcom_battmgr_parse_sm8350(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t length){
	uint32_t opcode=qcom_pmic_glink_le32_to_cpu(message->header.opcode);
	size_t payload_length=length-sizeof(message->header);
	if(payload_length<sizeof(uint32_t))return ENODATA;
	switch(opcode){
		case BATTMGR_BAT_PROPERTY_GET:
			return qcom_battmgr_parse_battery_property(battmgr,message,payload_length);
		case BATTMGR_USB_PROPERTY_GET:
			return qcom_battmgr_parse_usb_property(battmgr,message,payload_length);
		case BATTMGR_WLS_PROPERTY_GET:
			return qcom_battmgr_parse_wireless_property(battmgr,message,payload_length);
		case BATTMGR_REQUEST_NOTIFICATION:
		case BATTMGR_CHG_CTRL_LIMIT_EN:
			return 0;
		default:
			return ENOMSG;
	}
}
