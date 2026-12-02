/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * GPIO and pin control framework self test
 */

#define TAG "gpio-pinctrl-test"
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
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>

struct test_gpio_data{
	bool value[4];
	bool output[4];
	unsigned function;
	enum pin_config_param config;
};

static size_t passed,failed;
static const unsigned test_pins[]={0,1};
static const char*const test_groups[]={"pair"};

static void check(bool ok,const char*what){
	if(ok){
		passed++;
		log_debug("pass: %s",what);
	}else{
		failed++;
		log_error("FAIL: %s",what);
	}
}

static int test_direction(gpio_chip*chip,unsigned off){
	struct test_gpio_data*d=gpiochip_get_data(chip);
	return d->output[off]?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}
static int test_input(gpio_chip*chip,unsigned off){
	struct test_gpio_data*d=gpiochip_get_data(chip);
	d->output[off]=false;
	return 0;
}

static int test_output(gpio_chip*chip,unsigned off,bool val){
	struct test_gpio_data*d=gpiochip_get_data(chip);
	d->output[off]=true;
	d->value[off]=val;
	return 0;
}

static int test_get(gpio_chip*chip,unsigned off){
	struct test_gpio_data*d=gpiochip_get_data(chip);
	return d->value[off]?1:0;
}

static int test_set(gpio_chip*chip,unsigned off,bool val){
	struct test_gpio_data*d=gpiochip_get_data(chip);
	d->value[off]=val;
	return 0;
}

static const gpio_ops test_gpio_ops={
	.get_direction=test_direction,
	.direction_input=test_input,
	.direction_output=test_output,
	.get=test_get,
	.set=test_set,
};

static int test_groups_count(pinctrl_dev*p){
	(void)p;
	return 1;
}
static const char*test_group_name(pinctrl_dev*p,unsigned n){
	(void)p;
	return n?NULL:"pair";
}

static int test_group_pins(pinctrl_dev*p,unsigned n,const unsigned**pins,unsigned*num){
	(void)p;
	if(n)return EINVAL;
	*pins=test_pins;
	*num=2;
	return 0;
}
static int test_functions_count(pinctrl_dev*p){
	(void)p;
	return 2;
}
static const char*test_function_name(pinctrl_dev*p,unsigned n){
	(void)p;
	return n==0?"gpio":n==1?"uart":NULL;
}

static int test_function_groups(pinctrl_dev*p,unsigned n,const char*const**groups,unsigned*num){
	(void)p;
	if(n>1)return EINVAL;
	*groups=test_groups;
	*num=1;
	return 0;
}

static int test_mux(pinctrl_dev*p,unsigned function,unsigned group){
	struct test_gpio_data*d=pinctrl_get_drvdata(p);
	if(group)return EINVAL;
	d->function=function;
	return 0;
}

static int test_config(pinctrl_dev*p,unsigned pin,enum pin_config_param param,uint32_t arg){
	struct test_gpio_data*d=pinctrl_get_drvdata(p);
	if(pin>1)return EINVAL;
	d->config=param;
	(void)arg;
	return 0;
}

static const pinctrl_ops test_pinctrl_ops={
	.get_groups_count=test_groups_count,
	.get_group_name=test_group_name,
	.get_group_pins=test_group_pins,
	.get_functions_count=test_functions_count,
	.get_function_name=test_function_name,
	.get_function_groups=test_function_groups,
	.set_mux=test_mux,
	.pin_config_set=test_config,
};

static void gpio_pinctrl_selftest(void){
	device dev;
	struct test_gpio_data data;
	gpio_chip chip;
	gpio_desc*desc;
	gpio_desc*active_low;
	gpio_desc*drain;
	pinctrl_pin_desc pins[]={{0,"pin0"},{1,"pin1"}};
	pinctrl_desc pdesc={
		.name="pinctrl-selftest",
		.pins=pins,
		.npins=2,
		.ops=&test_pinctrl_ops,
	};
	pinctrl_dev*pctldev;
	passed=failed=0;
	memzero(&dev,sizeof(dev));
	memzero(&data,sizeof(data));
	memzero(&chip,sizeof(chip));
	strlcpy(dev.id,"gpio-pinctrl-selftest",sizeof(dev.id));
	chip=(gpio_chip){
		.label=dev.id,
		.dev=&dev,
		.ops=&test_gpio_ops,
		.driver_data=&data,
		.ngpio=4,
		.base=-1,
	};
	log_debug("=== gpio/pinctrl self test start ===");
	check(gpiochip_add(&chip)==0,"register gpio chip");
	desc=gpio_to_desc(&chip,0,GPIO_ACTIVE_HIGH);
	check(desc!=NULL&&gpiod_request(desc,"test")==0,"request gpio descriptor");
	check(gpiod_direction_output(desc,true)==0&&data.value[0],"drive active-high output");
	check(gpiod_get_value(desc)==1,"read active-high value");
	active_low=gpio_to_desc(&chip,1,GPIO_ACTIVE_LOW);
	check(active_low&&gpiod_direction_output(active_low,true)==0&&!data.value[1],"invert active-low output");
	check(active_low&&gpiod_get_value(active_low)==1,"invert active-low input");
	drain=gpio_to_desc(&chip,2,GPIO_OPEN_DRAIN);
	check(drain&&gpiod_direction_output(drain,true)==0&&!data.output[2],"open-drain high releases line");
	check(drain&&gpiod_set_value(drain,false)==0&&data.output[2]&&!data.value[2],"open-drain low drives line");
	pctldev=pinctrl_register(&pdesc,&dev,&data);
	check(pctldev!=NULL,"register pinctrl provider");
	check(pctldev&&pinctrl_set_mux(pctldev,"uart","pair")==0&&data.function==1,"select mux function and group");
	check(
		pctldev&&pinctrl_group_config_set(pctldev,"pair",PIN_CONFIG_BIAS_PULL_UP,1)==0&&data.config==PIN_CONFIG_BIAS_PULL_UP,
		"apply group pin configuration"
	);
	if(pctldev)check(pinctrl_unregister(pctldev)==0,"unregister pinctrl provider");
	gpiod_put(drain);
	gpiod_put(active_low);
	gpiod_put(desc);
	check(gpiochip_remove(&chip)==0,"unregister gpio chip");
	log_info("=== gpio/pinctrl self test done: %zu passed, %zu failed ===",passed,failed);
}

static int gpio_selftest_entry(void){
	gpio_pinctrl_selftest();
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(gpio,"gpio","GPIO/pinctrl self test",gpio_selftest_entry,SELFTEST_DEFAULT);
