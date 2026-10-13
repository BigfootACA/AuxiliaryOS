/* SPDX-License-Identifier: GPL-2.0-only */
/* Power-supply descriptors and registration for Qualcomm battery manager. */

#define TAG "qcom-battmgr"
#include "qcom-battmgr.h"

static const enum power_supply_property sc8280xp_battery_properties[]={
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_EMPTY,
	POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN,
	POWER_SUPPLY_PROP_ENERGY_FULL,
	POWER_SUPPLY_PROP_ENERGY_EMPTY,
	POWER_SUPPLY_PROP_ENERGY_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_MANUFACTURE_YEAR,
	POWER_SUPPLY_PROP_MANUFACTURE_MONTH,
	POWER_SUPPLY_PROP_MANUFACTURE_DAY,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_SERIAL_NUMBER,
};

static const enum power_supply_property x1e80100_battery_properties[]={
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_EMPTY,
	POWER_SUPPLY_PROP_CHARGE_NOW,
	POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN,
	POWER_SUPPLY_PROP_ENERGY_FULL,
	POWER_SUPPLY_PROP_ENERGY_EMPTY,
	POWER_SUPPLY_PROP_ENERGY_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_MANUFACTURE_YEAR,
	POWER_SUPPLY_PROP_MANUFACTURE_MONTH,
	POWER_SUPPLY_PROP_MANUFACTURE_DAY,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_SERIAL_NUMBER,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD,
};

static const enum power_supply_property sm8350_battery_properties[]={
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_TIME_TO_FULL_AVG,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG,
	POWER_SUPPLY_PROP_INTERNAL_RESISTANCE,
	POWER_SUPPLY_PROP_STATE_OF_HEALTH,
	POWER_SUPPLY_PROP_POWER_NOW,
};

static const enum power_supply_property sm8550_battery_properties[]={
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_TIME_TO_FULL_AVG,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG,
	POWER_SUPPLY_PROP_INTERNAL_RESISTANCE,
	POWER_SUPPLY_PROP_STATE_OF_HEALTH,
	POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_START_THRESHOLD,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD,
};

static const enum power_supply_property ac_properties[]={
	POWER_SUPPLY_PROP_ONLINE,
};

static const enum power_supply_property sc8280xp_usb_properties[]={
	POWER_SUPPLY_PROP_ONLINE,
};

static const enum power_supply_property sm8350_usb_properties[]={
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_USB_TYPE,
};

static const enum power_supply_property sc8280xp_wireless_properties[]={
	POWER_SUPPLY_PROP_ONLINE,
};

static const enum power_supply_property sm8350_wireless_properties[]={
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
};

#define BATTMGR_USB_TYPES (BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN)|BIT(POWER_SUPPLY_USB_TYPE_SDP)| \
	BIT(POWER_SUPPLY_USB_TYPE_DCP)|BIT(POWER_SUPPLY_USB_TYPE_CDP)|BIT(POWER_SUPPLY_USB_TYPE_ACA)| \
	BIT(POWER_SUPPLY_USB_TYPE_C)|BIT(POWER_SUPPLY_USB_TYPE_PD)|BIT(POWER_SUPPLY_USB_TYPE_PD_DRP)| \
	BIT(POWER_SUPPLY_USB_TYPE_PD_PPS)|BIT(POWER_SUPPLY_USB_TYPE_APPLE_BRICK_ID))

static const power_supply_desc sc8280xp_battery_desc={
	.name="qcom-battmgr-bat",
	.type=POWER_SUPPLY_TYPE_BATTERY,
	.properties=sc8280xp_battery_properties,
	.num_properties=ARRAY_SIZE(sc8280xp_battery_properties),
	.get_property=qcom_battmgr_battery_get,
};

static const power_supply_desc x1e80100_battery_desc={
	.name="qcom-battmgr-bat",
	.type=POWER_SUPPLY_TYPE_BATTERY,
	.properties=x1e80100_battery_properties,
	.num_properties=ARRAY_SIZE(x1e80100_battery_properties),
	.get_property=qcom_battmgr_battery_get,
	.set_property=qcom_battmgr_battery_set,
	.property_is_writeable=qcom_battmgr_battery_writeable,
};

static const power_supply_desc sm8350_battery_desc={
	.name="qcom-battmgr-bat",
	.type=POWER_SUPPLY_TYPE_BATTERY,
	.properties=sm8350_battery_properties,
	.num_properties=ARRAY_SIZE(sm8350_battery_properties),
	.get_property=qcom_battmgr_battery_get,
};

static const power_supply_desc sm8550_battery_desc={
	.name="qcom-battmgr-bat",
	.type=POWER_SUPPLY_TYPE_BATTERY,
	.properties=sm8550_battery_properties,
	.num_properties=ARRAY_SIZE(sm8550_battery_properties),
	.get_property=qcom_battmgr_battery_get,
	.set_property=qcom_battmgr_battery_set,
	.property_is_writeable=qcom_battmgr_battery_writeable,
};

