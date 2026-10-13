/* SPDX-License-Identifier: GPL-2.0-only */
/* Direct battery-manager protocol used by SC8180X, SC8280XP and X1E80100. */

#define TAG "qcom-battmgr"
#include "qcom-battmgr.h"

static int qcom_battmgr_update_info(qcom_pmic_glink_battmgr *battmgr){
	qcom_battmgr_update_request request;
	request=(qcom_battmgr_update_request){
		.header={
			.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
			.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP),
			.opcode=qcom_pmic_glink_cpu_to_le32(BATTMGR_BAT_INFO),
		},
	};
	return qcom_battmgr_request(battmgr,&request,sizeof(request),UINT32_MAX);
}

static int qcom_battmgr_update_status(qcom_pmic_glink_battmgr *battmgr){
	qcom_battmgr_update_request request;
	request=(qcom_battmgr_update_request){
		.header={
			.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
			.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP),
			.opcode=qcom_pmic_glink_cpu_to_le32(BATTMGR_BAT_STATUS),
		},
	};
	return qcom_battmgr_request(battmgr,&request,sizeof(request),UINT32_MAX);
}

static int qcom_battmgr_update_charge_time(qcom_pmic_glink_battmgr *battmgr){
	qcom_battmgr_charge_time_request request;
	request=(qcom_battmgr_charge_time_request){
		.header={
			.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
			.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP),
			.opcode=qcom_pmic_glink_cpu_to_le32(BATTMGR_BAT_CHARGE_TIME),
		},
		.percent=qcom_pmic_glink_cpu_to_le32(100U),
	};
	return qcom_battmgr_request(battmgr,&request,sizeof(request),UINT32_MAX);
}

static int qcom_battmgr_update_discharge_time(qcom_pmic_glink_battmgr *battmgr){
	qcom_battmgr_discharge_time_request request;
	request=(qcom_battmgr_discharge_time_request){
		.header={
			.owner=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_BATTMGR),
			.type=qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_REQ_RESP),
			.opcode=qcom_pmic_glink_cpu_to_le32(BATTMGR_BAT_DISCHARGE_TIME),
		},
	};
	return qcom_battmgr_request(battmgr,&request,sizeof(request),UINT32_MAX);
}

int qcom_battmgr_update_sc8280xp(qcom_pmic_glink_battmgr *battmgr,enum power_supply_property property){
	int r;
	if(!battmgr->info.valid){
		if((r=qcom_battmgr_update_info(battmgr))!=0)return r;
		battmgr->info.valid=true;
	}
	if((r=qcom_battmgr_update_status(battmgr))!=0)return r;
	if(property==POWER_SUPPLY_PROP_TIME_TO_FULL_AVG){
		if((r=qcom_battmgr_update_charge_time(battmgr))!=0)return ENODATA;
	}
	if(property==POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG){
		if((r=qcom_battmgr_update_discharge_time(battmgr))!=0)return ENODATA;
	}
	return 0;
}

static void qcom_battmgr_copy_firmware_string(char *destination,const char *source){
	size_t length=(uint8_t)source[0];
	if(length<BATTMGR_STRING_LEN&&length==strnlen(source+1,BATTMGR_STRING_LEN-1U)){
		memcpy(destination,source+1,length);
		destination[length]=0;
		return;
	}
	memcpy(destination,source,BATTMGR_STRING_LEN);
	destination[BATTMGR_STRING_LEN-1U]=0;
}

static unsigned qcom_battmgr_parse_technology(const char *chemistry){
	if(!strncmp(chemistry,"LIO",BATTMGR_CHEMISTRY_LEN)||!strncmp(chemistry,"OOI",BATTMGR_CHEMISTRY_LEN))
		return POWER_SUPPLY_TECHNOLOGY_LION;
	if(!strncmp(chemistry,"LIP",BATTMGR_CHEMISTRY_LEN)||!strncmp(chemistry,"LiP",BATTMGR_CHEMISTRY_LEN))
		return POWER_SUPPLY_TECHNOLOGY_LIPO;
	return POWER_SUPPLY_TECHNOLOGY_UNKNOWN;
}

static uint16_t qcom_battmgr_le16_to_cpu(uint16_t value){
	#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
	#else
	return value;
	#endif
}

