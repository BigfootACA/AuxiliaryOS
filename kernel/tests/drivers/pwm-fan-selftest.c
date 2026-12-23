/*
 *
 * Copyright (C) 2026 AuxiliaryOS Developers
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * pwm-fan with the vendor gpio5-pwm binding (docs/design/vendor-pwm-fan.md
 * section 4, revision 4): default level, required switch, ordered changes,
 * fail-closed values, error and reboot paths, tachometer health, readings,
 * and an unchanged pwm-fan node beside it.
 */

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
#include<kernel/connections/pwm.h>
#include<kernel/sensors/hwmon.h>
#include<kernel/sensors/thermal.h>
#include<kernel/power/regulator.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/sensors/hwmon/pwm-fan.h"

#define BLOB 8192
#define PERIOD 40000U
#define LINES 32
static unsigned passed,failed;
static uint8_t tree[BLOB] __attribute__((aligned(8)));
static fdt tree_handle=tree;

static bool check(bool ok,const char*name){
	if(ok){passed++;log_info("PASS: %s",name);}
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

/* One ordered log of PWM applies and GPIO writes. */
typedef struct event{char kind;unsigned id;uint64_t duty;bool on;}event;
static event events[512];
static volatile unsigned event_count;
static void record(char kind,unsigned id,uint64_t duty,bool on){
	if(event_count<ARRAY_SIZE(events))events[event_count++]=(event){kind,id,duty,on};
}
/* The index of the first event at or after <from> matching, or -1. */
static int find(unsigned from,char kind,unsigned id,bool on){
	for(unsigned i=from;i<event_count;i++)
		if(events[i].kind==kind&&events[i].id==id&&events[i].on==on)return (int)i;
	return -1;
}

/* GPIO lines: physical levels, writable, one injectable write error; all can interrupt. */
static volatile int level[LINES];
static volatile bool output[LINES];
static volatile int gpio_error;
static gpio_chip chip;
static irq_domain*domain;
static irq_chip irqchip={.name="pwm-fan-test-irq"};
static int line_get(gpio_chip*c,unsigned o){(void)c;return o<LINES?level[o]:-EINVAL;}
static int line_write(unsigned o,bool v,bool out){
	if(o>=LINES)return EINVAL;
	if(gpio_error){int r=gpio_error;gpio_error=0;return r;}
	level[o]=v;
	if(out)output[o]=true;
	record('G',o,0,v);
	return 0;
}
static int line_set(gpio_chip*c,unsigned o,bool v){(void)c;return line_write(o,v,false);}
static int line_output(gpio_chip*c,unsigned o,bool v){(void)c;return line_write(o,v,true);}
static int line_input(gpio_chip*c,unsigned o){(void)c;if(o<LINES)output[o]=false;return 0;}
static int line_direction(gpio_chip*c,unsigned o){
	(void)c;
	return o<LINES&&output[o]?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}
static volatile unsigned requests[LINES],frees[LINES];
/* A line another consumer holds: its request fails. */
static volatile int held_line=-1;
static int line_request(gpio_chip*c,unsigned o){
	(void)c;
	if((int)o==held_line)return EBUSY;
	if(o<LINES)requests[o]++;
	return 0;
}
static void line_free(gpio_chip*c,unsigned o){(void)c;if(o<LINES)frees[o]++;}
static const gpio_ops line_ops={.get=line_get,.set=line_set,.direction_input=line_input,
	.direction_output=line_output,.get_direction=line_direction,.request=line_request,.free=line_free};
static int irq_set(irq_data*d,irq_type t){(void)d;(void)t;return 0;}
static void irq_nop(irq_data*d){(void)d;}
static int irq_map(irq_domain*d,irq_data*data){(void)d;(void)data;return 0;}
static const irq_domain_ops domain_ops={.map=irq_map};
static int chip_probe(device*dev){
	irqchip.set_type=irq_set,irqchip.enable=irq_nop,irqchip.disable=irq_nop;
	if(!(domain=irq_domain_create("pwm-fan-test-irq",of_node_get_fdt(&dev->of),dev->of.node,LINES,
		&irqchip,&domain_ops,NULL,NULL,0)))return errno?:ENOMEM;
	chip=(gpio_chip){.dev=dev,.label=dev->id,.base=-1,.ngpio=LINES,.ops=&line_ops};
	int r=gpiochip_prepare(&chip);
	return r?r:gpiochip_publish(&chip);
}
static const driver chip_driver={.id="pwm-fan-test-gpio",.type=DRIVER_PINCTRL,.probe=chip_probe};

/* PWM channels: each applied state is kept and logged; one injectable apply error. */
static pwm_device pwms[5];
static pwm_state applied[5];
static volatile int pwm_error,pwm_disable_error;
static int pwm_apply(pwm_chip*c,pwm_device*p,const pwm_state*s){
	(void)c;
	if(pwm_error){int r=pwm_error;pwm_error=0;return r;}
	if(pwm_disable_error&&!s->enabled){int r=pwm_disable_error;pwm_disable_error=0;return r;}
	applied[p->hwpwm]=*s;
	record('P',p->hwpwm,s->duty_cycle_ns,s->enabled);
	return 0;
}
static const pwm_ops pwm_test_ops={.apply=pwm_apply};
static pwm_chip pwm_test_chip;
/* Like a provider that takes a zero period cell as "none given": the claim succeeds without a period. */
static pwm_device*pwm_xlate(pwm_chip*c,const uint32_t*args,unsigned count){
	if(count<2||args[0]>=c->npwm)return NULL;
	pwm_device*p=&c->pwms[args[0]];
	p->args=(pwm_state){.period_ns=args[1],.polarity_inversed=count>2&&(args[2]&PWM_POLARITY_INVERTED)};
	p->args_valid=args[1]!=0;
	return p;
}
static int pwm_probe(device*dev){
	pwm_test_chip=(pwm_chip){.name="pwm-fan-test-pwm",.dev=dev,.npwm=5,.pwms=pwms,.ops=&pwm_test_ops,.of_xlate=pwm_xlate};
	return pwmchip_add(&pwm_test_chip);
}
static const driver pwm_driver={.id="pwm-fan-test-pwm",.type=DRIVER_GENERIC,.probe=pwm_probe};

/* The fan supply: a fixed rail whose disable can be made to fail once. */
static struct{regulator_dev*rdev;device dev;regulator_desc desc;bool enabled;int disable_error;}rail;
static int rail_enable(regulator_dev*r){(void)r;rail.enabled=true;return 0;}
static int rail_disable(regulator_dev*r){
	(void)r;
	if(rail.disable_error){int e=rail.disable_error;rail.disable_error=0;return e;}
	rail.enabled=false;
	return 0;
}
static int rail_is_enabled(regulator_dev*r){(void)r;return rail.enabled;}
static const regulator_ops rail_ops={.enable=rail_enable,.disable=rail_disable,.is_enabled=rail_is_enabled};
static bool rail_register(void){
	of_node node={.fdt=&tree_handle,.node=fdt_path_offset(tree,"/fan-rail")};
	strlcpy(rail.dev.id,"pwm-fan-test-rail",sizeof(rail.dev.id));
	rail.desc=(regulator_desc){.name="pwm-fan-test-rail",.ops=&rail_ops,.n_voltages=1,.min_uV=5000000};
	regulator_config config={.dev=&rail.dev,.of_node=&node,.driver_data=&rail};
	return (rail.rdev=regulator_register(&rail.desc,&config))!=NULL;
}

/* A vendor fan node. en_flags 1 is active low; fg 0 means no tachometer; switch_phandle 0 means none. */
typedef struct vendor{
	const char*name;
	unsigned ch,pwm_flags,period,en,en_flags,fg,switch_phandle;
	int state,duty,period_ns;
	const uint32_t*levels;unsigned level_count;
}vendor;
static int vendor_fan(const vendor*v){
	int n=fdt_add_subnode(tree,0,v->name);
	const fdt32_t pwm[4]={cpu_to_fdt32(2),cpu_to_fdt32(v->ch),cpu_to_fdt32(v->period),cpu_to_fdt32(v->pwm_flags)};
	const fdt32_t enable[3]={cpu_to_fdt32(v->switch_phandle),cpu_to_fdt32(v->en),cpu_to_fdt32(v->en_flags)};
	const fdt32_t tach[3]={cpu_to_fdt32(1),cpu_to_fdt32(v->fg),cpu_to_fdt32(0x2004)};
	if(n<0||fdt_setprop_string(tree,n,"compatible","gpio5-pwm")||fdt_setprop(tree,n,"pwms",pwm,sizeof(pwm)))return EIO;
	if(v->state>=0&&fdt_setprop_u32(tree,n,"gpio5-pwm-state",(uint32_t)v->state))return EIO;
	if(v->duty>=0&&fdt_setprop_u32(tree,n,"gpio5-pwm-duty-ns",(uint32_t)v->duty))return EIO;
	if(v->period_ns>=0&&fdt_setprop_u32(tree,n,"gpio5-pwm-period-ns",(uint32_t)v->period_ns))return EIO;
	if(v->switch_phandle&&fdt_setprop(tree,n,"qcom,fan-en-gpio",enable,sizeof(enable)))return EIO;
	if(v->fg&&fdt_setprop(tree,n,"qcom,fan-fg-gpio",tach,sizeof(tach)))return EIO;
	for(unsigned i=0;i<v->level_count;i++)
		if(fdt_appendprop_u32(tree,n,"cooling-levels",v->levels[i]))return EIO;
	return 0;
}

static const uint32_t bad_levels[]={0,100,50};
static const uint32_t one_level[]={0};
static const uint32_t custom_levels[]={0,40,128,255};
static const uint32_t vendor_in_levels[]={0,64,128,255};
static const vendor fans[]={
	{"fan-a",3,0,PERIOD,5,0,6,1,0,10000,PERIOD,NULL,0},
	{"fan-b",2,0,PERIOD,7,0,8,1,1,10000,-1,NULL,0},
	{"fan-low",0,0,PERIOD,9,1,0,1,0,10000,-1,NULL,0},
	{"fan-inverted",1,PWM_POLARITY_INVERTED,PERIOD,10,0,0,1,0,10000,-1,NULL,0},
	{"bad-no-switch",0,0,PERIOD,11,0,0,0,0,10000,-1,NULL,0},
	{"bad-switch-ref",0,0,PERIOD,11,0,0,99,0,10000,-1,NULL,0},
	{"bad-period-zero",4,0,0,11,0,0,1,0,10000,-1,NULL,0},
	{"bad-period-mismatch",0,0,PERIOD,11,0,0,1,0,10000,50000,NULL,0},
	{"bad-duty-missing",0,0,PERIOD,11,0,0,1,0,-1,-1,NULL,0},
	{"bad-duty-zero",0,0,PERIOD,11,0,0,1,0,0,-1,NULL,0},
	{"bad-duty-full",0,0,PERIOD,11,0,0,1,0,(int)PERIOD,-1,NULL,0},
	{"bad-state",0,0,PERIOD,11,0,0,1,2,10000,-1,NULL,0},
	{"bad-levels",0,0,PERIOD,11,0,0,1,0,10000,-1,bad_levels,3},
	{"bad-levels-one",0,0,PERIOD,11,0,0,1,0,10000,-1,one_level,1},
	{"bad-period-malformed",0,0,PERIOD,11,0,0,1,0,10000,-1,NULL,0},
	{"bad-levels-no-vendor",0,0,PERIOD,11,0,0,1,0,10000,-1,custom_levels,4},
	{"bad-ppr",0,0,PERIOD,11,0,0,1,0,10000,-1,NULL,0},
	{"fan-levels",0,0,PERIOD,13,0,0,1,0,10000,-1,vendor_in_levels,4},
	{"fan-irq-no-fg",1,0,PERIOD,14,0,0,1,0,10000,-1,NULL,0},
	{"fan-switch-supply",3,0,PERIOD,16,0,0,1,0,10000,-1,NULL,0},
	{"fan-held-switch",0,0,PERIOD,17,0,0,1,0,10000,-1,NULL,0},
	{"fan-ch4",4,0,PERIOD,18,0,0,1,0,10000,-1,NULL,0},
	{"fan-shutdown",2,0,PERIOD,12,0,0,1,0,10000,-1,NULL,0},
};

static int build(void){
	int n;
	if(fdt_create_empty_tree(tree,BLOB))return EIO;
	n=fdt_add_subnode(tree,0,"gpio");
	if(n<0||fdt_setprop_u32(tree,n,"phandle",1)||fdt_setprop_u32(tree,n,"#gpio-cells",2)||
		fdt_setprop(tree,n,"gpio-controller",NULL,0)||fdt_setprop(tree,n,"interrupt-controller",NULL,0))return EIO;
	n=fdt_add_subnode(tree,0,"pwm");
	if(n<0||fdt_setprop_u32(tree,n,"phandle",2)||fdt_setprop_u32(tree,n,"#pwm-cells",3))return EIO;
	for(size_t i=0;i<ARRAY_SIZE(fans);i++)if(vendor_fan(&fans[i]))return EIO;
	/* Present but not one cell: malformed, not absent. */
	/* Two cells whose first is the right value: only the one-cell rule refuses them. */
	const fdt32_t period_two[2]={cpu_to_fdt32(PERIOD),0},ppr_two[2]={cpu_to_fdt32(2),0};
	if(fdt_setprop(tree,fdt_path_offset(tree,"/bad-period-malformed"),"gpio5-pwm-period-ns",period_two,sizeof(period_two)))return EIO;
	if(fdt_setprop_u32(tree,fdt_path_offset(tree,"/fan-shutdown"),"fan-shutdown-percent",50))return EIO;
	if(fdt_setprop(tree,fdt_path_offset(tree,"/bad-ppr"),"pulses-per-revolution",ppr_two,sizeof(ppr_two)))return EIO;
	/* An unrelated interrupt on a vendor node without a tachometer line. */
	n=fdt_path_offset(tree,"/fan-irq-no-fg");
	const fdt32_t irq[2]={cpu_to_fdt32(15),cpu_to_fdt32(2)};
	if(fdt_setprop_u32(tree,n,"interrupt-parent",1)||fdt_setprop(tree,fdt_path_offset(tree,"/fan-irq-no-fg"),"interrupts",irq,sizeof(irq)))
		return EIO;
	n=fdt_add_subnode(tree,0,"linux-fan");
	const fdt32_t pwm[4]={cpu_to_fdt32(2),cpu_to_fdt32(1),cpu_to_fdt32(PERIOD),0};
	if(n<0||fdt_setprop_string(tree,n,"compatible","pwm-fan")||fdt_setprop(tree,n,"pwms",pwm,sizeof(pwm)))return EIO;
	n=fdt_add_subnode(tree,0,"fan-rail");
	if(n<0||fdt_setprop_string(tree,n,"regulator-name","fan-rail")||fdt_setprop_u32(tree,n,"phandle",40))return EIO;
	if(fdt_setprop_u32(tree,fdt_path_offset(tree,"/fan-switch-supply"),"fan-supply",40))return EIO;
	n=fdt_add_subnode(tree,0,"linux-fan-supply");
	if(n<0||fdt_setprop_string(tree,n,"compatible","pwm-fan")||fdt_setprop(tree,n,"pwms",pwm,sizeof(pwm))||
		fdt_setprop_u32(tree,fdt_path_offset(tree,"/linux-fan-supply"),"fan-supply",40))return EIO;
	n=fdt_add_subnode(tree,0,"linux-fan-shutdown");
	if(n<0||fdt_setprop_string(tree,n,"compatible","pwm-fan")||fdt_setprop(tree,n,"pwms",pwm,sizeof(pwm))||
		fdt_setprop_u32(tree,fdt_path_offset(tree,"/linux-fan-shutdown"),"fan-shutdown-percent",50))return EIO;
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
static void destroy(device*dev){if(dev){(void)driver_call_remove(dev);(void)device_unregister(dev);}}

static bool duty_near(unsigned ch,uint64_t ns){
	return applied[ch].enabled&&applied[ch].period_ns==PERIOD&&
		applied[ch].duty_cycle_ns+100>=ns&&applied[ch].duty_cycle_ns<=ns+100;
}
static bool pwm_off(unsigned ch){return !applied[ch].enabled||!applied[ch].duty_cycle_ns;}
static int set_state(device*dev,unsigned state){
	thermal_cooling_device*c=pwm_fan_cooling(dev);
	return c?thermal_cooling_set_cur_state(c,state):ENODEV;
}
static unsigned cur_state(device*dev){
	unsigned s=99;
	thermal_cooling_device*c=pwm_fan_cooling(dev);
	if(c)(void)thermal_cooling_get_cur_state(c,&s);
	return s;
}
/* The fan's hwmon channel of a type: its value, or the read error; ENOENT without one. */
static int reading(const char*name,hwmon_sensor_type type,int64_t*value){
	hwmon_device*h=hwmon_device_get(name);
	hwmon_channel_info info;
	int r=ENOENT;
	if(!h)return ENODEV;
	for(unsigned i=0;i<h->channel_count;i++)
		if(!hwmon_channel_get_info(h,i,&info)&&info.type==type){
			r=info.number==1?hwmon_read(h,i,value):EINVAL;
			break;
		}
	hwmon_device_put(h);
	return r;
}
static unsigned pulses(unsigned line,unsigned count){
	unsigned handled=0;
	for(unsigned i=0;i<count;i++)handled+=domain&&irq_dispatch_domain(domain,line,0);
	return handled;
}

static void default_and_order_tests(const driver*fan_driver){
	int64_t value=-1;
	unsigned max=0,mark;
	level[5]=1,level[7]=1;
	/* 1. gpio5-pwm-state 0 and 1 both start at the vendor level, powered after the duty is set. */
	mark=event_count;
	device*fan=create(fan_driver,"/fan-a","fan-a");
	int r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&pwm_fan_cooling(fan),"a gpio5-pwm fan with a switch probes");
	check(duty_near(3,10039)&&level[5]==1&&cur_state(fan)==1,"gpio5-pwm-state 0 still starts at the vendor level");
	int duty=find(mark,'P',3,true),on=find(mark,'G',5,true);
	check(duty>=0&&on>duty,"probe programs the duty before it powers the fan");
	thermal_cooling_device*cooling=pwm_fan_cooling(fan);
	check(cooling&&!thermal_cooling_get_max_state(cooling,&max)&&max==2,"levels are off, the vendor duty and full");
	check(!reading("fan-a",HWMON_SENSOR_PWM,&value)&&value==64,"pwm1_input reads the applied value");

	/* 2. Changes: above 0 only the duty moves; to 0 the switch goes first; from 0 the duty goes first. */
	mark=event_count;
	check(!set_state(fan,2)&&duty_near(3,PERIOD)&&level[5]==1&&find(mark,'G',5,false)<0,
		"between levels above 0 only the duty changes");
	mark=event_count;
	check(!set_state(fan,0)&&pwm_off(3)&&level[5]==0,"state 0 powers the fan down");
	int cut=find(mark,'G',5,false),stop=find(mark,'P',3,false);
	check(cut>=0&&stop>cut,"falling to 0 cuts the switch before disabling the PWM");
	mark=event_count;
	check(!set_state(fan,1)&&duty_near(3,10039)&&level[5]==1,"state 1 runs the vendor duty, powered");
	duty=find(mark,'P',3,true),on=find(mark,'G',5,true);
	check(duty>=0&&on>duty,"rising from 0 programs the duty before powering the fan");

	/* 3. Errors on a change leave the fan unpowered, the PWM off and level 0. */
	pwm_error=EIO;
	r=set_state(fan,2);
	check(r&&level[5]==0&&pwm_off(3)&&cur_state(fan)==0,"a PWM error on a change leaves the fan off");
	gpio_error=EIO;
	r=set_state(fan,1);
	check(r&&level[5]==0&&pwm_off(3)&&cur_state(fan)==0,"a switch error on a change leaves the fan off");
	check(!set_state(fan,1)&&level[5]==1,"run at the vendor level");
	gpio_error=EIO;
	r=set_state(fan,0);
	check(r==EIO&&level[5]==1&&duty_near(3,10039)&&cur_state(fan)==1,
		"a switch that will not cut reports the error and keeps the PWM driving the running fan");
	check(!set_state(fan,0)&&level[5]==0&&pwm_off(3),"the next try powers the fan down");
	check(!set_state(fan,1)&&level[5]==1,"run again");
	pwm_error=EIO;
	r=set_state(fan,0);
	check(r==EIO&&level[5]==0&&cur_state(fan)==0,"a PWM error after the cut reports the error, the fan unpowered");
	check(!set_state(fan,1)&&level[5]==1&&duty_near(3,10039),"the fan powers up again after that error");

	/* 4. Reboot powers the fan down, even with its lock held elsewhere. */
	check(!set_state(fan,1)&&level[5]==1,"the fan runs again");
	pwm_fan_test_reboot(fan);
	check(level[5]==0&&pwm_off(3),"the reboot notifier powers the fan down");
	destroy(fan);
	fan=create(fan_driver,"/fan-a","fan-a");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&level[5]==1&&!pwm_fan_test_hold_lock(fan,true),"probe again and hold its lock");
	pwm_fan_test_reboot(fan);
	check(level[5]==0,"the reboot notifier cuts the switch without the lock");
	(void)pwm_fan_test_hold_lock(fan,false);
	check(set_state(fan,2)==ECANCELED&&level[5]==0,"after the reboot notifier nothing powers the fan again");

	/* 5. Remove leaves it off and takes the readings away. */
	destroy(fan);
	fan=create(fan_driver,"/fan-a","fan-a");
	r=fan?driver_call_probe(fan):ENOMEM;
	hwmon_device*held=hwmon_device_get("fan-a");
	r=fan&&held?driver_call_remove(fan):ENOMEM;
	check(r==EBUSY&&!reading("fan-a",HWMON_SENSOR_PWM,&value),"remove with the readings in use fails and frees nothing");
	if(held)hwmon_device_put(held);
	gpio_error=EIO;
	r=fan?driver_call_remove(fan):ENOMEM;
	check(r==EIO&&level[5]==1,"a remove that cannot cut the switch fails");
	r=fan?driver_call_remove(fan):ENOMEM;
	check(!r&&level[5]==0&&pwm_off(3),"remove leaves the fan off");
	check(reading("fan-a",HWMON_SENSOR_PWM,&value)==ENODEV,"remove unregisters the readings");
	if(fan)(void)device_unregister(fan);

	fan=create(fan_driver,"/fan-shutdown","fan-shutdown");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&level[12]==1&&!pwm_fan_test_hold_lock(fan,true),"a fan with fan-shutdown-percent runs; hold its lock");
	pwm_fan_test_reboot(fan);
	check(level[12]==0,"reboot cuts its switch too, lock held or not");
	(void)pwm_fan_test_hold_lock(fan,false);
	destroy(fan);
	fan=create(fan_driver,"/fan-shutdown","fan-shutdown");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&level[12]==1,"probe the fan with fan-shutdown-percent again");
	pwm_fan_test_reboot(fan);
	check(level[12]==0&&pwm_off(2),"with its lock free, reboot leaves a switched fan off, not at its shutdown level");
	destroy(fan);

	fan=create(fan_driver,"/fan-levels","fan-levels");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&cur_state(fan)==1&&duty_near(0,10039)&&level[13]==1,
		"with cooling-levels the fan starts at the level equal to the vendor duty");
	check(requests[13]>0,"the switch line is claimed");
	unsigned freed=frees[13];
	destroy(fan);
	check(frees[13]>freed,"remove releases the switch line");

	fan=create(fan_driver,"/fan-irq-no-fg","fan-irq-no-fg");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&reading("fan-irq-no-fg",HWMON_SENSOR_FAN,&value)==ENOENT,
		"a vendor fan without a tachometer line ignores an unrelated interrupt");
	destroy(fan);

	fan=create(fan_driver,"/fan-b","fan-b");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&duty_near(2,10039)&&level[7]==1,"gpio5-pwm-state 1 starts at the vendor level");
	destroy(fan);
}