static const power_supply_desc ac_desc={
	.name="qcom-battmgr-ac",
	.type=POWER_SUPPLY_TYPE_MAINS,
	.properties=ac_properties,
	.num_properties=ARRAY_SIZE(ac_properties),
	.get_property=qcom_battmgr_ac_get,
};

static const power_supply_desc sc8280xp_usb_desc={
	.name="qcom-battmgr-usb",
	.type=POWER_SUPPLY_TYPE_USB,
	.properties=sc8280xp_usb_properties,
	.num_properties=ARRAY_SIZE(sc8280xp_usb_properties),
	.usb_types=BATTMGR_USB_TYPES,
	.get_property=qcom_battmgr_usb_get,
};

static const power_supply_desc sm8350_usb_desc={
	.name="qcom-battmgr-usb",
	.type=POWER_SUPPLY_TYPE_USB,
	.properties=sm8350_usb_properties,
	.num_properties=ARRAY_SIZE(sm8350_usb_properties),
	.usb_types=BATTMGR_USB_TYPES,
	.get_property=qcom_battmgr_usb_get,
};

static const power_supply_desc sc8280xp_wireless_desc={
	.name="qcom-battmgr-wls",
	.type=POWER_SUPPLY_TYPE_WIRELESS,
	.properties=sc8280xp_wireless_properties,
	.num_properties=ARRAY_SIZE(sc8280xp_wireless_properties),
	.get_property=qcom_battmgr_wireless_get,
};

static const power_supply_desc sm8350_wireless_desc={
	.name="qcom-battmgr-wls",
	.type=POWER_SUPPLY_TYPE_WIRELESS,
	.properties=sm8350_wireless_properties,
	.num_properties=ARRAY_SIZE(sm8350_wireless_properties),
	.get_property=qcom_battmgr_wireless_get,
};

static const power_supply_desc *qcom_battmgr_battery_desc(qcom_battmgr_variant variant){
	switch(variant){
		case QCOM_BATTMGR_SC8280XP:return &sc8280xp_battery_desc;
		case QCOM_BATTMGR_SM8550:return &sm8550_battery_desc;
		case QCOM_BATTMGR_X1E80100:return &x1e80100_battery_desc;
		default:return &sm8350_battery_desc;
	}
}

int qcom_battmgr_register_supplies(qcom_pmic_glink_battmgr *battmgr){
	const power_supply_desc *battery_desc=qcom_battmgr_battery_desc(battmgr->variant);
	bool direct=battmgr->variant==QCOM_BATTMGR_SC8280XP||battmgr->variant==QCOM_BATTMGR_X1E80100;
	power_supply_config config={
		.dev=battmgr->dev,
		.of_node=&battmgr->dev->of,
		.driver_data=battmgr,
	};
	battmgr->battery_supply=power_supply_register(battmgr->dev,battery_desc,&config);
	if(!battmgr->battery_supply)return errno?:EIO;
	if(direct){
		battmgr->ac_supply=power_supply_register(battmgr->dev,&ac_desc,&config);
		if(!battmgr->ac_supply)goto fail;
	}
	battmgr->usb_supply=power_supply_register(
		battmgr->dev,
		direct?&sc8280xp_usb_desc:&sm8350_usb_desc,
		&config
	);
	if(!battmgr->usb_supply)goto fail;
	battmgr->wireless_supply=power_supply_register(
		battmgr->dev,
		direct?&sc8280xp_wireless_desc:&sm8350_wireless_desc,
		&config
	);
	if(!battmgr->wireless_supply)goto fail;
	return 0;
fail:
	{
		int r=errno?:EIO;
		(void)qcom_battmgr_unregister_supplies(battmgr);
		return r;
	}
}

int qcom_battmgr_unregister_supplies(qcom_pmic_glink_battmgr *battmgr){
	int first=0,r;
	if(unlikely(!battmgr))return EINVAL;
	if(battmgr->wireless_supply){
		r=power_supply_unregister(battmgr->wireless_supply);
		if(r&&!first)first=r;
		else if(!r)battmgr->wireless_supply=NULL;
	}
	if(battmgr->usb_supply){
		r=power_supply_unregister(battmgr->usb_supply);
		if(r&&!first)first=r;
		else if(!r)battmgr->usb_supply=NULL;
	}
	if(battmgr->ac_supply){
		r=power_supply_unregister(battmgr->ac_supply);
		if(r&&!first)first=r;
		else if(!r)battmgr->ac_supply=NULL;
	}
	if(battmgr->battery_supply){
		r=power_supply_unregister(battmgr->battery_supply);
		if(r&&!first)first=r;
		else if(!r)battmgr->battery_supply=NULL;
	}
	return first;
}
