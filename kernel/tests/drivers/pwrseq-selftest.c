/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "pwrseq-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/connections/gpio.h>
#include<kernel/power/pwrseq.h>
#include<kernel/power/regulator.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}

struct sequence_test{
	device parent,consumer;
	bool inputs,wlan,bt;
	unsigned on,off;
	int fail_on,fail_off;
};

static int match(struct pwrseq_device*p,device*consumer){
	struct sequence_test*t=pwrseq_device_get_drvdata(p);
	return consumer==&t->consumer;
}

static int inputs_on(struct pwrseq_device*p){
	struct sequence_test*t=pwrseq_device_get_drvdata(p);
	t->inputs=true;
	t->on++;
	return 0;
}

static int inputs_off(struct pwrseq_device*p){
	struct sequence_test*t=pwrseq_device_get_drvdata(p);
	t->inputs=false;
	t->off++;
	return 0;
}

static int wlan_on(struct pwrseq_device*p){
	struct sequence_test*t=pwrseq_device_get_drvdata(p);
	t->wlan=true;
	return t->inputs?0:EIO;
}

static int wlan_off(struct pwrseq_device*p){
	struct sequence_test*t=pwrseq_device_get_drvdata(p);
	t->wlan=false;
	return 0;
}

static int bt_on(struct pwrseq_device*p){
	struct sequence_test*t=pwrseq_device_get_drvdata(p);
	t->bt=true;
	return t->inputs?t->fail_on:EIO;
}

static int bt_off(struct pwrseq_device*p){
	struct sequence_test*t=pwrseq_device_get_drvdata(p);
	if(t->fail_off)return t->fail_off;
	t->bt=false;
	return 0;
}

static const struct pwrseq_unit_data inputs={.name="inputs",.enable=inputs_on,.disable=inputs_off};
static const struct pwrseq_unit_data*const deps[]={&inputs,NULL};
static const struct pwrseq_unit_data wlan={.name="wlan",.deps=deps,.enable=wlan_on,.disable=wlan_off};
static const struct pwrseq_unit_data bt={.name="bt",.deps=deps,.enable=bt_on,.disable=bt_off};
static const struct pwrseq_target_data wlan_target={.name="wlan",.unit=&wlan};
static const struct pwrseq_target_data bt_target={.name="bluetooth",.unit=&bt};
static const struct pwrseq_target_data*const targets[]={&wlan_target,&bt_target,NULL};

static void test_sequences(void){
	struct sequence_test t={.parent={.status=DEVICE_STARTED}};
	struct pwrseq_config config={.parent=&t.parent,.drvdata=&t,.match=match,.targets=targets};
	struct pwrseq_device*p=pwrseq_device_register(&config);
	struct pwrseq_desc*w=NULL,*b=NULL,*second=NULL;
	if(!check(p!=NULL,"register a shared dependency graph"))return;
	w=pwrseq_get(&t.consumer,"wlan");
	b=pwrseq_get(&t.consumer,"bluetooth");
	second=pwrseq_get(&t.consumer,"bluetooth");
	if(!check(w&&b&&second,"independent descriptors name their targets"))goto done;
	check(pwrseq_device_unregister(p)==EBUSY,"descriptors pin provider removal");
	check(!pwrseq_enable(w)&&!pwrseq_enable(w)&&t.on==1&&t.wlan&&t.inputs,
		"nested consumer references enable hardware once");
	check(!pwrseq_disable(w)&&pwrseq_get_state(w)==PWRSEQ_STATE_ON&&t.wlan,
		"one nested release preserves power");
	check(!pwrseq_enable(b)&&!pwrseq_enable(second)&&t.on==1&&t.bt,
		"different consumers share their common dependency");
	check(!pwrseq_disable(w)&&!t.wlan&&t.bt&&t.inputs&&!t.off,
		"WLAN off leaves Bluetooth and shared inputs active");
	check(!pwrseq_disable(second)&&t.bt,"a second Bluetooth consumer holds its enable line");
	t.fail_off=EIO;
	check(pwrseq_disable(b)==EIO&&pwrseq_get_state(b)==PWRSEQ_STATE_UNKNOWN&&t.inputs,
		"failed disable retains unfinished dependencies");
	check(pwrseq_put(b)==EBUSY&&pwrseq_enable(b)==EBUSY,
		"rollback state cannot be freed or enabled over");
	t.fail_off=0;
	check(!pwrseq_disable(b)&&!t.bt&&!t.inputs&&t.off==1,
		"retry completes the retained disable exactly once");
	t.fail_on=EIO;
	check(pwrseq_enable(b)==EIO&&!t.bt&&!t.inputs&&t.on==2&&t.off==2,
		"enable error rolls back all acquired dependencies");
	t.fail_off=EAGAIN;
	check(pwrseq_enable(b)==EAGAIN&&t.inputs&&t.bt,
		"failed rollback preserves the powered resources");
	t.fail_on=t.fail_off=0;
	check(!pwrseq_disable(b)&&!t.inputs&&!t.bt,"failed enable cleanup is retryable");
	t.parent.unregistering=true;
	check(pwrseq_enable(b)==ENODEV&&!pwrseq_get(&t.consumer,"wlan")&&errno==EPROBE_DEFER,
		"removing providers reject new acquisitions and enables");
	t.parent.unregistering=false;
done:
	if(second){pwrseq_disable(second);check(!pwrseq_put(second),"release second descriptor");}
	if(b){pwrseq_disable(b);check(!pwrseq_put(b),"release Bluetooth descriptor");}
	if(w){pwrseq_disable(w);pwrseq_disable(w);check(!pwrseq_put(w),"release WLAN descriptor");}
	check(!pwrseq_device_unregister(p),"unregister a drained provider");
	struct pwrseq_unit_data cycle={.name="cycle"};
	const struct pwrseq_unit_data*cycle_deps[]={&cycle,NULL};
	cycle.deps=cycle_deps;
	struct pwrseq_target_data cycle_target={.name="cycle",.unit=&cycle};
	const struct pwrseq_target_data*cycle_targets[]={&cycle_target,NULL};
	config.targets=cycle_targets;
	p=pwrseq_device_register(&config);
	check(!p&&errno==ELOOP,"cyclic dependencies are rejected at registration");
	if(p)pwrseq_device_unregister(p);
}

