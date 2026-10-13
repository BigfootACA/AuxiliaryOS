/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_POWER_SUPPLY_QCOM_BATTMGR_H
#define KERNEL_DRIVERS_POWER_SUPPLY_QCOM_BATTMGR_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/power/power_supply.h>
#include<kernel/soc/qcom/pmic-glink.h>
#include<kernel/storage/eeprom.h>

#define BATTMGR_CHEMISTRY_LEN 4U
#define BATTMGR_STRING_LEN 128U
#define BATTMGR_REQUEST_TIMEOUT_MS 1000U

#define BATTMGR_BAT_STATUS 0x01U
#define BATTMGR_REQUEST_NOTIFICATION 0x04U
#define BATTMGR_NOTIFICATION 0x07U
#define BATTMGR_BAT_INFO 0x09U
#define BATTMGR_BAT_DISCHARGE_TIME 0x0cU
#define BATTMGR_BAT_CHARGE_TIME 0x0dU
#define BATTMGR_BAT_PROPERTY_GET 0x30U
#define BATTMGR_BAT_PROPERTY_SET 0x31U
#define BATTMGR_USB_PROPERTY_GET 0x32U
#define BATTMGR_USB_PROPERTY_SET 0x33U
#define BATTMGR_WLS_PROPERTY_GET 0x34U
#define BATTMGR_WLS_PROPERTY_SET 0x35U
#define BATTMGR_CHG_CTRL_LIMIT_EN 0x48U

#define BATTMGR_NOTIF_BAT_PROPERTY 0x30U
#define BATTMGR_NOTIF_USB_PROPERTY 0x32U
#define BATTMGR_NOTIF_WLS_PROPERTY 0x34U
#define BATTMGR_NOTIF_BAT_STATUS 0x80U
#define BATTMGR_NOTIF_BAT_INFO 0x81U
#define BATTMGR_NOTIF_BAT_CHARGING_STATE 0x83U

#define BATTMGR_BATT_STATUS 0U
#define BATTMGR_BATT_HEALTH 1U
#define BATTMGR_BATT_PRESENT 2U
#define BATTMGR_BATT_CHARGE_TYPE 3U
#define BATTMGR_BATT_CAPACITY 4U
#define BATTMGR_BATT_SOH 5U
#define BATTMGR_BATT_VOLTAGE_OCV 6U
#define BATTMGR_BATT_VOLTAGE_NOW 7U
#define BATTMGR_BATT_VOLTAGE_MAX 8U
#define BATTMGR_BATT_CURRENT_NOW 9U
#define BATTMGR_BATT_CHARGE_CONTROL_LIMIT 10U
#define BATTMGR_BATT_CHARGE_CONTROL_LIMIT_MAX 11U
#define BATTMGR_BATT_TEMPERATURE 12U
#define BATTMGR_BATT_TECHNOLOGY 13U
#define BATTMGR_BATT_CHARGE_COUNTER 14U
#define BATTMGR_BATT_CYCLE_COUNT 15U
#define BATTMGR_BATT_CHARGE_FULL_DESIGN 16U
#define BATTMGR_BATT_CHARGE_FULL 17U
#define BATTMGR_BATT_MODEL_NAME 18U
#define BATTMGR_BATT_TIME_TO_FULL_AVG 19U
#define BATTMGR_BATT_TIME_TO_EMPTY_AVG 20U
#define BATTMGR_BATT_RESISTANCE 21U
#define BATTMGR_BATT_POWER_NOW 22U
#define BATTMGR_BATT_POWER_AVG 23U
#define BATTMGR_BATT_CHARGE_CONTROL_ENABLE 24U
#define BATTMGR_BATT_CHARGE_CONTROL_START 25U
#define BATTMGR_BATT_CHARGE_CONTROL_END 26U

#define BATTMGR_USB_ONLINE 0U
#define BATTMGR_USB_VOLTAGE_NOW 1U
#define BATTMGR_USB_VOLTAGE_MAX 2U
#define BATTMGR_USB_CURRENT_NOW 3U
#define BATTMGR_USB_CURRENT_MAX 4U
#define BATTMGR_USB_INPUT_CURRENT_LIMIT 5U
#define BATTMGR_USB_TYPE 6U
#define BATTMGR_USB_ADAPTER_TYPE 7U
#define BATTMGR_USB_MOISTURE_ENABLE 8U
#define BATTMGR_USB_MOISTURE_STATUS 9U