static void polarity_tests(const driver*fan_driver){
	device*fan=create(fan_driver,"/fan-low","fan-low");
	int r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&output[9]&&level[9]==0,"an active-low switch is driven low to power the fan");
	check(!set_state(fan,0)&&level[9]==1,"and high to cut it");
	destroy(fan);
	fan=create(fan_driver,"/fan-inverted","fan-inverted");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&applied[1].polarity_inversed&&duty_near(1,10039),"the pwms inverted flag reaches the applied state");
	destroy(fan);
}

static void validation_tests(const driver*fan_driver){
	static const char*const bad[]={"bad-no-switch","bad-switch-ref","bad-period-zero","bad-period-mismatch",
		"bad-duty-missing","bad-duty-zero","bad-duty-full","bad-state","bad-levels","bad-levels-one",
		"bad-period-malformed","bad-levels-no-vendor","bad-ppr"};
	for(size_t i=0;i<ARRAY_SIZE(bad);i++){
		char path[40],name[64];
		snprintf(path,sizeof(path),"/%s",bad[i]);
		level[11]=0;
		device*fan=create(fan_driver,path,bad[i]);
		int r=fan?driver_call_probe(fan):ENOMEM;
		snprintf(name,sizeof(name),"%s fails the probe with the fan off",bad[i]);
		check(r&&level[11]==0&&pwm_off(0),name);
		if(fan)(void)device_unregister(fan);
	}
	/* The zero-period probe ran on channel 4, never applied before: it must have released it. */
	device*fan=create(fan_driver,"/fan-ch4","fan-ch4");
	int r=fan?driver_call_probe(fan):ENOMEM;
	check(!r,"a probe that failed on a zero period left its PWM free");
	destroy(fan);
	/* A switch line another consumer holds is never driven. */
	level[17]=1,held_line=17;
	unsigned mark=event_count;
	fan=create(fan_driver,"/fan-held-switch","fan-held-switch");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(r&&level[17]==1&&find(mark,'G',17,false)<0&&find(mark,'G',17,true)<0,
		"a switch line held elsewhere fails the probe and is never written");
	held_line=-1;
	if(fan)(void)device_unregister(fan);
}

