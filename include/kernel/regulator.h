/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_REGULATOR_H
#define _KERNEL_REGULATOR_H
#ifdef __cplusplus
extern "C"{
#endif

struct device;
typedef struct regulator regulator;
typedef struct regulator_dev regulator_dev;
typedef struct regulator_desc regulator_desc;
typedef struct regulator_ops regulator_ops;
typedef struct regulator_config regulator_config;
typedef struct regulation_constraints regulation_constraints;

struct regulator_ops{
	int(*enable)(regulator_dev*rdev);
	int(*disable)(regulator_dev*rdev);
	int(*is_enabled)(regulator_dev*rdev);
	int(*list_voltage)(regulator_dev*rdev,unsigned selector);
	int(*get_voltage_sel)(regulator_dev*rdev);
	int(*set_voltage_sel)(regulator_dev*rdev,unsigned selector);
};
#define HAVE_regulator_ops

#if defined(HAVE_uint32_t)&&defined(HAVE_bool)
struct regulation_constraints{
	uint32_t min_uV;
	uint32_t max_uV;
	bool always_on;
	bool boot_on;
};
#define HAVE_regulation_constraints

struct regulator_desc{
	const char*name;
	const char*supply_name;
	const regulator_ops*ops;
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
	void*driver_data;
	regulation_constraints constraints;
};
#define HAVE_regulator_config
#endif

#if defined(HAVE_regulator_config)
extern regulator_dev*regulator_register(const regulator_desc*desc,const regulator_config*config);
extern int regulator_unregister(regulator_dev*rdev);
extern void*regulator_get_drvdata(regulator_dev*rdev);
extern struct device*regulator_get_device(regulator_dev*rdev);
extern const regulator_desc*regulator_get_desc(regulator_dev*rdev);
extern regulator*regulator_get(struct device*consumer,const char*id);
extern regulator*regulator_get_optional(struct device*consumer,const char*id);
extern void regulator_put(regulator*reg);
extern int regulator_enable(regulator*reg);
extern int regulator_disable(regulator*reg);
extern int regulator_is_enabled(regulator*reg);
extern int regulator_count_voltages(regulator*reg);
extern int regulator_list_voltage(regulator*reg,unsigned selector);
extern int regulator_get_voltage_sel(regulator*reg);
extern int regulator_set_voltage_sel(regulator*reg,unsigned selector);
extern int regulator_get_voltage(regulator*reg);
extern int regulator_set_voltage(regulator*reg,int min_uV,int max_uV);
extern void regulator_selftest(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