struct pmu_test{
	uint64_t storage[512];
	void*tree;
	device gpio,bt,wlan;
	device*pmu;
	gpio_chip chip;
	regulator_dev*supply;
	regulator_desc supply_desc;
	bool supply_on;
	bool pins[2];
};

static struct pmu_test pmu_tests[4];

static int supply_enable(regulator_dev*rdev){
	struct pmu_test*t=regulator_get_drvdata(rdev);
	t->supply_on=true;
	return 0;
}

static int supply_disable(regulator_dev*rdev){
	struct pmu_test*t=regulator_get_drvdata(rdev);
	t->supply_on=false;
	return 0;
}

static const regulator_ops supply_ops={.enable=supply_enable,.disable=supply_disable};

static int gpio_set(gpio_chip*chip,unsigned pin,bool value){
	struct pmu_test*t=gpiochip_get_data(chip);
	t->pins[pin]=value;
	return 0;
}

static int gpio_get(gpio_chip*chip,unsigned pin){
	struct pmu_test*t=gpiochip_get_data(chip);
	return t->pins[pin];
}

static int gpio_input(gpio_chip*chip,unsigned pin){
	return gpio_set(chip,pin,false);
}

static const gpio_ops gpio_callbacks={
	.direction_input=gpio_input,.direction_output=gpio_set,.set=gpio_set,.get=gpio_get,
};

static int pmu_tree(struct pmu_test*t,unsigned variant){
	int node,parent,r;
	fdt32_t gpio[]={cpu_to_fdt32(1),0,0};
	t->tree=t->storage;
	if((r=fdt_create_empty_tree(t->tree,sizeof(t->storage))))return r;
	node=fdt_add_subnode(t->tree,0,"gpio");
	if(node<0)return node;
	if((r=fdt_setprop_u32(t->tree,node,"phandle",1)))return r;
	if((r=fdt_setprop_u32(t->tree,node,"#gpio-cells",2)))return r;
	if((r=fdt_setprop_empty(t->tree,node,"gpio-controller")))return r;
	node=fdt_add_subnode(t->tree,0,"pmu");
	if(node<0)return node;
	if((r=fdt_setprop_string(t->tree,node,"compatible",variant==3?"qcom,cnss-peach":"qcom,wcn7860-pmu")))return r;
	if((r=fdt_setprop(t->tree,node,variant==3?"wlan-en-gpio":"wlan-enable-gpios",gpio,sizeof(gpio))))return r;
	if(variant==3&&(r=fdt_setprop_u32(t->tree,node,"vdd-wlan-aon-supply",2)))return r;
	gpio[1]=cpu_to_fdt32(1);
	if(variant==3&&(r=fdt_setprop(t->tree,node,"qcom,bt-en-gpio",gpio,sizeof(gpio))))return r;
	if(variant<2&&(r=fdt_setprop(t->tree,node,variant?"qcom,bt-reset-gpio":"bt-enable-gpios",gpio,sizeof(gpio))))return r;
	parent=fdt_add_subnode(t->tree,node,"regulators");
	if(parent<0)return parent;
	node=fdt_add_subnode(t->tree,parent,"aon");
	if(node<0)return node;
	if((r=fdt_setprop_u32(t->tree,node,"phandle",2)))return r;
	node=fdt_add_subnode(t->tree,0,"bluetooth");
	if(node<0)return node;
	if((r=fdt_setprop_u32(t->tree,node,variant==3?"qcom,bt-vdd-wlan-aon-supply":"vddaon-supply",2)))return r;
	if(variant==3&&(r=fdt_setprop_string(t->tree,node,"compatible","qcom,peach-bt")))return r;
	if(variant>=2&&(r=fdt_setprop(t->tree,node,"qcom,bt-reset-gpio",gpio,sizeof(gpio))))return r;
	node=fdt_add_subnode(t->tree,0,"wlan");
	if(node<0)return node;
	if((r=fdt_setprop_u32(t->tree,node,"vddaon-supply",2)))return r;
	t->gpio.of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/gpio")};
	t->bt.of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/bluetooth")};
	t->wlan.of=(of_node){.fdt=&t->tree,.node=fdt_path_offset(t->tree,variant==3?"/pmu":"/wlan")};
	return 0;
}

