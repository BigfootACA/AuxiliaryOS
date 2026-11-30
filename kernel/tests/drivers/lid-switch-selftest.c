/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Lid switches through gpio-keys: a downstream qcom,hall-switch node, whose
 * own node is the switch with hall-gpio and no flags, and a gpio-keys child
 * with linux,input-type = EV_SW, on a fake GPIO chip the test drives.
 */

#define TAG "lid-switch-test"
#include<defines.h>
#include<errno.h>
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
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

#define BLOB 4096
static unsigned passed,failed;
static uint8_t tree[BLOB] __attribute__((aligned(8)));
static fdt tree_handle=tree;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

/* The fake GPIO chip: each line's level, set by the test. */
static volatile int level[32];
static gpio_chip chip;
static unsigned line_requests[32],line_frees[32];
static int line_get(gpio_chip*c,unsigned offset){(void)c;return offset<32?level[offset]:-EINVAL;}
static int line_request(gpio_chip*c,unsigned offset){(void)c;if(offset<32)line_requests[offset]++;return 0;}
static void line_free(gpio_chip*c,unsigned offset){(void)c;if(offset<32)line_frees[offset]++;}
static int line_input(gpio_chip*c,unsigned offset){(void)c;(void)offset;return 0;}
static int line_direction(gpio_chip*c,unsigned offset){(void)c;(void)offset;return GPIO_DIRECTION_INPUT;}
/* Inputs only: an output request is refused, as no key drives its line. */
static int line_set(gpio_chip*c,unsigned offset,bool value){(void)c;(void)offset;(void)value;return EPERM;}
static int line_output(gpio_chip*c,unsigned offset,bool value){(void)c;(void)offset;(void)value;return EPERM;}
static const gpio_ops line_ops={.get=line_get,.set=line_set,.direction_input=line_input,
	.direction_output=line_output,.get_direction=line_direction,.request=line_request,.free=line_free};
static int chip_probe(device*dev){
	chip=(gpio_chip){.dev=dev,.label=dev->id,.base=-1,.ngpio=32,.ops=&line_ops};
	int r=gpiochip_prepare(&chip);
	return r?r:gpiochip_publish(&chip);
}
static const driver chip_driver={.id="lid-switch-test-gpio",.type=DRIVER_PINCTRL,.probe=chip_probe};

/*
 * A second chip whose lines have interrupts: an irq domain on its node, as an
 * interrupt-capable GPIO controller has, which the test fires by hand. Line
 * 15 reads high twice, then low: it changes after the worker's first scan.
 */
static volatile int irq_level[32];
static volatile unsigned window_reads;
static gpio_chip irq_gpio_chip;
static irq_domain*irq_gpio_domain;
static irq_chip irq_gpio_irqchip={.name="lid-switch-test-irq"};
static int irq_type_set(irq_data*data,irq_type type){(void)data;(void)type;return 0;}
static void irq_nop(irq_data*data){(void)data;}
static int irq_map(irq_domain*domain,irq_data*data){(void)domain;(void)data;return 0;}
static const irq_domain_ops irq_gpio_ops={.map=irq_map};
static int irq_line_get(gpio_chip*c,unsigned offset){
	(void)c;
	if(offset==15)return __atomic_add_fetch(&window_reads,1,__ATOMIC_ACQ_REL)<=2U?1:0;
	return offset<32?irq_level[offset]:-EINVAL;
}
static const gpio_ops irq_line_ops={.get=irq_line_get,.set=line_set,.direction_input=line_input,
	.direction_output=line_output,.get_direction=line_direction};
static int irq_chip_probe(device*dev){
	irq_gpio_irqchip.set_type=irq_type_set;
	irq_gpio_irqchip.enable=irq_nop;
	irq_gpio_irqchip.disable=irq_nop;
	if(!(irq_gpio_domain=irq_domain_create("lid-switch-test-irq",of_node_get_fdt(&dev->of),dev->of.node,32,
		&irq_gpio_irqchip,&irq_gpio_ops,NULL,NULL,0)))return errno?:ENOMEM;
	irq_gpio_chip=(gpio_chip){.dev=dev,.label=dev->id,.base=-1,.ngpio=32,.ops=&irq_line_ops};
	int r=gpiochip_prepare(&irq_gpio_chip);
	return r?r:gpiochip_publish(&irq_gpio_chip);
}
static const driver irq_chip_driver={.id="lid-switch-test-gpio-irq",.type=DRIVER_PINCTRL,.probe=irq_chip_probe};

