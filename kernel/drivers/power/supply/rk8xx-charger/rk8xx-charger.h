/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _RK8XX_CHARGER_H
#define _RK8XX_CHARGER_H

#include "../../regulator/rk8xx/rk8xx-private.h"
#include<kernel/power/power_supply.h>

struct rk817_charger {
	rk8xx_data *pmic;
	of_node node;
	power_supply *battery;
	power_supply *input;
	power_supply_desc battery_desc;
	power_supply_desc input_desc;
	char battery_name[64];
	char input_name[64];
	uint32_t voltage_k;
	int32_t voltage_b;
	int res_div;
	int design_uah;
	int min_uv;
	int max_uv;
	int fcc_mah;
	bool registered;
};

extern int rk817_set_input_current(rk817_charger *charger,int ua);
extern int rk817_set_input_voltage(rk817_charger *charger,int uv);
extern int rk817_battery_get(power_supply *psy,enum power_supply_property property,union power_supply_propval *value);
extern int rk817_battery_set(power_supply *psy,enum power_supply_property property,const union power_supply_propval *value);
extern int rk817_battery_writeable(power_supply *psy,enum power_supply_property property);
extern int rk817_input_get(power_supply *psy,enum power_supply_property property,union power_supply_propval *value);
extern int rk817_input_set(power_supply *psy,enum power_supply_property property,const union power_supply_propval *value);
extern int rk817_input_writeable(power_supply *psy,enum power_supply_property property);
extern const enum power_supply_property rk817_battery_properties[17];
extern const enum power_supply_property rk817_input_properties[8];
extern int rk817_configure_charger(rk817_charger *charger,const power_supply_battery_info *info);

#endif