static void tachometer_tests(const driver*fan_driver){
	int64_t value=-1;
	device*fan=create(fan_driver,"/fan-a","fan-a");
	int r=fan?driver_call_probe(fan):ENOMEM;
	check(!r,"probe the fan with a tachometer");
	/* 100 falling edges in one window at two per revolution are 3000 RPM. */
	task_msleep(1100);
	check(pulses(6,100)==100,"the tachometer line interrupts");
	task_msleep(1100);
	check(!reading("fan-a",HWMON_SENSOR_FAN,&value)&&value>=1500&&value<=3100,"fan1_input reports the RPM");
	task_msleep(3300);
	check(reading("fan-a",HWMON_SENSOR_FAN,&value)==EIO,"three empty windows while running read as a stall");
	pulses(6,100);
	task_msleep(1100);
	check(!reading("fan-a",HWMON_SENSOR_FAN,&value)&&value>0,"pulses clear the stall");
	check(!set_state(fan,0)&&!reading("fan-a",HWMON_SENSOR_FAN,&value)&&value==0,"a stopped fan reads 0 RPM");
	check(!set_state(fan,1),"run again");
	pulses(6,4500);
	task_msleep(1100);
	check(reading("fan-a",HWMON_SENSOR_FAN,&value)==EIO,"a storm of edges disables the tachometer");
	check(!set_state(fan,0)&&!reading("fan-a",HWMON_SENSOR_FAN,&value)&&value==0,"a stopped fan reads 0 RPM even after a storm");
	check(requests[6]>0,"the tachometer line is claimed");
	/* Remove and probe the same device again: the tachometer starts afresh. */
	r=fan?driver_call_remove(fan):ENOMEM;
	r=r?r:driver_call_probe(fan);
	check(!r,"remove and probe the same fan again");
	task_msleep(1100);
	pulses(6,100);
	task_msleep(1100);
	check(!reading("fan-a",HWMON_SENSOR_FAN,&value)&&value>0,"the tachometer works after a reprobe");
	destroy(fan);
	fan=create(fan_driver,"/fan-low","fan-low");
	r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&reading("fan-low",HWMON_SENSOR_FAN,&value)==ENOENT&&!reading("fan-low",HWMON_SENSOR_PWM,&value),
		"without a tachometer there is no fan1_input, only pwm1_input");
	destroy(fan);
}

