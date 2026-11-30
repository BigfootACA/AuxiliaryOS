/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A powered hall switch (docs/design/described-supplies.md section 5): gpio-keys
 * powers the sensor in probe, waits for valid output, then registers its input
 * device; a failure unwinds in order; remove releases in two stages by flag.
 * On a fake GPIO chip and fake regulators the test drives.
 */

#define TAG "lid-supply-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/connections/gpio.h>
#include<kernel/interaction/input/input.h>
#include<kernel/power/regulator.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/button/gpio-keys.h"

#define BLOB 4096
#define RAILS 6
static unsigned passed,failed;
static uint8_t tree[BLOB] __attribute__((aligned(8)));
static fdt tree_handle=tree;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

/* The fake GPIO chip: each line's level; the first read after a rail's enable is timed. */
static volatile int level[32];
static gpio_chip chip;
static unsigned line_requests[32],line_frees[32];
static volatile uint64_t first_read_ms[32];
static int line_get(gpio_chip*c,unsigned offset){
	(void)c;
	if(offset>=32)return -EINVAL;
	if(!first_read_ms[offset])first_read_ms[offset]=timer_read_milliseconds();
	return level[offset];
}
static int line_request(gpio_chip*c,unsigned offset){(void)c;if(offset<32)line_requests[offset]++;return 0;}
static void line_free(gpio_chip*c,unsigned offset){(void)c;if(offset<32)line_frees[offset]++;}
static int line_input(gpio_chip*c,unsigned offset){(void)c;(void)offset;return 0;}
static int line_direction(gpio_chip*c,unsigned offset){(void)c;(void)offset;return GPIO_DIRECTION_INPUT;}
static int line_set(gpio_chip*c,unsigned offset,bool value){(void)c;(void)offset;(void)value;return EPERM;}
static int line_output(gpio_chip*c,unsigned offset,bool value){(void)c;(void)offset;(void)value;return EPERM;}
static const gpio_ops line_ops={.get=line_get,.set=line_set,.direction_input=line_input,
	.direction_output=line_output,.get_direction=line_direction,.request=line_request,.free=line_free};
static int chip_probe(device*dev){
	chip=(gpio_chip){.dev=dev,.label=dev->id,.base=-1,.ngpio=32,.ops=&line_ops};
	int r=gpiochip_prepare(&chip);
	return r?r:gpiochip_publish(&chip);
}
static const driver chip_driver={.id="lid-supply-test-gpio",.type=DRIVER_PINCTRL,.probe=chip_probe};

/* An interrupt-capable chip whose set_type can be made to fail, to fail the probe after enable. */
static gpio_chip irq_gpio_chip;
static irq_domain*irq_gpio_domain;
static irq_chip irq_gpio_irqchip={.name="lid-supply-test-irq"};
static volatile int irq_type_error;
static int irq_type_set(irq_data*data,irq_type type){(void)data;(void)type;return irq_type_error;}
static void irq_nop(irq_data*data){(void)data;}
static int irq_map(irq_domain*domain,irq_data*data){(void)domain;(void)data;return 0;}
static const irq_domain_ops irq_gpio_ops={.map=irq_map};
static const gpio_ops irq_line_ops={.get=line_get,.set=line_set,.direction_input=line_input,
	.direction_output=line_output,.get_direction=line_direction,.request=line_request,.free=line_free};
static int irq_chip_probe(device*dev){
	irq_gpio_irqchip.set_type=irq_type_set;
	irq_gpio_irqchip.enable=irq_nop;
	irq_gpio_irqchip.disable=irq_nop;
	if(!(irq_gpio_domain=irq_domain_create("lid-supply-test-irq",of_node_get_fdt(&dev->of),dev->of.node,32,
		&irq_gpio_irqchip,&irq_gpio_ops,NULL,NULL,0)))return errno?:ENOMEM;
	irq_gpio_chip=(gpio_chip){.dev=dev,.label=dev->id,.base=-1,.ngpio=32,.ops=&irq_line_ops};
	int r=gpiochip_prepare(&irq_gpio_chip);
	return r?r:gpiochip_publish(&irq_gpio_chip);
}
static const driver irq_chip_driver={.id="lid-supply-test-gpio-irq",.type=DRIVER_PINCTRL,.probe=irq_chip_probe};