#define BATTMGR_WLS_ONLINE 0U
#define BATTMGR_WLS_VOLTAGE_NOW 1U
#define BATTMGR_WLS_VOLTAGE_MAX 2U
#define BATTMGR_WLS_CURRENT_NOW 3U
#define BATTMGR_WLS_CURRENT_MAX 4U
#define BATTMGR_WLS_TYPE 5U
#define BATTMGR_WLS_BOOST_ENABLE 6U

#define BATTMGR_CHARGE_START_MIN 50U
#define BATTMGR_CHARGE_START_MAX 95U
#define BATTMGR_CHARGE_END_MIN 55U
#define BATTMGR_CHARGE_END_MAX 100U
#define BATTMGR_CHARGE_DELTA 5U

#define BATTMGR_CHARGING_SOURCE_AC 1U
#define BATTMGR_CHARGING_SOURCE_USB 2U
#define BATTMGR_CHARGING_SOURCE_WIRELESS 3U

typedef enum qcom_battmgr_variant{
	QCOM_BATTMGR_SC8280XP,
	QCOM_BATTMGR_SM8350,
	QCOM_BATTMGR_SM8550,
	QCOM_BATTMGR_X1E80100,
}qcom_battmgr_variant;

typedef enum qcom_battmgr_unit{
	QCOM_BATTMGR_UNIT_MWH,
	QCOM_BATTMGR_UNIT_MAH,
}qcom_battmgr_unit;

typedef struct qcom_battmgr_enable_request{
	qcom_pmic_glink_header header;
	uint32_t battery_id;
	uint32_t power_state;
	uint32_t low_capacity;
	uint32_t high_capacity;
}cdecl_attr_packed qcom_battmgr_enable_request;

typedef struct qcom_battmgr_property_request{
	qcom_pmic_glink_header header;
	uint32_t battery;
	uint32_t property;
	uint32_t value;
}cdecl_attr_packed qcom_battmgr_property_request;

typedef struct qcom_battmgr_update_request{
	qcom_pmic_glink_header header;
	uint32_t battery_id;
}cdecl_attr_packed qcom_battmgr_update_request;

typedef struct qcom_battmgr_charge_time_request{
	qcom_pmic_glink_header header;
	uint32_t battery_id;
	uint32_t percent;
	uint32_t reserved;
}cdecl_attr_packed qcom_battmgr_charge_time_request;

typedef struct qcom_battmgr_discharge_time_request{
	qcom_pmic_glink_header header;
	uint32_t battery_id;
	uint32_t rate;
	uint32_t reserved;
}cdecl_attr_packed qcom_battmgr_discharge_time_request;

typedef struct qcom_battmgr_charge_control_request{
	qcom_pmic_glink_header header;
	uint32_t enable;
	uint32_t target_soc;
	uint32_t delta_soc;
}cdecl_attr_packed qcom_battmgr_charge_control_request;

typedef struct qcom_battmgr_message{
	qcom_pmic_glink_header header;
	union{
		struct{
			uint32_t property;
			uint32_t value;
			uint32_t result;
		}intval;
		struct{
			uint32_t property;
			char model[BATTMGR_STRING_LEN];
		}strval;
		struct{
			uint32_t power_unit;
			uint32_t design_capacity;
			uint32_t last_full_capacity;
			uint32_t battery_tech;
			uint32_t design_voltage;
			uint32_t capacity_low;
			uint32_t capacity_warning;
			uint32_t cycle_count;
			uint32_t accuracy;
			uint32_t max_sample_time_ms;
			uint32_t min_sample_time_ms;
			uint32_t max_average_interval_ms;
			uint32_t min_average_interval_ms;
			uint32_t capacity_granularity1;
			uint32_t capacity_granularity2;
			uint32_t swappable;
			uint32_t capabilities;
			char model_number[BATTMGR_STRING_LEN];
			char serial_number[BATTMGR_STRING_LEN];
			char battery_type[BATTMGR_STRING_LEN];
			char oem_info[BATTMGR_STRING_LEN];
			char battery_chemistry[BATTMGR_CHEMISTRY_LEN];
			char uid[BATTMGR_STRING_LEN];
			uint32_t critical_bias;
			uint8_t day;
			uint8_t month;
			uint16_t year;
			uint32_t battery_id;
		}info;
		struct{
			uint32_t battery_state;
			uint32_t capacity;
			uint32_t rate;
			uint32_t battery_voltage;
			uint32_t power_state;
			uint32_t charging_source;
			uint32_t temperature;
		}status;
		uint32_t time;
		uint32_t notification;
	};
}cdecl_attr_packed qcom_battmgr_message;