static int dummy_read(hwmon_device*h,unsigned channel,int64_t*value){(void)h;(void)channel;*value=0;return 0;}
static const hwmon_ops dummy_ops={.read=dummy_read};
static const hwmon_channel_info dummy_channel={.type=HWMON_SENSOR_FAN,.number=1,.label="fan"};

static void linux_tests(const driver*fan_driver){
	int64_t value=-1;
	/* A probe failing after the fan runs (its hwmon name taken), unable to stop it: unwind pending. */
	static device dummy_dev;
	static hwmon_device dummy;
	strlcpy(dummy_dev.id,"pwm-fan-test-dummy",sizeof(dummy_dev.id));
	dummy=(hwmon_device){.name="linux-fan-unwind",.dev=&dummy_dev,.ops=&dummy_ops,.channel_info=&dummy_channel,.channel_count=1};
	if(check(!hwmon_device_register(&dummy),"take the fan's hwmon name")){
		device*held=create(fan_driver,"/linux-fan","linux-fan-unwind");
		pwm_disable_error=EIO;
		int u=held?driver_call_probe(held):ENOMEM;
		check(u&&held&&held->remove_pending&&duty_near(1,PERIOD),
			"a failed probe that cannot stop the fan leaves its unwind pending, the fan still driven");
		pwm_disable_error=0;
		(void)hwmon_device_unregister(&dummy);
		u=held?driver_call_remove(held):ENOMEM;
		check(!u&&held&&!held->remove_pending&&pwm_off(1),"the next remove finishes the unwind and stops the fan");
		if(held)(void)device_unregister(held);
	}
	device*fan=create(fan_driver,"/linux-fan","linux-fan");
	int r=fan?driver_call_probe(fan):ENOMEM;
	check(!r&&duty_near(1,PERIOD),"a pwm-fan node still starts at its top level");
	check(!reading("linux-fan",HWMON_SENSOR_PWM,&value)&&value==255,"a pwm-fan node gains pwm1_input");
	destroy(fan);
	fan=create(fan_driver,"/linux-fan","linux-fan");
	r=fan?driver_call_probe(fan):ENOMEM;
	pwm_error=EIO;
	r=r?r:driver_call_remove(fan);
	check(r==EIO&&duty_near(1,PERIOD),"a switchless fan whose PWM will not stop fails its remove");
	r=driver_call_remove(fan);
	check(!r&&pwm_off(1),"and the retry stops it");
	(void)device_unregister(fan);
	if(check(rail_register(),"register the fan supply")){
		fan=create(fan_driver,"/linux-fan-supply","linux-fan-supply");
		r=fan?driver_call_probe(fan):ENOMEM;
		check(!r&&rail.enabled&&duty_near(1,PERIOD),"a fan with a supply runs powered");
		rail.disable_error=EIO;
		r=set_state(fan,0);
		check(r==EIO&&rail.enabled&&duty_near(1,PERIOD),"a supply that will not cut keeps the PWM driving the fan");
		check(!set_state(fan,0)&&!rail.enabled&&pwm_off(1),"the next try cuts the supply, then the PWM");
		destroy(fan);
		/* A switch cut, then a supply that will not cut: the fan is unpowered, and must power up again. */
		fan=create(fan_driver,"/fan-switch-supply","fan-switch-supply");
		r=fan?driver_call_probe(fan):ENOMEM;
		check(!r&&level[16]==1&&rail.enabled,"a vendor fan with a switch and a supply runs");
		rail.disable_error=EIO;
		r=set_state(fan,0);
		check(r==EIO&&level[16]==0&&cur_state(fan)==0,"its supply will not cut, but the switch did: reported, level 0");
		check(!set_state(fan,1)&&level[16]==1&&duty_near(3,10039),"the next rise powers the switch again");
		destroy(fan);
		/* A probe failing after that fan runs, its supply refusing to cut: unwind pending, switch off. */
		dummy=(hwmon_device){.name="fan-supply-unwind",.dev=&dummy_dev,.ops=&dummy_ops,.channel_info=&dummy_channel,.channel_count=1};
		if(check(!hwmon_device_register(&dummy),"take the supplied fan's hwmon name")){
			fan=create(fan_driver,"/fan-switch-supply","fan-supply-unwind");
			rail.disable_error=EIO;
			r=fan?driver_call_probe(fan):ENOMEM;
			check(r&&fan&&fan->remove_pending&&level[16]==0&&rail.enabled,
				"a failed probe whose supply will not cut leaves its unwind pending, the switch off");
			rail.disable_error=0;
			(void)hwmon_device_unregister(&dummy);
			r=fan?driver_call_remove(fan):ENOMEM;
			check(!r&&fan&&!fan->remove_pending&&!rail.enabled&&pwm_off(3),"the next remove releases the supply");
			if(fan)(void)device_unregister(fan);
		}
		check(!regulator_unregister(rail.rdev),"release the fan supply");
	}
	fan=create(fan_driver,"/linux-fan-shutdown","linux-fan-shutdown");
	r=fan?driver_call_probe(fan):ENOMEM;
	pwm_error=EIO;
	pwm_fan_test_reboot(fan);
	pwm_error=0;
	check(!r&&pwm_off(1),"a failed fan-shutdown-percent at reboot falls back to off");
	destroy(fan);
}

static int run_tests(void){
	passed=failed=0;
	if(!check(!build(),"build the fixture"))return EIO;
	const driver*fan_driver=driver_find_by_id("pwm-fan");
	device*gpio=create(&chip_driver,"/gpio","pwm-fan-test-gpio");
	device*pwm=create(&pwm_driver,"/pwm","pwm-fan-test-pwm");
	if(!check(fan_driver&&gpio&&!driver_call_probe(gpio)&&pwm&&!driver_call_probe(pwm),"publish the fake GPIO and PWM"))
		return EIO;
	default_and_order_tests(fan_driver);
	polarity_tests(fan_driver);
	validation_tests(fan_driver);
	tachometer_tests(fan_driver);
	linux_tests(fan_driver);
	log_info("pwm fan self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pwm_fan,"pwm-fan","pwm-fan with the vendor gpio5-pwm binding",run_tests,SELFTEST_DEFAULT);