/* The fake rails: 1.0 V to 2.0 V in 100 mV steps, each with injectable errors. */
struct rail{
	regulator_dev*rdev;
	device dev;
	regulator_desc desc;
	char name[24];
	bool enabled;
	unsigned selector,enables,disables,enable_attempts;
	unsigned busy;
	int enable_error,disable_error,voltage_error;
	uint64_t enabled_ms;
};
static struct rail rails[RAILS];
static int rail_enable(regulator_dev*rdev){
	struct rail*r=regulator_get_drvdata(rdev);
	r->enable_attempts++;
	if(r->busy){r->busy--;return EBUSY;}
	if(r->enable_error)return r->enable_error;
	r->enables++,r->enabled=true,r->enabled_ms=timer_read_milliseconds();
	return 0;
}
static int rail_disable(regulator_dev*rdev){
	struct rail*r=regulator_get_drvdata(rdev);
	if(r->disable_error)return r->disable_error;
	r->disables++,r->enabled=false;
	return 0;
}
static int rail_is_enabled(regulator_dev*rdev){return ((struct rail*)regulator_get_drvdata(rdev))->enabled;}
static int rail_get_sel(regulator_dev*rdev){return (int)((struct rail*)regulator_get_drvdata(rdev))->selector;}
static int rail_set_sel(regulator_dev*rdev,unsigned selector){
	struct rail*r=regulator_get_drvdata(rdev);
	if(r->voltage_error)return r->voltage_error;
	r->selector=selector;
	return 0;
}
static const regulator_ops rail_ops={.enable=rail_enable,.disable=rail_disable,.is_enabled=rail_is_enabled,
	.get_voltage_sel=rail_get_sel,.set_voltage_sel=rail_set_sel};

static bool rail_register(unsigned i){
	struct rail*r=&rails[i];
	char path[32];
	snprintf(r->name,sizeof(r->name),"lid-supply-rail-%u",i);
	snprintf(path,sizeof(path),"/rail%u",i);
	of_node node={.fdt=&tree_handle,.node=fdt_path_offset(tree,path)};
	strlcpy(r->dev.id,r->name,sizeof(r->dev.id));
	r->desc=(regulator_desc){.name=r->name,.ops=&rail_ops,.n_voltages=11,.min_uV=1000000,.uV_step=100000};
	regulator_config config={.dev=&r->dev,.of_node=&node,.driver_data=r};
	return (r->rdev=regulator_register(&r->desc,&config))!=NULL;
}
/* Unregister succeeds only with no consumer handle open and the rail not in use. */
static bool rail_released(unsigned i){
	if(!rails[i].rdev||regulator_unregister(rails[i].rdev))return false;
	rails[i].rdev=NULL;
	return rail_register(i);
}
static int rail_uv(unsigned i){return 1000000+(int)rails[i].selector*100000;}

/* Each hall node has its own line and its own rail: hall<i> uses line i and rail<i>. */
static int build(void){
	int n;
	if(fdt_create_empty_tree(tree,BLOB))return EIO;
	n=fdt_add_subnode(tree,0,"gpio");
	if(n<0||fdt_setprop_u32(tree,n,"phandle",1)||fdt_setprop_u32(tree,n,"#gpio-cells",2)||
		fdt_setprop(tree,n,"gpio-controller",NULL,0))return EIO;
	n=fdt_add_subnode(tree,0,"gpio-irq");
	if(n<0||fdt_setprop_u32(tree,n,"phandle",2)||fdt_setprop_u32(tree,n,"#gpio-cells",2)||
		fdt_setprop(tree,n,"gpio-controller",NULL,0)||fdt_setprop(tree,n,"interrupt-controller",NULL,0))return EIO;
	for(unsigned i=0;i<RAILS;i++){
		char name[16];
		snprintf(name,sizeof(name),"rail%u",i);
		n=fdt_add_subnode(tree,0,name);
		if(n<0||fdt_setprop_string(tree,n,"regulator-name",name)||fdt_setprop_u32(tree,n,"phandle",10+i))return EIO;
		snprintf(name,sizeof(name),"hall%u",i);
		/* hall0..hall4 on the plain chip, hall5 on the interrupt-capable one. */
		const fdt32_t line[3]={cpu_to_fdt32(i==5?2:1),cpu_to_fdt32(i),cpu_to_fdt32(0)};
		n=fdt_add_subnode(tree,0,name);
		if(n<0||fdt_setprop_string(tree,n,"compatible","qcom,hall-switch")||
			fdt_setprop(tree,n,"hall-gpio",line,sizeof(line))||fdt_setprop_u32(tree,n,"vdd-supply",10+i))return EIO;
	}
	/* A hall switch whose supply has no regulator yet. */
	n=fdt_add_subnode(tree,0,"rail-late");
	if(n<0||fdt_setprop_string(tree,n,"regulator-name","late")||fdt_setprop_u32(tree,n,"phandle",30))return EIO;
	const fdt32_t late_line[3]={cpu_to_fdt32(1),cpu_to_fdt32(20),cpu_to_fdt32(0)};
	n=fdt_add_subnode(tree,0,"hall-late");
	if(n<0||fdt_setprop_string(tree,n,"compatible","qcom,hall-switch")||
		fdt_setprop(tree,n,"hall-gpio",late_line,sizeof(late_line))||fdt_setprop_u32(tree,n,"vdd-supply",30))return EIO;
	return 0;
}

