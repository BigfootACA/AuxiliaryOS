/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_POWER_SUPPLY_XIAOMI_MCA_H
#define KERNEL_DRIVERS_POWER_SUPPLY_XIAOMI_MCA_H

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
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/power/power_supply.h>
#include<kernel/power/sc8541.h>
#include<kernel/soc/qcom/pmic-glink.h>

#define MCA_OPCODE_READ  1U
#define MCA_OPCODE_WRITE 2U
#define MCA_PROP_BUCK_CHGR_STATUS       8193U
#define MCA_PROP_BUCK_ENABLE_CHARGING   8195U
#define MCA_PROP_BUCK_CHARGE_CURR       8197U
#define MCA_PROP_BUCK_INPUT_CURR_LIMIT  8200U
#define MCA_PROP_BUCK_BOOST_ENABLE      8207U
#define MCA_PROP_BUCK_BOOST_VOLTAGE     8208U
#define MCA_PROP_BUCK_ENABLE_AICL       8210U
#define MCA_PROP_BUCK_RERUN_AICL        8211U
#define MCA_PROP_BUCK_INPUT_SUSPEND     8217U
#define MCA_PROP_BUCK_PACK_VBAT         8230U
#define MCA_PROP_BUCK_PACK_TBAT         8234U
#define MCA_PROP_USB_ONLINE             131073U
#define MCA_PROP_USB_VOLTAGE_NOW        131074U
#define MCA_PROP_USB_REAL_TYPE          131084U
#define MCA_PROP_TYPEC_VERIFY_PROCESS   135170U
#define MCA_PROP_TYPEC_PDO              135185U
#define MCA_PROP_TYPEC_MODE             135189U
#define MCA_PROP_TYPEC_FIXED_VOL_REQ    135192U
#define MCA_PROP_TYPEC_MAX_VOLT_SUPPORT 135197U
#define MCA_PDO_COUNT                7U
#define MCA_DATA_LEN                 256U
#define MCA_REQUEST_TIMEOUT_MS       500U
#define MCA_MONITOR_INTERVAL_MS      10000U
#define MCA_DEFAULT_INPUT_CURRENT_MA 500U
/* BC1.2 allows 1.5 A from dedicated and charging downstream ports. */
#define MCA_BC12_INPUT_CURRENT_MA    1500U
/* USB 2.0 7.2.1: one unit load before the host configures the device. */
#define MCA_UNIT_LOAD_INPUT_CURRENT_MA 100U
/* A configured USB 3 standard port may grant up to 900 mA. */
#define MCA_SDP_MAX_INPUT_CURRENT_MA 900U
#define MCA_POWER_LIMIT_MW           20000U
#define MCA_BUDGET_REF_VOLT_MV       4000U
#define MCA_RECHARGE_HYST_MV         80U
#define MCA_NOTIF_CHARGER_TYPE_CHANGE 0U
#define MCA_NOTIF_TYPEC_CHANGE        5U
#define MCA_CHGR_STATUS_DISABLED      7U
#define MCA_PROPERTY_COUNT            4U
#define MCA_TYPEC_MODE_SOURCE_FIRST   1U
#define MCA_TYPEC_MODE_SOURCE_LAST    4U
#define MCA_REVERSE_BOOST_REQUEST     0x20000U
#define MCA_REVERSE_BOOST_SRC_HBOOST  1U
#define MCA_REVERSE_BOOST_MV          6500U
#define MCA_REVERSE_BOOST_START_MV    5000U
#define MCA_REVERSE_BOOST_STEP_MV     500U
#define MCA_REVERSE_BOOST_STEP_MS     20U
#define MCA_REVERSE_SETTLE_MS         100U

typedef struct mca_pdo{
	uint32_t min_volt;
	uint32_t max_volt;
	uint32_t max_current;
}cdecl_attr_packed mca_pdo;

typedef struct mca_charge_step{
	uint32_t max_volt_mv;
	uint32_t current_ma;
}mca_charge_step;

typedef struct mca_charge_band{
	int temp_min;
	int temp_max;
	uint32_t float_volt_mv;
	const mca_charge_step*steps;
	size_t step_count;
}mca_charge_band;

typedef struct mca_request{
	qcom_pmic_glink_header header;
	uint32_t property_id;
	uint32_t seq_num;
	uint8_t data[MCA_DATA_LEN];
}cdecl_attr_packed mca_request;

typedef struct mca_response{
	qcom_pmic_glink_header header;
	uint32_t property_id;
	uint32_t return_code;
	uint32_t seq_num;
	uint8_t data[MCA_DATA_LEN];
}cdecl_attr_packed mca_response;

typedef struct mca_notification{
	qcom_pmic_glink_header header;
	uint32_t notification;
	uint8_t data[MCA_DATA_LEN];
}cdecl_attr_packed mca_notification;

struct qcom_pmic_glink_mca{
	device*dev;
	qcom_pmic_glink*glink;
	qcom_pmic_glink_client*client;
	power_supply*psy;
	power_supply_desc desc;
	mutex request_lock;
	completion response;
	completion event;
	spinlock state_lock;
	task*worker;
	uint8_t response_data[MCA_DATA_LEN];
	uint32_t sequence;
	uint32_t pending_sequence;
	uint32_t pending_property;
	uint32_t pending_opcode;
	uint32_t firmware_code;
	uint32_t input_current_ma;
	/* The bus current the USB host granted, under state_lock. */
	unsigned usb_grant_ma;
	/* Selftests answer MCA properties here instead of GLINK. */
	int(*test_xfer)(qcom_pmic_glink_mca*mca,uint32_t opcode,uint32_t property,void*value,size_t length);
	uint32_t source_current_ma;
	uint32_t source_volt_mv;
	uint64_t generation;
	uint64_t pending_generation;
	int response_error;
	bool pending;
	bool online;
	bool setup_pending;
	bool monitoring;
	bool charging;
	bool worker_started;
	bool stopping;
	bool reverse_wanted;
	bool reverse_pending;
	bool reverse_on;
	bool reverse_boost;
	int reverse_error;
};

extern const enum power_supply_property mca_properties[MCA_PROPERTY_COUNT];
extern uint32_t mca_get_le32(const void*pointer);
extern int mca_write_u32(qcom_pmic_glink_mca*mca,uint32_t property,uint32_t value);
extern void mca_monitor(qcom_pmic_glink_mca*mca);
extern bool mca_setup(qcom_pmic_glink_mca*mca);
extern uint32_t mca_type_input_current(uint32_t type,unsigned grant);
extern void mca_usb_grant(power_supply*psy,unsigned milliamps);
extern int mca_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value);
extern void mca_reverse_off(qcom_pmic_glink_mca*mca);
extern void mca_apply_reverse(qcom_pmic_glink_mca*mca,bool online);

#endif