static int qcom_battmgr_parse_info(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t payload_length){
	uint32_t unit;
	if(payload_length!=sizeof(message->info)&&payload_length!=sizeof(message->info)+sizeof(uint32_t))return ENODATA;
	unit=qcom_pmic_glink_le32_to_cpu(message->info.power_unit);
	if(unit>QCOM_BATTMGR_UNIT_MAH)return ENODATA;
	battmgr->unit=(qcom_battmgr_unit)unit;
	battmgr->info.present=true;
	battmgr->info.design_capacity=qcom_pmic_glink_le32_to_cpu(message->info.design_capacity)*1000U;
	battmgr->info.last_full_capacity=qcom_pmic_glink_le32_to_cpu(message->info.last_full_capacity)*1000U;
	battmgr->info.voltage_max_design=qcom_pmic_glink_le32_to_cpu(message->info.design_voltage)*1000U;
	battmgr->info.capacity_low=qcom_pmic_glink_le32_to_cpu(message->info.capacity_low)*1000U;
	battmgr->info.capacity_warning=qcom_pmic_glink_le32_to_cpu(message->info.capacity_warning)*1000U;
	battmgr->info.cycle_count=qcom_pmic_glink_le32_to_cpu(message->info.cycle_count);
	qcom_battmgr_copy_firmware_string(battmgr->info.model_number,message->info.model_number);
	qcom_battmgr_copy_firmware_string(battmgr->info.serial_number,message->info.serial_number);
	qcom_battmgr_copy_firmware_string(battmgr->info.oem_info,message->info.oem_info);
	battmgr->info.technology=qcom_battmgr_parse_technology(message->info.battery_chemistry);
	battmgr->info.day=message->info.day;
	battmgr->info.month=message->info.month;
	battmgr->info.year=qcom_battmgr_le16_to_cpu(message->info.year);
	return 0;
}

static int qcom_battmgr_parse_status(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t payload_length){
	uint32_t capacity,source,state,temperature;
	int64_t power;
	if(payload_length!=sizeof(message->status))return ENODATA;
	state=qcom_pmic_glink_le32_to_cpu(message->status.battery_state);
	if(state&BIT(0))battmgr->status.status=POWER_SUPPLY_STATUS_DISCHARGING;
	else if(state&BIT(1))battmgr->status.status=POWER_SUPPLY_STATUS_CHARGING;
	else battmgr->status.status=POWER_SUPPLY_STATUS_NOT_CHARGING;
	capacity=qcom_pmic_glink_le32_to_cpu(message->status.capacity);
	battmgr->status.capacity=capacity*1000U;
	power=(int64_t)(int32_t)qcom_pmic_glink_le32_to_cpu(message->status.rate)*1000;
	battmgr->status.power_now=(int)MAX((int64_t)INT_MIN,MIN(power,(int64_t)INT_MAX));
	battmgr->status.voltage_now=qcom_pmic_glink_le32_to_cpu(message->status.battery_voltage)*1000U;
	temperature=qcom_pmic_glink_le32_to_cpu(message->status.temperature);
	battmgr->status.temperature=(temperature+5U)/10U;
	source=qcom_pmic_glink_le32_to_cpu(message->status.charging_source);
	battmgr->ac.online=source==BATTMGR_CHARGING_SOURCE_AC;
	battmgr->usb.online=source==BATTMGR_CHARGING_SOURCE_USB;
	battmgr->wireless.online=source==BATTMGR_CHARGING_SOURCE_WIRELESS;
	if(battmgr->info.last_full_capacity)
		battmgr->status.percent=100U*capacity/(battmgr->info.last_full_capacity/1000U);
	else battmgr->status.percent=UINT_MAX;
	return 0;
}

int qcom_battmgr_parse_sc8280xp(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t length){
	uint32_t opcode=qcom_pmic_glink_le32_to_cpu(message->header.opcode);
	size_t payload_length=length-sizeof(message->header);
	if(payload_length<sizeof(uint32_t))return ENODATA;
	switch(opcode){
		case BATTMGR_REQUEST_NOTIFICATION:
		case BATTMGR_CHG_CTRL_LIMIT_EN:
			return 0;
		case BATTMGR_BAT_INFO:
			return qcom_battmgr_parse_info(battmgr,message,payload_length);
		case BATTMGR_BAT_STATUS:
			return qcom_battmgr_parse_status(battmgr,message,payload_length);
		case BATTMGR_BAT_DISCHARGE_TIME:
			battmgr->status.discharge_time=qcom_pmic_glink_le32_to_cpu(message->time);
			return 0;
		case BATTMGR_BAT_CHARGE_TIME:
			battmgr->status.charge_time=qcom_pmic_glink_le32_to_cpu(message->time);
			return 0;
		default:
			return ENOMSG;
	}
}
