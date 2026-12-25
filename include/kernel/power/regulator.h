/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_REGULATOR_H
#define _KERNEL_REGULATOR_H
#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

struct device;
union of_node;
typedef struct regulator regulator;
typedef struct regulator_dev regulator_dev;
typedef struct regulator_desc regulator_desc;
typedef struct regulator_ops regulator_ops;
typedef struct regulator_config regulator_config;
typedef struct regulation_constraints regulation_constraints;
typedef struct regulator_notifier regulator_notifier;
typedef struct regulator_voltage_change regulator_voltage_change;

typedef enum regulator_type{
	REGULATOR_VOLTAGE,
	REGULATOR_CURRENT,
}regulator_type;

enum regulator_event{
	REGULATOR_EVENT_PRE_VOLTAGE_CHANGE=BIT(0),
	REGULATOR_EVENT_VOLTAGE_CHANGE=BIT(1),
	REGULATOR_EVENT_ABORT_VOLTAGE_CHANGE=BIT(2),
};

struct regulator_voltage_change{
	int old_uV;
	int min_uV;
	int max_uV;
	int new_uV;
};

typedef int(*regulator_notifier_fn)(
	regulator*reg,unsigned event,const regulator_voltage_change*change,void*data
);

struct regulator_notifier{
	regulator_notifier_fn notify;
	void*data;
	regulator_dev*rdev;
	regulator_notifier*next;
	bool registered;
};

/* is_enabled, list_voltage, get_voltage_sel and get_current_limit return a
 * value or a negative errno; the others return 0 or an errno.
 */
struct regulator_ops{
	int(*enable)(regulator_dev*rdev);
	int(*disable)(regulator_dev*rdev);
	int(*is_enabled)(regulator_dev*rdev);
	int(*list_voltage)(regulator_dev*rdev,unsigned selector);
	int(*get_voltage_sel)(regulator_dev*rdev);
	int(*set_voltage_sel)(regulator_dev*rdev,unsigned selector);
	int(*get_current_limit)(regulator_dev*rdev);
	int(*set_current_limit)(regulator_dev*rdev,int min_uA,int max_uA);
	/* Optional: apply the aggregated load of all consumers directly. */
	int(*set_load)(regulator_dev*rdev,int load_uA);
	int(*set_mode)(regulator_dev*rdev,unsigned mode);
	unsigned(*get_mode)(regulator_dev*rdev);
	unsigned(*get_optimum_mode)(
		regulator_dev*rdev,int input_uV,int output_uV,int load_uA
	);
	int(*set_bypass)(regulator_dev*rdev,bool enable);
	int(*get_bypass)(regulator_dev*rdev,bool*enable);
};
#define HAVE_regulator_ops

#define REGULATOR_MODE_INVALID  0x0U
#define REGULATOR_MODE_FAST     0x1U
#define REGULATOR_MODE_NORMAL   0x2U
#define REGULATOR_MODE_IDLE     0x4U
#define REGULATOR_MODE_STANDBY  0x8U

#if defined(HAVE_uint32_t)&&defined(HAVE_bool)
struct regulation_constraints{
	uint32_t min_uV;
	uint32_t max_uV;
	uint32_t min_uA;
	uint32_t max_uA;
	bool always_on;
	bool boot_on;
	/* Linux exposes these three suspend-state views even when unset. */
	bool suspend_standby_enabled;
	bool suspend_mem_enabled;
	bool suspend_disk_enabled;
};
#define HAVE_regulation_constraints

struct regulator_desc{
	const char*name;
	const char*supply_name;
	const regulator_ops*ops;
	regulator_type type;
	unsigned n_voltages;
	uint32_t min_uV;
	uint32_t uV_step;
	uint32_t fixed_uV;
};
#define HAVE_regulator_desc
#endif

#if defined(HAVE_regulator_desc)&&defined(HAVE_regulation_constraints)
struct regulator_config{
	struct device*dev;
	/* The provider may be a child of dev (for example, one PMIC rail). */
	const union of_node*of_node;
	/* Supply phandles may live on the provider parent rather than the rail. */
	const union of_node*supply_of_node;
	void*driver_data;
	regulation_constraints constraints;
};
#define HAVE_regulator_config
#endif

#if defined(HAVE_regulator_config)
extern regulator_dev*regulator_register(const regulator_desc*desc,const regulator_config*config);
extern int regulator_unregister(regulator_dev*rdev);
extern int regulator_bulk_unregister(regulator_dev*const*rdevs,size_t count);
extern void*regulator_get_drvdata(regulator_dev*rdev);
extern struct device*regulator_get_device(regulator_dev*rdev);
extern const regulator_desc*regulator_get_desc(regulator_dev*rdev);
extern regulator*regulator_get(struct device*consumer,const char*id);
extern regulator*regulator_get_optional(struct device*consumer,const char*id);
extern regulator*regulator_get_from_node(struct device*consumer,const union of_node*node,const char*id);
extern regulator*regulator_get_optional_from_node(struct device*consumer,const union of_node*node,const char*id);
extern int regulator_put_checked(regulator *reg);
extern void regulator_put(regulator*reg);
extern int regulator_enable(regulator*reg);
extern int regulator_disable(regulator*reg);
/* Like the ops, the getters of a value return a negative errno. */
extern int regulator_is_enabled(regulator*reg);
extern int regulator_count_voltages(regulator*reg);
extern int regulator_list_voltage(regulator*reg,unsigned selector);
extern int regulator_get_voltage_sel(regulator*reg);
extern int regulator_set_voltage_sel(regulator*reg,unsigned selector);
extern int regulator_get_voltage(regulator*reg);
extern int regulator_set_voltage(regulator*reg,int min_uV,int max_uV);
extern int regulator_get_current_limit(regulator*reg);
extern int regulator_set_current_limit(regulator*reg,int min_uA,int max_uA);
extern int regulator_set_mode(regulator*reg,unsigned mode);
extern int regulator_get_mode(regulator*reg);
extern int regulator_set_load(regulator*reg,int load_uA);
extern int regulator_set_bypass(regulator*reg,bool enable);
extern int regulator_get_bypass(regulator*reg,bool*enable);
extern int regulator_register_notifier(regulator*reg,regulator_notifier*notifier);
extern int regulator_unregister_notifier(regulator_notifier*notifier);
#endif

#ifdef __cplusplus
}
#endif
#endif
