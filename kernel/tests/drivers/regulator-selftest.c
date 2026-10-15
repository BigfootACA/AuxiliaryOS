/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Regulator framework self test
 */

#define TAG "regulator-test"
#include<assert.h>
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>

struct test_data{
	unsigned selector;
	unsigned enables;
	bool enabled;
	int last_load, mode_error;
};

static size_t passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

static int test_enable(regulator_dev*rdev){
	struct test_data*d=regulator_get_drvdata(rdev);
	d->enables++,d->enabled=true;
	return 0;
}

static int test_disable(regulator_dev*rdev){
	struct test_data*d=regulator_get_drvdata(rdev);
	d->enabled=false;
	return 0;
}

static int test_enabled(regulator_dev*rdev){
	struct test_data*d=regulator_get_drvdata(rdev);
	return d->enabled?1:0;
}

static int test_get_sel(regulator_dev*rdev){
	struct test_data*d=regulator_get_drvdata(rdev);
	return (int)d->selector;
}

static int test_set_sel(regulator_dev*rdev,unsigned selector){
	struct test_data*d=regulator_get_drvdata(rdev);
	d->selector=selector;
	return 0;
}

static unsigned int test_optimum_mode(regulator_dev *rdev, int input, int output, int load)
{
	struct test_data *data = regulator_get_drvdata(rdev);

	(void)input;
	(void)output;
	data->last_load = load;
	return REGULATOR_MODE_NORMAL;
}

static int test_set_mode(regulator_dev *rdev, unsigned int mode)
{
	struct test_data *data = regulator_get_drvdata(rdev);

	(void)mode;
	return data->mode_error;
}

static void test_load_votes(regulator *first, const char *name, struct test_data *data)
{
	regulator *second = regulator_get(NULL, name);

	if (!second) {
		check(false, "get a second independent load consumer");
		return;
	}
	check(!regulator_set_load(first, 44000) && !regulator_set_load(second, 5000) &&
	      data->last_load == 49000, "supply mode includes both consumer loads");
	check(!regulator_set_load(first, 44000) && data->last_load == 49000,
	      "repeated load requests replace one contribution");
	check(!regulator_set_load(first, 0) && data->last_load == 5000,
	      "clearing one load preserves the other consumer");
	data->mode_error = EREMOTEIO;
	check(regulator_set_load(first, 44000) == EREMOTEIO,
	      "a failed provider update preserves the prior request");
	check(regulator_put_checked(second) == EREMOTEIO,
	      "failed load removal retains the consumer handle for retry");
	data->mode_error = 0;
	check(!regulator_set_load(first, 1000) && data->last_load == 6000,
	      "failed updates do not alter either contribution");
	check(!regulator_put_checked(second) && data->last_load == 1000,
	      "checked release removes only the retiring consumer load");
	second = regulator_get(NULL, name);
	if (!second) {
		check(false, "get an overflow load consumer");
		return;
	}
	check(!regulator_set_load(first, INT_MAX) &&
	      regulator_set_load(second, 1) == EOVERFLOW && data->last_load == INT_MAX,
	      "aggregate load overflow is rejected before the provider changes");
	check(!regulator_put_checked(second) && !regulator_set_load(first, 0) &&
	      !data->last_load, "all load contributions retire exactly once");
}

static const regulator_ops test_ops={
	.enable=test_enable,
	.disable=test_disable,
	.is_enabled=test_enabled,
	.get_voltage_sel=test_get_sel,
	.set_voltage_sel=test_set_sel,
	.get_optimum_mode = test_optimum_mode,
	.set_mode = test_set_mode,
};

static void regulator_selftest(void){
	regulator_desc desc={
		.name="regulator-selftest",
		.ops=&test_ops,
		.n_voltages=4,
		.min_uV=900000,
		.uV_step=100000,
	};
	regulator_config config;
	regulation_constraints constraints={.min_uV=950000,.max_uV=1150000};
	struct test_data data;
	device dev;
	regulator_dev*rdev,*switch_rdev;
	regulator*reg;
	passed=failed=0;
	memzero(&dev,sizeof(dev));
	memzero(&data,sizeof(data));
	memzero(&config,sizeof(config));
	strlcpy(dev.id,"regulator-selftest",sizeof(dev.id));
	config.dev=&dev,config.driver_data=&data,config.constraints=constraints;
	log_info("=== regulator self test start ===");
	check(regulator_get_optional(NULL,"regulator-selftest-missing")==NULL&&errno==ENODEV,"optional missing regulator reports ENODEV");
	rdev=regulator_register(&desc,&config);
	check(rdev!=NULL,"register an adjustable regulator");
	if(!rdev)goto done;
	reg=regulator_get(NULL,desc.name);
	check(reg!=NULL,"get a regulator by name");
	if(!reg)goto unregister;
	check(regulator_count_voltages(reg)==4,"report selector count");
	check(regulator_list_voltage(reg,2)==1100000,"map selector to voltage");
	check(regulator_set_voltage_sel(reg,0)==EINVAL,"minimum constraint rejects selector");
	check(regulator_set_voltage(reg,1000000,1100000)==0,"select voltage in a range");
	check(regulator_get_voltage(reg)==1000000,"read selected voltage");
	check(regulator_enable(reg)==0&&regulator_enable(reg)==0,"enable references nest");
	check(data.enables==1&&regulator_is_enabled(reg)==1,"provider enabled once");
	check(regulator_disable(reg)==0&&regulator_is_enabled(reg)==1,"first disable keeps provider on");
	check(regulator_disable(reg)==0&&regulator_is_enabled(reg)==0,"last disable turns provider off");
	test_load_votes(reg, desc.name, &data);
	regulator_put(reg);
	unregister:check(regulator_unregister(rdev)==0,"unregister unused regulator");
	desc.name="regulator-selftest-switch";
	desc.n_voltages=0;
	strlcpy(dev.id,"regulator-selftest-switch",sizeof(dev.id));
	switch_rdev=regulator_register(&desc,&config);
	check(switch_rdev!=NULL,"register an enable-only regulator");
	if(switch_rdev){
		reg=regulator_get(NULL,desc.name);
		check(reg&&regulator_count_voltages(reg)==0,"enable-only regulator has no voltage table");
		if(reg)regulator_put(reg);
		check(regulator_unregister(switch_rdev)==0,"unregister an enable-only regulator");
	}
	done:log_info(
		"=== regulator self test done: %zu passed, %zu failed ===",
		passed,failed
	);
}

static int regulator_selftest_entry(void){
	regulator_selftest();
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(regulator,"regulator","regulator self test",regulator_selftest_entry,SELFTEST_DEFAULT);