static int build(void){
	const fdt32_t open_hall[3]={cpu_to_fdt32(1),cpu_to_fdt32(31),cpu_to_fdt32(0)};
	const fdt32_t closed_hall[3]={cpu_to_fdt32(1),cpu_to_fdt32(9),cpu_to_fdt32(0)};
	const fdt32_t lid[3]={cpu_to_fdt32(1),cpu_to_fdt32(7),cpu_to_fdt32(1)};
	const fdt32_t power[3]={cpu_to_fdt32(1),cpu_to_fdt32(8),cpu_to_fdt32(1)};
	int n;
	if(fdt_create_empty_tree(tree,BLOB))return EIO;
	n=fdt_add_subnode(tree,0,"gpio");
	if(n<0||fdt_setprop_u32(tree,n,"phandle",1)||fdt_setprop_u32(tree,n,"#gpio-cells",2)||
		fdt_setprop(tree,n,"gpio-controller",NULL,0))return EIO;
	n=fdt_add_subnode(tree,0,"hall");
	if(n<0||fdt_setprop_string(tree,n,"compatible","qcom,hall-switch")||
		fdt_setprop(tree,n,"hall-gpio",open_hall,sizeof(open_hall)))return EIO;
	n=fdt_add_subnode(tree,0,"hall-closed");
	if(n<0||fdt_setprop_string(tree,n,"compatible","qcom,hall-switch")||
		fdt_setprop(tree,n,"hall-gpio",closed_hall,sizeof(closed_hall)))return EIO;
	n=fdt_add_subnode(tree,0,"keys");
	if(n<0||fdt_setprop_string(tree,n,"compatible","gpio-keys"))return EIO;
	int c=fdt_add_subnode(tree,fdt_path_offset(tree,"/keys"),"lid");
	if(c<0||fdt_setprop(tree,c,"gpios",lid,sizeof(lid))||fdt_setprop_u32(tree,c,"linux,input-type",EV_SW)||
		fdt_setprop_u32(tree,c,"linux,code",SW_LID))return EIO;
	c=fdt_add_subnode(tree,fdt_path_offset(tree,"/keys"),"power");
	if(c<0||fdt_setprop(tree,c,"gpios",power,sizeof(power))||fdt_setprop_u32(tree,c,"linux,code",KEY_POWER))return EIO;
	/* Polarity from the data: an active-low flag alone, and a hall switch that says it is active high. */
	const fdt32_t low_flag[3]={cpu_to_fdt32(1),cpu_to_fdt32(10),cpu_to_fdt32(1)};
	const fdt32_t high[3]={cpu_to_fdt32(1),cpu_to_fdt32(11),cpu_to_fdt32(0)};
	n=fdt_add_subnode(tree,0,"hall-low-flag");
	if(n<0||fdt_setprop_string(tree,n,"compatible","qcom,hall-switch")||
		fdt_setprop(tree,n,"hall-gpio",low_flag,sizeof(low_flag)))return EIO;
	n=fdt_add_subnode(tree,0,"hall-high");
	if(n<0||fdt_setprop_string(tree,n,"compatible","qcom,hall-switch")||
		fdt_setprop(tree,n,"hall-gpio",high,sizeof(high))||fdt_setprop(tree,n,"auxiliaryos,hall-active-high",NULL,0))return EIO;
	/* A valid child, then one gpio-keys does not handle; and a node that wants the first one's line after. */
	const fdt32_t line12[3]={cpu_to_fdt32(1),cpu_to_fdt32(12),cpu_to_fdt32(1)};
	n=fdt_add_subnode(tree,0,"keys-rollback");
	if(n<0||fdt_setprop_string(tree,n,"compatible","gpio-keys"))return EIO;
	/* fdt_add_subnode() puts each new child first: the valid one, added last, is the one probed first. */
	c=fdt_add_subnode(tree,fdt_path_offset(tree,"/keys-rollback"),"wheel");
	if(c<0||fdt_setprop(tree,c,"gpios",power,sizeof(power))||fdt_setprop_u32(tree,c,"linux,input-type",EV_REL)||
		fdt_setprop_u32(tree,c,"linux,code",REL_X))return EIO;
	c=fdt_add_subnode(tree,fdt_path_offset(tree,"/keys-rollback"),"a");
	if(c<0||fdt_setprop(tree,c,"gpios",line12,sizeof(line12))||fdt_setprop_u32(tree,c,"linux,code",KEY_A))return EIO;
	n=fdt_add_subnode(tree,0,"keys-reuse");
	if(n<0||fdt_setprop_string(tree,n,"compatible","gpio-keys"))return EIO;
	c=fdt_add_subnode(tree,fdt_path_offset(tree,"/keys-reuse"),"a");
	if(c<0||fdt_setprop(tree,c,"gpios",line12,sizeof(line12))||fdt_setprop_u32(tree,c,"linux,code",KEY_A))return EIO;
	/* debounce-interval = <0>: no debounce. */
	const fdt32_t line13[3]={cpu_to_fdt32(1),cpu_to_fdt32(13),cpu_to_fdt32(1)};
	n=fdt_add_subnode(tree,0,"keys-fast");
	if(n<0||fdt_setprop_string(tree,n,"compatible","gpio-keys"))return EIO;
	c=fdt_add_subnode(tree,fdt_path_offset(tree,"/keys-fast"),"b");
	if(c<0||fdt_setprop(tree,c,"gpios",line13,sizeof(line13))||fdt_setprop_u32(tree,c,"linux,code",KEY_A)||
		fdt_setprop_u32(tree,c,"debounce-interval",0))return EIO;
	/* On the interrupt-capable chip: a hall switch driven by its interrupt, and one whose line changes early. */
	n=fdt_add_subnode(tree,0,"gpio-irq");
	if(n<0||fdt_setprop_u32(tree,n,"phandle",2)||fdt_setprop_u32(tree,n,"#gpio-cells",2)||
		fdt_setprop(tree,n,"gpio-controller",NULL,0)||fdt_setprop(tree,n,"interrupt-controller",NULL,0))return EIO;
	const fdt32_t irq_line[3]={cpu_to_fdt32(2),cpu_to_fdt32(14),cpu_to_fdt32(0)};
	const fdt32_t window_line[3]={cpu_to_fdt32(2),cpu_to_fdt32(15),cpu_to_fdt32(0)};
	n=fdt_add_subnode(tree,0,"hall-irq");
	if(n<0||fdt_setprop_string(tree,n,"compatible","qcom,hall-switch")||
		fdt_setprop(tree,n,"hall-gpio",irq_line,sizeof(irq_line)))return EIO;
	n=fdt_add_subnode(tree,0,"hall-window");
	if(n<0||fdt_setprop_string(tree,n,"compatible","qcom,hall-switch")||
		fdt_setprop(tree,n,"hall-gpio",window_line,sizeof(window_line)))return EIO;
	n=fdt_add_subnode(tree,0,"keys-bad");
	if(n<0||fdt_setprop_string(tree,n,"compatible","gpio-keys"))return EIO;
	c=fdt_add_subnode(tree,fdt_path_offset(tree,"/keys-bad"),"wheel");
	if(c<0||fdt_setprop(tree,c,"gpios",power,sizeof(power))||fdt_setprop_u32(tree,c,"linux,input-type",EV_REL)||
		fdt_setprop_u32(tree,c,"linux,code",REL_X))return EIO;
	return 0;
}