static void test_pmu(unsigned variant){
	struct pmu_test*t=&pmu_tests[variant];
	struct pwrseq_desc*b=NULL,*w=NULL;
	of_match*match=NULL;
	int r,node;
	if(!check(!pmu_tree(t,variant),"construct a WCN power binding fixture"))return;
	t->gpio.status=DEVICE_STARTED;
	snprintf(t->gpio.id,sizeof(t->gpio.id),"wcn-gpio-test-%u",variant);
	t->chip=(gpio_chip){.label="pwrseq-test",.dev=&t->gpio,.ops=&gpio_callbacks,
		.driver_data=t,.ngpio=2,.base=-1,.of_fdt=t->tree,.of_node=t->gpio.of.node,.of_node_valid=true};
	if(!check(!gpiochip_add(&t->chip),"register the fixture's GPIO provider"))return;
	if(variant==3){
		of_node supply_node={.fdt=&t->tree,.node=fdt_path_offset(t->tree,"/pmu/regulators/aon")};
		regulator_config config={.dev=&t->gpio,.of_node=&supply_node,.driver_data=t};
		t->supply_desc=(regulator_desc){.name="wcn-test-aon",.ops=&supply_ops,.fixed_uV=900000};
		t->supply=regulator_register(&t->supply_desc,&config);
		if(!check(t->supply!=NULL,"register the downstream shared input supply"))goto done;
	}
	node=fdt_path_offset(t->tree,"/pmu");
	const driver*drv=driver_find_by_node(t->tree,node,&match);
	if(!check(drv&&match,"match the actual WCN PMU driver"))goto done;
	t->pmu=device_create_by_driver(drv);
	if(!check(t->pmu!=NULL,"allocate the PMU device"))goto done;
	snprintf(t->pmu->id,sizeof(t->pmu->id),"wcn-pmu-test-%u",variant);
	t->pmu->of=(of_node){.fdt=&t->tree,.node=node,.match=match};
	if(!check(!device_register(drv_system,t->pmu),"register the PMU device"))goto done;
	r=driver_call_probe(t->pmu);
	if(!check(!r,"probe the actual PMU with mainline or legacy GPIO bindings"))goto done;
	b=pwrseq_get(&t->bt,"bluetooth");
	w=pwrseq_get(&t->wlan,"wlan");
	if(!check(b&&w,"resolve consumers through their PMU supply phandles"))goto done;
	check(!pwrseq_enable(b)&&t->pins[1]&&!t->pins[0],"Bluetooth alone never asserts WLAN enable");
	check(!pwrseq_enable(w)&&t->pins[0]&&t->pins[1],"both radios can hold power concurrently");
	if(variant==3)check(t->supply_on,"split downstream nodes share one enabled PMU input");
	check(!pwrseq_disable(b)&&t->pins[0]&&!t->pins[1],"Bluetooth off leaves WLAN enabled");
	check(!pwrseq_enable(b)&&!pwrseq_disable(w)&&!t->pins[0]&&t->pins[1],
		"WLAN off leaves Bluetooth enabled");
done:
	if(b){check(!pwrseq_disable(b),"disable the fixture Bluetooth consumer");check(!pwrseq_put(b),"put Bluetooth");}
	if(w){check(!pwrseq_disable(w),"disable the fixture WLAN consumer");check(!pwrseq_put(w),"put WLAN");}
	if(t->pmu)check(!device_unregister(t->pmu),"remove the fixture PMU");
	if(t->supply)check(!regulator_unregister(t->supply)&&!t->supply_on,"remove the downstream input supply");
	check(!gpiochip_remove(&t->chip),"remove the fixture GPIO provider");
}

static int pwrseq_selftest(void){
	passed=failed=0;
	test_sequences();
	for(unsigned i=0;i<ARRAY_SIZE(pmu_tests);i++)test_pmu(i);
	log_info("Power sequencing self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(pwrseq,"pwrseq","Shared WCN power sequencing",pwrseq_selftest,SELFTEST_DEFAULT);