typedef struct qcom_battmgr_info{
	bool valid;
	bool present;
	unsigned charge_type;
	unsigned design_capacity;
	unsigned last_full_capacity;
	unsigned voltage_max_design;
	unsigned voltage_max;
	unsigned capacity_low;
	unsigned capacity_warning;
	unsigned cycle_count;
	unsigned charge_count;
	unsigned charge_control_start;
	unsigned charge_control_end;
	char model_number[BATTMGR_STRING_LEN];
	char serial_number[BATTMGR_STRING_LEN];
	char oem_info[BATTMGR_STRING_LEN];
	unsigned char technology;
	unsigned char day;
	unsigned char month;
	unsigned short year;
}qcom_battmgr_info;

typedef struct qcom_battmgr_status{
	unsigned status;
	unsigned health;
	unsigned capacity;
	unsigned percent;
	int current_now;
	int power_now;
	unsigned voltage_now;
	unsigned voltage_ocv;
	unsigned temperature;
	unsigned resistance;
	unsigned state_of_health;
	unsigned discharge_time;
	unsigned charge_time;
}qcom_battmgr_status;

typedef struct qcom_battmgr_source{
	bool online;
	unsigned voltage_now;
	unsigned voltage_max;
	unsigned current_now;
	unsigned current_max;
	unsigned current_limit;
	unsigned usb_type;
}qcom_battmgr_source;

struct qcom_pmic_glink_battmgr{
	device *dev;
	qcom_pmic_glink *glink;
	qcom_pmic_glink_client *client;
	power_supply *ac_supply;
	power_supply *battery_supply;
	power_supply *usb_supply;
	power_supply *wireless_supply;
	qcom_battmgr_variant variant;
	qcom_battmgr_unit unit;
	qcom_battmgr_info info;
	qcom_battmgr_status status;
	qcom_battmgr_source ac;
	qcom_battmgr_source usb;
	qcom_battmgr_source wireless;
	mutex request_lock;
	completion response;
	completion event;
	spinlock state_lock;
	task *worker;
	uint32_t pending_opcode;
	uint32_t pending_property;
	int response_error;
	bool pending;
	bool online;
	bool enable_pending;
	bool worker_started;
	bool stopping;
};

extern int qcom_battmgr_request(qcom_pmic_glink_battmgr *battmgr,const void *request,size_t length,uint32_t property);
extern int qcom_battmgr_request_property(qcom_pmic_glink_battmgr *battmgr,uint32_t opcode,uint32_t property,uint32_t value);
extern int qcom_battmgr_update_sc8280xp(qcom_pmic_glink_battmgr *battmgr,enum power_supply_property property);
extern int qcom_battmgr_update_sm8350_battery(qcom_pmic_glink_battmgr *battmgr,enum power_supply_property property);
extern int qcom_battmgr_update_sm8350_usb(qcom_pmic_glink_battmgr *battmgr,enum power_supply_property property);
extern int qcom_battmgr_update_sm8350_wireless(qcom_pmic_glink_battmgr *battmgr,enum power_supply_property property);
extern int qcom_battmgr_battery_get(power_supply *supply,enum power_supply_property property,union power_supply_propval *value);
extern int qcom_battmgr_battery_set(power_supply *supply,enum power_supply_property property,const union power_supply_propval *value);
extern int qcom_battmgr_battery_writeable(power_supply *supply,enum power_supply_property property);
extern int qcom_battmgr_ac_get(power_supply *supply,enum power_supply_property property,union power_supply_propval *value);
extern int qcom_battmgr_usb_get(power_supply *supply,enum power_supply_property property,union power_supply_propval *value);
extern int qcom_battmgr_wireless_get(power_supply *supply,enum power_supply_property property,union power_supply_propval *value);
extern int qcom_battmgr_parse_sc8280xp(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t length);
extern int qcom_battmgr_parse_sm8350(qcom_pmic_glink_battmgr *battmgr,const qcom_battmgr_message *message,size_t length);
extern int qcom_battmgr_worker(void *argument);
extern void qcom_battmgr_receive(const void *data,size_t length,void *private);
extern void qcom_battmgr_state_change(bool online,void *private);
extern int qcom_battmgr_register_supplies(qcom_pmic_glink_battmgr *battmgr);
extern int qcom_battmgr_unregister_supplies(qcom_pmic_glink_battmgr *battmgr);

#endif