static device*publish(const driver*drv,const char*path,const char*id,int*result){
	device*dev=drv?device_create_by_driver(drv):NULL;
	*result=ENOMEM;
	if(!dev)return NULL;
	strlcpy(dev->id,id,sizeof(dev->id));
	dev->of=(of_node){.fdt=&tree_handle,.node=fdt_path_offset(tree,path)};
	if((*result=device_register(drv_system,dev))){free(dev);return NULL;}
	*result=driver_call_probe(dev);
	return dev;
}

/* gpio-keys' state begins with its input device; only a started device has one worth reading. */
static input_dev*input_of(device*dev){return dev&&dev->data&&dev->status==DEVICE_STARTED?(input_dev*)dev->data:NULL;}

static bool key_down(input_dev*in,unsigned code){return (in->keystate[code/64U]>>(code%64U))&1U;}

/* What a hall switch reports, in order, while the test listens. */
static unsigned seen_count;
static struct{unsigned type,code;int value;}seen[16];
static bool listen_match(input_dev*dev,void*data){(void)data;return dev->name&&!strcmp(dev->name,"hall-switch");}
static void listen_event(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev;(void)data;
	if(seen_count<ARRAY_SIZE(seen))seen[seen_count].type=type,seen[seen_count].code=code,seen[seen_count].value=value;
	seen_count++;
}
static input_handler listener={.match=listen_match,.event=listen_event};