static device*create(const driver*drv,const char*path,const char*id){
	device*dev=drv?device_create_by_driver(drv):NULL;
	if(!dev)return NULL;
	strlcpy(dev->id,id,sizeof(dev->id));
	dev->of=(of_node){.fdt=&tree_handle,.node=fdt_path_offset(tree,path)};
	if(device_register(drv_system,dev)){free(dev);return NULL;}
	return dev;
}
static input_dev*input_of(device*dev){return dev&&dev->data&&dev->status==DEVICE_STARTED?(input_dev*)dev->data:NULL;}
static bool lid_closed(input_dev*in){return (in->swstate[SW_LID/64U]>>(SW_LID%64U))&1U;}
static bool lid_registered(device*dev){
	input_dev*in=dev?(input_dev*)dev->data:NULL;
	return in&&input_test_capability(in,EV_SW,SW_LID)&&in->registered;
}

static int run_tests(void){
	passed=failed=0;
	for(unsigned i=0;i<32;i++)level[i]=1;
	if(!check(!build(),"build the fixture"))return EIO;
	const driver*keys=driver_find_by_id("gpio-keys");
	device*gpio=create(&chip_driver,"/gpio","lid-supply-test-gpio");
	device*irq_gpio=create(&irq_chip_driver,"/gpio-irq","lid-supply-test-gpio-irq");
	if(!check(gpio&&!driver_call_probe(gpio)&&irq_gpio&&!driver_call_probe(irq_gpio),"publish the fake GPIO chips"))
		return EIO;
	bool registered=true;
	for(unsigned i=0;i<RAILS;i++)registered&=rail_register(i);
	if(!check(registered,"register the fake rails"))return EIO;

	/* 1. The normal path: 1.8 V to 1.9 V, enable, 150 ms, then read and register. */
	level[0]=0;
	device*hall=create(keys,"/hall0","lid-supply-test-hall0");
	int r=hall?driver_call_probe(hall):ENOMEM;
	input_dev*in=input_of(hall);
	check(!r&&in,"a hall switch with vdd-supply probes");
	check(rails[0].enabled&&rails[0].enables==1&&rail_uv(0)>=1800000&&rail_uv(0)<=1900000,
		"probe sets the supply to 1.8 V to 1.9 V and enables it");
	check(first_read_ms[0]&&first_read_ms[0]>=rails[0].enabled_ms+150,
		"the line is first read at least 150 ms after the enable");
	check(in&&lid_closed(in),"the state read after the wait is reported");
	void*data=hall?hall->data:NULL;
	check(hall&&!driver_call_remove(hall)&&!rails[0].enabled&&rail_released(0)&&line_frees[0]==1,
		"remove releases in reverse order: the supply off and put, the line freed");
	check(hall&&hall->data==data,"the driver never frees dev->data");
	first_read_ms[0]=0;
	r=hall?driver_call_probe(hall):ENOMEM;
	check(!r&&input_of(hall)&&hall->data==data&&rails[0].enabled,"a reprobe on the same dev->data powers up again");
	if(hall)check(!device_unregister(hall)&&!rails[0].enabled&&rail_released(0),"unregister releases everything");

	/* 2. EBUSY is retried three times; a fourth fails the probe without EPROBE_DEFER. */
	rails[1].busy=3;
	hall=create(keys,"/hall1","lid-supply-test-hall1");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(!r&&rails[1].enabled&&rails[1].enable_attempts==4,"three EBUSY then success: the probe succeeds");
	if(hall)(void)device_unregister(hall);
	check(rail_released(1),"and its remove releases the rail");
	rails[1].busy=4,rails[1].enable_attempts=0;
	unsigned requests=line_requests[1],frees=line_frees[1];
	hall=create(keys,"/hall1","lid-supply-test-hall1b");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(r==EBUSY&&rails[1].enable_attempts==4&&!rails[1].enabled,"a fourth EBUSY fails the probe with EBUSY, not EPROBE_DEFER");
	check(hall&&!lid_registered(hall)&&hall->status!=DEVICE_STARTED,"no SW_LID input device after a completed unwind");
	check(line_requests[1]-requests==line_frees[1]-frees,"the line taken for the switch is given back");
	if(hall)(void)device_unregister(hall);
	check(rail_released(1),"the supply handle was put");
	rails[1].busy=0;

	/* 3. A set_voltage error unwinds the same way. */
	rails[2].voltage_error=EREMOTEIO;
	hall=create(keys,"/hall2","lid-supply-test-hall2");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(r==EREMOTEIO&&!rails[2].enabled&&hall&&!lid_registered(hall),"a set_voltage error fails the probe and unwinds");
	if(hall)(void)device_unregister(hall);
	rails[2].voltage_error=0;
	check(rail_released(2),"nothing is held after it");

	/* 4. A failure after the enable (the interrupt type is refused) disables the supply. */
	irq_type_error=EIO;
	hall=create(keys,"/hall5","lid-supply-test-hall5");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(r==EIO&&rails[5].enables==1&&!rails[5].enabled&&hall&&!lid_registered(hall),
		"an interrupt failure after the enable unwinds the input device and disables the supply");
	if(hall)(void)device_unregister(hall);
	check(rail_released(5),"and puts the supply");

	/* 5. An unwind whose disable fails is unwind-pending: the next remove finishes. */
	rails[5].disable_error=EREMOTEIO;
	hall=create(keys,"/hall5","lid-supply-test-hall5b");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(r==EIO&&rails[5].enabled&&hall&&hall->remove_pending,"a failed disable during the unwind keeps the supply on and remove_pending");
	check(!rail_released(5),"the handle is kept for the retry");
	rails[5].disable_error=0;
	irq_type_error=0;
	check(hall&&!device_unregister(hall)&&!rails[5].enabled&&rail_released(5),"the next remove disables and puts");

	/* 6. An unwind whose interrupt release fails leaves the input device, the supply on and the line held. */
	irq_type_error=0;
	hall=create(keys,"/hall5","lid-supply-test-hall5c");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(!r&&input_of(hall),"probe the interrupt-driven hall switch");
	gpio_keys_test_fail(GPIO_KEYS_TEST_IRQ_RELEASE,1,EREMOTEIO);
	frees=line_frees[5];
	r=hall?driver_call_remove(hall):ENOMEM;
	check(r==EREMOTEIO&&lid_registered(hall)&&rails[5].enabled&&line_frees[5]==frees,
		"a remove whose interrupt release fails keeps the input device, the supply and the line");
	r=hall?driver_call_remove(hall):ENOMEM;
	check(!r&&!rails[5].enabled&&line_frees[5]==frees+1&&rail_released(5),"the next remove continues from that step");
	if(hall)(void)device_unregister(hall);

	/* 7a. The worker is stopped before the interrupt is released: a failed stop leaves the handler. */
	hall=create(keys,"/hall5","lid-supply-test-hall5d");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(!r&&input_of(hall),"probe the interrupt-driven hall switch again");
	gpio_keys_test_fail(GPIO_KEYS_TEST_WORKER_STOP,1,EREMOTEIO);
	r=hall?driver_call_remove(hall):ENOMEM;
	check(r==EREMOTEIO&&irq_dispatch_domain(irq_gpio_domain,5,0),
		"a failed worker stop comes first: the interrupt handler is still there");
	r=hall?driver_call_remove(hall):ENOMEM;
	check(!r&&!irq_dispatch_domain(irq_gpio_domain,5,0)&&rail_released(5),"the next remove releases the handler and the rest");
	if(hall)(void)device_unregister(hall);

	/* 7. A remove whose worker stop fails touches nothing else. */
	hall=create(keys,"/hall3","lid-supply-test-hall3");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(!r&&input_of(hall),"probe another hall switch");
	gpio_keys_test_fail(GPIO_KEYS_TEST_WORKER_STOP,1,EREMOTEIO);
	r=hall?driver_call_remove(hall):ENOMEM;
	check(r==EREMOTEIO&&lid_registered(hall)&&rails[3].enabled,"a failed worker stop leaves the interrupt, input device and supply");
	/* 8. A remove whose input unregister fails keeps the supply and the line. */
	gpio_keys_test_fail(GPIO_KEYS_TEST_INPUT_UNREGISTER,1,EREMOTEIO);
	frees=line_frees[3];
	r=hall?driver_call_remove(hall):ENOMEM;
	check(r==EREMOTEIO&&rails[3].enabled&&line_frees[3]==frees,"a failed input unregister keeps the supply on and the line held");
	r=hall?driver_call_remove(hall):ENOMEM;
	check(!r&&!rails[3].enabled&&line_frees[3]==frees+1&&rail_released(3),"the next remove finishes with nothing released twice");
	if(hall)(void)device_unregister(hall);

	/* 9. A remove whose disable fails keeps the handle; the next remove disables and puts. */
	hall=create(keys,"/hall4","lid-supply-test-hall4");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(!r&&input_of(hall),"probe a hall switch for the disable failure");
	rails[4].disable_error=EREMOTEIO;
	r=hall?driver_call_remove(hall):ENOMEM;
	check(r==EREMOTEIO&&rails[4].enabled&&!rail_released(4),"a failed disable keeps the handle and fails the remove");
	rails[4].disable_error=0;
	r=hall?driver_call_remove(hall):ENOMEM;
	check(!r&&!rails[4].enabled&&rail_released(4),"the next remove disables and puts");
	if(hall)(void)device_unregister(hall);

	/* 10. A put that fails keeps the handle; the next remove puts it, once. */
	hall=create(keys,"/hall4","lid-supply-test-hall4b");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(!r&&input_of(hall),"probe a hall switch for the put failure");
	unsigned disables=rails[4].disables;
	rails[4].voltage_error=EREMOTEIO;
	r=hall?driver_call_remove(hall):ENOMEM;
	check(r==EREMOTEIO&&!rails[4].enabled&&!rail_released(4),"a failed put keeps the handle and fails the remove");
	rails[4].voltage_error=0;
	r=hall?driver_call_remove(hall):ENOMEM;
	check(!r&&rails[4].disables==disables+1&&rail_released(4),"the next remove puts it, without a second disable");
	if(hall)(void)device_unregister(hall);

	/* 11. A supply whose regulator is not registered defers the probe with nothing held. */
	requests=line_requests[20];
	hall=create(keys,"/hall-late","lid-supply-test-late");
	r=hall?driver_call_probe(hall):ENOMEM;
	check(r==EPROBE_DEFER&&line_requests[20]==requests,"a supply not registered yet defers with nothing held");
	struct rail late={0};
	strlcpy(late.dev.id,"lid-supply-late",sizeof(late.dev.id));
	late.desc=(regulator_desc){.name="lid-supply-late",.ops=&rail_ops,.n_voltages=11,.min_uV=1000000,.uV_step=100000};
	of_node late_node={.fdt=&tree_handle,.node=fdt_path_offset(tree,"/rail-late")};
	regulator_config late_config={.dev=&late.dev,.of_node=&late_node,.driver_data=&late};
	late.rdev=regulator_register(&late.desc,&late_config);
	r=hall?driver_call_probe(hall):ENOMEM;
	check(late.rdev&&!r&&late.enabled&&input_of(hall),"it probes once the regulator registers");
	if(hall)(void)device_unregister(hall);
	if(late.rdev)check(!regulator_unregister(late.rdev),"release the late regulator");

	for(unsigned i=0;i<RAILS;i++)if(rails[i].rdev)(void)regulator_unregister(rails[i].rdev);
	gpio_keys_test_fail(GPIO_KEYS_TEST_WORKER_STOP,0,0);
	gpio_keys_test_fail(GPIO_KEYS_TEST_IRQ_RELEASE,0,0);
	gpio_keys_test_fail(GPIO_KEYS_TEST_INPUT_UNREGISTER,0,0);
	log_info("lid supply self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(lid_supply,"lid-supply","powered hall switches through gpio-keys",run_tests,SELFTEST_DEFAULT);
