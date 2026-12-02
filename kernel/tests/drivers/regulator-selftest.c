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
#include<kernel/connections/gpio.h>
#include<kernel/power/regulator.h>

struct test_data{
	unsigned selector;
	unsigned enables;
	bool enabled;
	int last_load, mode_error;
	int voltage_error;
	unsigned voltage_sets;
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
	d->voltage_sets++;
	if(d->voltage_error)return d->voltage_error;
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

static int sparse_voltage(regulator_dev*rdev,unsigned selector){
	static const int voltages[]={1200000,0,900000,1100000,1000000};
	(void)rdev;
	return selector<ARRAY_SIZE(voltages)?voltages[selector]:0;
}

static void test_sparse_votes(void){
	regulator_ops ops=test_ops;
	regulator_desc desc={.name="regulator-sparse-test",.ops=&ops,.n_voltages=5};
	struct test_data data={.selector=2};
	device dev={0};
	regulator_config config={.dev=&dev,.driver_data=&data};
	regulator*a=NULL,*b=NULL,*c=NULL;
	ops.list_voltage=sparse_voltage;
	regulator_dev*rdev=regulator_register(&desc,&config);
	check(rdev!=NULL,"register a sparse non-monotonic voltage table");
	if(!rdev)return;
	a=regulator_get(NULL,desc.name),b=regulator_get(NULL,desc.name),c=regulator_get(NULL,desc.name);
	check(a&&b&&c,"open three independent voltage consumers");
	if(!a||!b||!c)goto out;
	check(!regulator_set_voltage(a,1000000,1200000)&&data.selector==4,
		"choose the smallest valid voltage rather than the first selector");
	check(!regulator_set_voltage(b,1100000,1200000)&&data.selector==3,
		"a later higher floor raises the rail across non-monotonic selectors");
	check(!regulator_set_voltage(c,900000,1200000)&&data.selector==3,
		"a later lower vote preserves earlier consumer floors");
	check(!regulator_set_voltage(a,0,INT_MAX)&&data.selector==3,
		"dropping one voltage vote to zero preserves the higher peer");
	check(!regulator_set_voltage(b,0,INT_MAX)&&data.selector==2,
		"skip zero table holes when the higher votes are removed");
	check(!regulator_set_voltage(a,1200000,1200000)&&data.selector==0,
		"a high exact vote selects the first table entry");
	unsigned calls=data.voltage_sets;
	check(regulator_set_voltage(b,1000000,1100000)==EINVAL&&
		regulator_set_voltage_sel(b,1)==EINVAL&&regulator_set_voltage_sel(b,5)==EINVAL&&
		data.selector==0&&data.voltage_sets==calls,"reject conflicts and holes before provider updates");
	data.voltage_error=EREMOTEIO;
	check(regulator_set_voltage(b,1200000,1200000)==EREMOTEIO&&data.selector==0,
		"provider failure preserves the rail and the previous consumer range");
	data.voltage_error=0;
	check(!regulator_set_voltage(a,1100000,1200000)&&data.selector==3,
		"a failed peer vote cannot pin a later successful update");
	data.voltage_error=EREMOTEIO;
	check(regulator_put_checked(c)==EREMOTEIO&&data.selector==3,
		"a failed voltage release retains its handle for retry");
	data.voltage_error=0;
	check(!regulator_put_checked(c)&&data.selector==3,"retry release preserves surviving votes");
	c=NULL;
	check(!regulator_put_checked(a)&&data.selector==2,"closing the high voter leaves the unconstrained peer");
	a=NULL;
out:
	data.voltage_error=0;
	regulator_put(c),regulator_put(b),regulator_put(a);
	check(!regulator_unregister(rdev),"all sparse-table consumers release their references");
}

struct fixed_dt_test{
	uint64_t storage[256];
	fdt tree;
	device gpio;
	gpio_chip chip;
	bool level;
};

static int fixed_dt_set(gpio_chip*chip,unsigned pin,bool value){
	struct fixed_dt_test*t=gpiochip_get_data(chip);
	if(pin)return EINVAL;
	t->level=value;
	return 0;
}

static int fixed_dt_get(gpio_chip*chip,unsigned pin){
	struct fixed_dt_test*t=gpiochip_get_data(chip);
	return pin?-EINVAL:t->level;
}

static int fixed_dt_input(gpio_chip*chip,unsigned pin){
	return fixed_dt_set(chip,pin,false);
}

static const gpio_ops fixed_dt_ops={
	.direction_input=fixed_dt_input,
	.direction_output=fixed_dt_set,.set=fixed_dt_set,.get=fixed_dt_get,
};

static void test_downstream_fixed_regulator(void){
	static struct fixed_dt_test t;
	const fdt32_t spec[]={cpu_to_fdt32(1),0,0};
	of_match*match=NULL;
	device*dev=NULL,consumer={0};
	regulator*rail=NULL;
	bool registered=false;
	int gpio,supply;

	t.tree=t.storage;
	if(fdt_create_empty_tree(t.tree,sizeof(t.storage))||
	   (gpio=fdt_add_subnode(t.tree,0,"gpio"))<0||
	   fdt_setprop_u32(t.tree,gpio,"phandle",1)||
	   fdt_setprop_u32(t.tree,gpio,"#gpio-cells",2)||
	   fdt_setprop_empty(t.tree,gpio,"gpio-controller")||
	   (supply=fdt_add_subnode(t.tree,0,"fixed-rail"))<0||
	   fdt_setprop_string(t.tree,supply,"compatible","qti-regulator-fixed")||
	   fdt_setprop_string(t.tree,supply,"regulator-name","downstream-fixed-fixture")||
	   fdt_setprop_u32(t.tree,supply,"phandle",2)||
	   fdt_setprop_u32(t.tree,supply,"regulator-min-microvolt",1800000)||
	   fdt_setprop_u32(t.tree,supply,"regulator-max-microvolt",1800000)||
	   fdt_setprop_empty(t.tree,supply,"enable-active-high")||
	   fdt_setprop(t.tree,supply,"gpio",spec,sizeof(spec))||
	   fdt_setprop_u32(t.tree,0,"vddio-supply",2)){
		check(false,"construct the downstream fixed-rail binding");
		return;
	}
	supply=fdt_path_offset(t.tree,"/fixed-rail");
	const driver*drv=driver_find_by_node(t.tree,supply,&match);
	check(drv&&match,"bind the downstream fixed regulator");
	if(!drv||!match)return;
	gpio=fdt_path_offset(t.tree,"/gpio");
	strlcpy(t.gpio.id,"fixed-reg-fixture-gpio",sizeof(t.gpio.id));
	t.gpio.status=DEVICE_STARTED;
	t.gpio.of=(of_node){.fdt=&t.tree,.node=gpio};
	t.chip=(gpio_chip){.label="fixed-reg-fixture",.dev=&t.gpio,.ops=&fixed_dt_ops,
		.driver_data=&t,.ngpio=1,.base=-1,.of_fdt=t.tree,.of_node=gpio,.of_node_valid=true};
	if(gpiochip_add(&t.chip)){check(false,"register the rail fixture GPIO");return;}
	dev=device_create_by_driver(drv);
	if(!dev){check(false,"allocate the fixed rail device");goto out;}
	strlcpy(dev->id,"fixed-reg-fixture",sizeof(dev->id));
	dev->of=(of_node){.fdt=&t.tree,.node=supply,.match=match};
	registered=device_register(drv_system,dev)==0;
	if(!registered||driver_call_probe(dev)){check(false,"probe the downstream rail");goto out;}
	consumer.of=(of_node){.fdt=&t.tree,.node=0};
	rail=regulator_get_from_node(&consumer,&consumer.of,"vddio");
	check(rail&&regulator_get_voltage(rail)==1800000&&!t.level,"resolve an initially disabled active-high rail by phandle");
	if(rail){
		check(!regulator_enable(rail)&&t.level,"enable asserts the raw GPIO high");
		check(!regulator_disable(rail)&&!t.level,"disable returns the raw GPIO low");
		regulator_put(rail);
	}
out:
	if(registered)check(!device_unregister(dev),"remove the fixed rail");
	else if(dev)free(dev);
	check(!gpiochip_remove(&t.chip),"release the fixed rail GPIO");
}

static void test_parent_bindings(void){
	char blob[1024];
	fdt tree=blob;
	of_node child={.fdt=&tree,.node=0},parent={.fdt=&tree};
	device dev={0};
	struct test_data data[2]={0};
	regulator_desc desc={.name="regulator-selftest-child",.ops=&test_ops,.supply_name="vin"};
	regulator_desc parent_desc={.name="regulator-selftest-parent",.ops=&test_ops};
	regulator_config config={.dev=&dev,.of_node=&child,.supply_of_node=&child,.driver_data=&data[0]};
	regulator_dev*rdev=NULL,*supply=NULL;
	regulator*reg=NULL;
	int node;
	strlcpy(dev.id,"regulator-selftest-bindings",sizeof(dev.id));
	if(fdt_create_empty_tree(blob,sizeof(blob))||(node=fdt_add_subnode(tree,0,"parent"))<0||
	   fdt_setprop_u32(tree,node,"phandle",1)){
		check(false,"create regulator parent bindings");
		return;
	}
	rdev=regulator_register(&desc,&config);
	if(rdev)reg=regulator_get(NULL,desc.name);
	check(reg&&!regulator_enable(reg)&&data[0].enabled,
		"a supply omitted from firmware does not defer an independent rail");
	if(reg){
		check(!regulator_disable(reg),"disable a rail without a described supply");
		regulator_put(reg),reg=NULL;
	}
	if(rdev){
		check(!regulator_unregister(rdev),"release an independent firmware rail");
		rdev=NULL;
	}
	for(unsigned phandle=0;phandle<=2;phandle+=2){
		if(fdt_setprop_u32(tree,0,"vin-supply",phandle))return;
		data[0].enabled=false;
		rdev=regulator_register(&desc,&config);
		if(rdev)reg=regulator_get(NULL,desc.name);
		check(reg&&regulator_enable(reg)==EPROBE_DEFER&&!data[0].enabled,
			"a zero or dangling explicit supply cannot enable independently");
		if(reg)regulator_put(reg),reg=NULL;
		if(rdev)check(!regulator_unregister(rdev),"release a rail with an unresolved supply");
	}
	if(fdt_setprop_u32(tree,0,"vin-supply",1))return;
	parent.node=fdt_subnode_offset(tree,0,"parent");
	rdev=regulator_register(&desc,&config);
	if(!rdev){check(false,"register a rail with a pending supply");return;}
	reg=regulator_get(NULL,desc.name);
	check(reg&&regulator_enable(reg)==EPROBE_DEFER,
		"an explicit supply still waits for its provider");
	config.of_node=&parent,config.driver_data=&data[1];
	supply=regulator_register(&parent_desc,&config);
	check(supply&&reg&&!regulator_enable(reg)&&data[1].enabled,
		"retry enabling a rail after its described supply appears");
	if(reg){
		check(!regulator_disable(reg),"disable a rail and its described supply");
		regulator_put(reg);
	}
	check(!regulator_unregister(rdev),"release the dependent rail");
	if(supply)check(!regulator_unregister(supply),"release the described supply");
}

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
	log_debug("=== regulator self test start ===");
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
	regulator*peer=regulator_get(NULL,desc.name);
	check(peer!=NULL,"open another consumer of the shared rail");
	if(peer){
		check(!regulator_set_voltage(peer,1100000,1150000)&&regulator_get_voltage(reg)==1100000,
			"aggregate the highest minimum across consumers");
		check(!regulator_set_voltage(reg,0,INT_MAX)&&regulator_get_voltage(peer)==1100000,
			"releasing a proxy vote preserves another consumer's floor");
		check(regulator_set_voltage(reg,1000000,1000000)==EINVAL&&regulator_get_voltage(peer)==1100000,
			"reject incompatible ranges without changing the rail");
		check(regulator_set_voltage_sel(reg,1)==EINVAL&&regulator_get_voltage(peer)==1100000,
			"explicit selectors also respect other consumers");
		check(!regulator_put_checked(peer)&&regulator_get_voltage(reg)==1000000,
			"closing a consumer releases only its voltage vote");
		check(!regulator_set_voltage(reg,1000000,1100000),"restore the surviving consumer's range");
	}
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
	test_parent_bindings();
	test_downstream_fixed_regulator();
	test_sparse_votes();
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