/* The fastest of five presses: polled every 10 ms, no debounce shows well under 10 ms at least once. */
static uint64_t fastest_press(input_dev*in,unsigned line,unsigned code){
	uint64_t best=UINT64_MAX;
	for(unsigned trial=0;trial<5U;trial++){
		uint64_t start=timer_read_milliseconds();
		level[line]=0;
		for(unsigned i=0;i<200U&&!key_down(in,code);i++)task_msleep(1);
		uint64_t took=timer_read_milliseconds()-start;
		if(key_down(in,code)&&took<best)best=took;
		level[line]=1;
		for(unsigned i=0;i<200U&&key_down(in,code);i++)task_msleep(1);
		task_msleep((trial*3U)%10U);
	}
	return best;
}
static bool lid_closed(input_dev*in){return (in->swstate[SW_LID/64U]>>(SW_LID%64U))&1U;}

/* The keys are polled every 10 ms with a 20 ms debounce: wait a bounded time for the state. */
static bool wait_lid(input_dev*in,bool closed){
	for(unsigned i=0;i<100U&&lid_closed(in)!=closed;i++)task_msleep(10);
	return lid_closed(in)==closed;
}

static int run_tests(void){
	int r;
	passed=failed=0;
	for(unsigned i=0;i<32;i++)level[i]=1;
	level[9]=0;
	if(!check(!build(),"build the fixture"))return EIO;
	const driver*keys_driver=driver_find_by_id("gpio-keys");
	device*gpio=publish(&chip_driver,"/gpio","lid-switch-test-gpio",&r);
	if(!check(gpio&&!r,"publish the fake GPIO chip"))return EIO;

	/* The downstream hall switch: its own node, hall-gpio without flags, low while the lid is closed. */
	device*hall=publish(keys_driver,"/hall","lid-switch-test-hall",&r);
	input_dev*in=input_of(hall);
	check(hall&&!r&&in,"a qcom,hall-switch node binds to gpio-keys");
	if(in){
		check(input_test_capability(in,EV_SW,SW_LID)&&!input_test_capability(in,EV_KEY,0)&&
			!strcmp(in->name,"hall-switch"),"it reports SW_LID as a switch, and nothing else");
		check(!lid_closed(in),"a high line is an open lid");
		level[31]=0;
		check(wait_lid(in,true),"the line going low closes the lid");
		level[31]=1;
		check(wait_lid(in,false),"the line going high opens it again");
	}

	/* A lid already closed when it is probed says so from the start, with a sync after it. */
	check(!input_register_handler(&listener),"listen to hall switches");
	seen_count=0;
	device*closed=publish(keys_driver,"/hall-closed","lid-switch-test-closed",&r);
	input_dev*closed_in=input_of(closed);
	check(closed&&!r&&closed_in&&lid_closed(closed_in),"a lid closed at probe is reported closed at once");
	bool initial=false;
	for(unsigned i=0;i+1U<seen_count&&i+1U<ARRAY_SIZE(seen);i++)
		if(seen[i].type==EV_SW&&seen[i].code==SW_LID&&seen[i].value==1&&seen[i+1].type==EV_SYN&&seen[i+1].code==SYN_REPORT)
			initial=true;
	check(initial,"the starting state is sent as EV_SW SW_LID 1 followed by SYN_REPORT");
	(void)input_unregister_handler(&listener);

	/* With an active-low flag the flags alone decide: a low line is asserted, closed, and not turned over twice. */
	level[10]=1;
	device*low_flag=publish(keys_driver,"/hall-low-flag","lid-switch-test-low-flag",&r);
	input_dev*low_in=input_of(low_flag);
	if(check(low_flag&&!r&&low_in&&!lid_closed(low_in),"an active-low hall switch at a high line is open")){
		level[10]=0;
		check(wait_lid(low_in,true),"an active-low hall switch at a low line is closed: the flag is applied once");
	}
	/* auxiliaryos,hall-active-high: a hall switch whose sensor drives the line high when the lid is closed. */
	level[11]=0;
	device*high=publish(keys_driver,"/hall-high","lid-switch-test-high",&r);
	input_dev*high_in=input_of(high);
	if(check(high&&!r&&high_in&&!lid_closed(high_in),"a hall switch marked auxiliaryos,hall-active-high at a low line is open")){
		level[11]=1;
		check(wait_lid(high_in,true),"a hall switch marked auxiliaryos,hall-active-high at a high line is closed");
	}

	/* gpio-keys with linux,input-type: an EV_SW lid child, active low, beside an ordinary key. */
	device*keys=publish(keys_driver,"/keys","lid-switch-test-keys",&r);
	input_dev*keys_in=input_of(keys);
	check(keys&&!r&&keys_in&&input_test_capability(keys_in,EV_SW,SW_LID)&&
		input_test_capability(keys_in,EV_KEY,KEY_POWER)&&!input_test_capability(keys_in,EV_KEY,SW_LID),
		"a gpio-keys child of linux,input-type EV_SW is a switch, the others stay keys");
	if(keys_in){
		level[7]=0;
		check(wait_lid(keys_in,true),"an active-low lid child closes when its line goes low");
		level[8]=0;
		for(unsigned i=0;i<100U&&!key_down(keys_in,KEY_POWER);i++)task_msleep(10);
		check(key_down(keys_in,KEY_POWER),"an ordinary key beside it still presses");
		level[7]=level[8]=1;
		check(wait_lid(keys_in,false),"the lid child opens again");
	}

	/* Interrupts: a switch with one is not polled; it changes when its interrupt fires. */
	for(unsigned i=0;i<32;i++)irq_level[i]=1;
	device*irq_gpio=publish(&irq_chip_driver,"/gpio-irq","lid-switch-test-gpio-irq",&r);
	if(check(irq_gpio&&!r&&irq_gpio_domain,"publish the interrupt-capable fake GPIO chip")){
		device*hall_irq=publish(keys_driver,"/hall-irq","lid-switch-test-hall-irq",&r);
		input_dev*irq_in=input_of(hall_irq);
		if(check(irq_in&&!lid_closed(irq_in),"a hall switch with an interrupt starts open")){
			/* Its worker scans once more after the interrupts are on: that scan is let finish first. */
			task_msleep(100);
			irq_level[14]=0;
			task_msleep(150);
			check(!lid_closed(irq_in),"with an interrupt the line is not polled: no change until it fires");
			bool handled=irq_dispatch_domain(irq_gpio_domain,14,0);
			check(handled&&wait_lid(irq_in,true),"its interrupt fires and the lid closes");
		}
		/* A line that changes after the worker's first scan, before the interrupts are on: the rescan sees it. */
		window_reads=0;
		device*window=publish(keys_driver,"/hall-window","lid-switch-test-hall-window",&r);
		input_dev*window_in=input_of(window);
		if(check(window_in,"start a hall switch whose line changes before its interrupt is on"))
			check(wait_lid(window_in,true)&&window_reads>=3U,
				"the scan after the interrupts are enabled sees the change no edge reported");
		/* Removing a switch takes its interrupt handler away with it. */
		bool removed=hall_irq&&!device_unregister(hall_irq);
		check(removed&&!irq_dispatch_domain(irq_gpio_domain,14,0),"a removed switch's interrupt has no handler left");
		if(window)(void)device_unregister(window);
	}

	/* An input type gpio-keys does not handle fails the probe. */
	device*bad=publish(keys_driver,"/keys-bad","lid-switch-test-bad",&r);
	check(bad&&r==ENOTSUP,"a child of linux,input-type EV_REL fails the probe");

	/* A probe that fails after a valid child gives that child's line back. */
	device*rollback=publish(keys_driver,"/keys-rollback","lid-switch-test-rollback",&r);
	{
		int first=fdt_first_subnode(tree,fdt_path_offset(tree,"/keys-rollback"));
		check(first>=0&&!strcmp(fdt_get_name(tree,first,NULL),"a"),"the rollback fixture's valid child comes first");
	}
	check(rollback&&r==ENOTSUP&&line_requests[12]==1&&line_frees[12]==1,
		"a valid child followed by an EV_REL child fails the probe: the first child's line was taken, then given back");
	device*reuse=publish(keys_driver,"/keys-reuse","lid-switch-test-reuse",&r);
	check(reuse&&!r&&input_of(reuse),"the first child's line is free again: another node takes it");

	/* debounce-interval = <0> is no debounce, not the poll interval. */
	device*fast=publish(keys_driver,"/keys-fast","lid-switch-test-fast",&r);
	input_dev*fast_in=input_of(fast);
	if(check(fast&&!r&&fast_in,"start a key without debounce")){
		uint64_t best=fastest_press(fast_in,13,KEY_A);
		if(best>=8U)log_error("the fastest of five presses took %llu ms",(unsigned long long)best);
		check(best<8U,"a key with debounce-interval 0 reports a press within one poll");
	}

	if(fast)(void)device_unregister(fast);
	if(reuse)(void)device_unregister(reuse);
	if(rollback)(void)device_unregister(rollback);
	if(high)(void)device_unregister(high);
	if(low_flag)(void)device_unregister(low_flag);
	if(bad)(void)device_unregister(bad);
	if(keys)(void)device_unregister(keys);
	if(closed)(void)device_unregister(closed);
	if(hall)(void)device_unregister(hall);
	log_info("lid switch self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(lid_switch,"lid-switch","lid switches through gpio-keys",run_tests,SELFTEST_DEFAULT);
