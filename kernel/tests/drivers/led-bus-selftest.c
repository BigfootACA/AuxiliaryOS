/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The LED class's set state, its failure rules and its bus object. */
#define TAG "led-bus-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/interaction/led.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

#define WAIT_FOR(cond,ms) ({ \
	bool _ok=false; \
	for(unsigned _i=0;_i<=(ms)/5U;_i++){ \
		if(cond){_ok=true;break;} \
		task_msleep(5); \
	} \
	_ok; \
})

/*
 * A recording LED. A write of a value listed in fail_for fails, from any
 * task or only from fail_task, after leaving partial on the output: the
 * setter wrote part of the value. hw is the output.
 */
typedef struct fx_led{
	led_device led;
	device dev;
	char name[80];
	unsigned hw,sets,failures,clears,patterns,gets;
	int fail_for[256];
	task*fail_task;
	unsigned partial;
	int clear_error,pattern_error;
	led_pattern pairs[16];
	unsigned pair_count;
	int repeat;
	bool pairs_ok;
	bool hold_pattern;
	completion held,release;
}fx_led;

#define FX_PATTERN_OUTPUT 0x1000U

static unsigned fx_load(const unsigned*value){
	return __atomic_load_n(value,__ATOMIC_ACQUIRE);
}

static int fx_set(led_device*led,unsigned value){
	fx_led*f=led->private;
	int r=value<ARRAY_SIZE(f->fail_for)?f->fail_for[value]:0;
	if(r&&f->fail_task&&f->fail_task!=task_current())r=0;
	if(r){
		__atomic_store_n(&f->hw,f->partial,__ATOMIC_RELEASE);
		__atomic_add_fetch(&f->failures,1,__ATOMIC_ACQ_REL);
	}else __atomic_store_n(&f->hw,value,__ATOMIC_RELEASE);
	__atomic_add_fetch(&f->sets,1,__ATOMIC_ACQ_REL);
	return r;
}

static int fx_get(led_device*led,unsigned*value){
	fx_led*f=led->private;
	__atomic_add_fetch(&f->gets,1,__ATOMIC_ACQ_REL);
	*value=fx_load(&f->hw);
	return 0;
}

static int fx_clear(led_device*led){
	fx_led*f=led->private;
	__atomic_add_fetch(&f->clears,1,__ATOMIC_ACQ_REL);
	if(f->clear_error){
		__atomic_store_n(&f->hw,f->partial,__ATOMIC_RELEASE);
		return f->clear_error;
	}
	__atomic_store_n(&f->hw,0,__ATOMIC_RELEASE);
	return 0;
}

/* Pairs, as the real drivers take them: {b, t} then {b, 0} per step. */
static int fx_pattern(led_device*led,const led_pattern*pattern,unsigned count,int repeat){
	fx_led*f=led->private;
	bool ok=count>=4&&!(count&1)&&count<=ARRAY_SIZE(f->pairs);
	for(unsigned i=0;ok&&i<count;i+=2)
		ok=pattern[i].delta_t&&pattern[i+1].brightness==pattern[i].brightness&&!pattern[i+1].delta_t;
	__atomic_add_fetch(&f->patterns,1,__ATOMIC_ACQ_REL);
	f->pairs_ok=ok;
	f->pair_count=MIN(count,ARRAY_SIZE(f->pairs));
	memcpy(f->pairs,pattern,f->pair_count*sizeof(*pattern));
	f->repeat=repeat;
	if(f->hold_pattern){
		complete(&f->held);
		(void)wait_for_completion_timeout(&f->release,5000);
	}
	if(!ok)return EINVAL;
	if(f->pattern_error){
		__atomic_store_n(&f->hw,f->partial,__ATOMIC_RELEASE);
		return f->pattern_error;
	}
	__atomic_store_n(&f->hw,FX_PATTERN_OUTPUT,__ATOMIC_RELEASE);
	return 0;
}

/* 4 steps, intervals 1 to 511 ms, uniform, pauses up to 255 intervals. */
static int fx_limits(led_device*led,led_pattern_limits*limits){
	(void)led;
	*limits=(led_pattern_limits){.max_steps=4,.min_interval_ms=1,.max_interval_ms=511,
		.uniform_intervals=true,.max_pause_intervals=255};
	return 0;
}

static int fx_flash_ok(led_device*led,unsigned value){
	(void)led;(void)value;
	return 0;
}

static int fx_strobe(led_device*led,bool enable){
	(void)led;(void)enable;
	return 0;
}

static const led_ops fx_ops={.set_brightness=fx_set,.get_brightness=fx_get,
	.pattern_set=fx_pattern,.pattern_clear=fx_clear,.pattern_limits=fx_limits};
static const led_ops fx_ops_unlimited={.set_brightness=fx_set,.get_brightness=fx_get,
	.pattern_set=fx_pattern,.pattern_clear=fx_clear};
static const led_flash_ops fx_flash_ops={.set_flash_brightness=fx_flash_ok,
	.set_flash_timeout=fx_flash_ok,.set_strobe=fx_strobe};

/* The fault injection hooks, each aimed at one LED. */
static struct{
	led_device*start_led;
	int start_error;
	unsigned start_fails;
	led_device*stop_led;
	int stop_action;
	unsigned stop_hits;
	led_device*recovery_led;
	bool recovery_hold;
	completion recovery_entered,recovery_release;
	led_device*send_led;
	completion send_entered,send_release;
}hk;

enum{FX_STOP_NONE,FX_STOP_STROBE,FX_STOP_TEARDOWN};

static int hk_worker_start(led_device*led){
	if(led!=hk.start_led||!hk.start_fails)return 0;
	hk.start_fails--;
	return hk.start_error;
}

static void hk_after_stop(led_device*led){
	if(led!=hk.stop_led)return;
	hk.stop_hits++;
	if(hk.stop_action==FX_STOP_STROBE)(void)led_flash_strobe_set(led,true);
	else if(hk.stop_action==FX_STOP_TEARDOWN)__atomic_store_n(&led->teardown,true,__ATOMIC_RELEASE);
}

static void hk_recovery_begin(led_device*led){
	if(led!=hk.recovery_led)return;
	complete(&hk.recovery_entered);
	if(hk.recovery_hold)(void)wait_for_completion_timeout(&hk.recovery_release,5000);
}

static void hk_changed_send(led_device*led){
	if(led!=hk.send_led)return;
	complete(&hk.send_entered);
	(void)wait_for_completion_timeout(&hk.send_release,5000);
}

static led_test_hooks fx_hooks={.worker_start=hk_worker_start,.after_stop=hk_after_stop,
	.recovery_begin=hk_recovery_begin,.changed_send=hk_changed_send};

static void hk_reset(void){
	hk.start_led=hk.stop_led=hk.recovery_led=hk.send_led=NULL;
	hk.start_fails=hk.stop_hits=0;
	hk.stop_action=FX_STOP_NONE;
	hk.recovery_hold=false;
	completion_reinit(&hk.recovery_entered);
	completion_reinit(&hk.recovery_release);
	completion_reinit(&hk.send_entered);
	completion_reinit(&hk.send_release);
}

static void hk_fail_starts(fx_led*f,unsigned count,int error){
	hk.start_led=&f->led;
	hk.start_error=error;
	hk.start_fails=count;
}

/* One parent with LED children: properties on one, none on another. */
static uint64_t fx_dt[512];
static fdt fx_tree;

static int fx_dt_build(void){
	int parent,node;
	fx_tree=fx_dt;
	if(fdt_create_empty_tree(fx_tree,sizeof(fx_dt))||(parent=fdt_add_subnode(fx_tree,0,"leds"))<0)return EINVAL;
	if((node=fdt_add_subnode(fx_tree,parent,"led-a"))<0||fdt_setprop_u32(fx_tree,node,"color",1)||
		fdt_setprop_string(fx_tree,node,"function","status")||
		fdt_setprop_string(fx_tree,node,"label","fixture-red"))return EINVAL;
	if(fdt_add_subnode(fx_tree,fdt_path_offset(fx_tree,"/leds"),"led-b")<0)return EINVAL;
	if((node=fdt_add_subnode(fx_tree,fdt_path_offset(fx_tree,"/leds"),"led-c"))<0||
		fdt_setprop_u32(fx_tree,node,"color",3))return EINVAL;
	return 0;
}

static void fx_node(fx_led*f,const char*path){
	f->led.node=(of_node){.fdt=&fx_tree,.node=fdt_path_offset(fx_tree,path)};
}

static void fx_prepare(fx_led*f,const char*name,const led_ops*ops,const led_flash_ops*flash){
	strlcpy(f->name,name,sizeof(f->name));
	strlcpy(f->dev.id,name,sizeof(f->dev.id));
	f->led=(led_device){.name=f->name,.dev=&f->dev,.ops=ops,.private=f,.max_brightness=255,
		.delay_on_ms=10,.delay_off_ms=10};
	if(flash){
		f->led.flash_ops=flash;
		f->led.flash_brightness_max_ua=1000;
		f->led.flash_timeout_max_us=1000;
	}
	completion_init(&f->held,"led-bus-held");
	completion_init(&f->release,"led-bus-release");
}

static fx_led*fx_new(const char*name,const led_ops*ops,const led_flash_ops*flash,const char*node){
	fx_led*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	fx_prepare(f,name,ops,flash);
	if(node)fx_node(f,node);
	if(led_device_register(&f->led)){
		free(f);
		return NULL;
	}
	return f;
}

static void fx_free(fx_led*f){
	if(!f)return;
	memzero(f->fail_for,sizeof(f->fail_for));
	f->clear_error=f->pattern_error=0;
	f->hold_pattern=false;
	if(f->led.registered)(void)led_device_unregister(&f->led);
	free(f);
}

static void fx_clean(fx_led*f){
	memzero(f->fail_for,sizeof(f->fail_for));
	f->fail_task=NULL;
	f->clear_error=f->pattern_error=0;
	f->partial=7;
}

static uint64_t fx_seq(fx_led*f){
	return __atomic_load_n(&f->led.sequence,__ATOMIC_ACQUIRE);
}

static bool fx_steps(fx_led*f,unsigned count,unsigned ms){
	unsigned start=fx_load(&f->sets);
	return WAIT_FOR(fx_load(&f->sets)>=start+count,ms);
}

static unsigned fx_blink_step(fx_led*f){
	return __atomic_load_n(&f->led.blink_step,__ATOMIC_ACQUIRE);
}

/* The LED in trigger none at brightness, every injected failure gone. */
static bool fx_reset(fx_led*f,unsigned brightness){
	fx_clean(f);
	hk_reset();
	return !led_set_trigger(&f->led,LED_TRIGGER_NONE)&&!led_set_brightness_manual(&f->led,brightness)&&
		!f->led.fault&&fx_load(&f->hw)==brightness;
}

/* Faulted from none: the write, its reapply and the forced off all fail. */
static bool fx_fault(fx_led*f){
	int r;
	if(!fx_reset(f,40))return false;
	f->fail_for[77]=f->fail_for[40]=f->fail_for[0]=EIO;
	r=led_set_brightness_manual(&f->led,77);
	fx_clean(f);
	return r==EIO&&f->led.fault;
}

static const led_pattern fx_two[]={{200,20},{200,0},{10,30},{10,0}};
static const led_pattern fx_four[]={{0,5},{0,0},{100,20},{100,0},{200,20},{200,0},{255,40},{255,0}};

typedef struct fx_thread_arg{
	fx_led*f;
	unsigned value,count;
	int result;
	bool done;
}fx_thread_arg;

static int fx_thread_pattern(void*data){
	fx_thread_arg*arg=data;
	arg->result=led_set_pattern(&arg->f->led,fx_two,ARRAY_SIZE(fx_two),-1);
	__atomic_store_n(&arg->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int fx_thread_unregister(void*data){
	fx_thread_arg*arg=data;
	arg->result=led_device_unregister(&arg->f->led);
	__atomic_store_n(&arg->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int fx_thread_writes(void*data){
	fx_thread_arg*arg=data;
	arg->result=0;
	for(unsigned i=0;i<arg->count;i++){
		int r=led_set_brightness_manual(&arg->f->led,arg->value);
		if(r&&!arg->result)arg->result=r;
	}
	__atomic_store_n(&arg->done,true,__ATOMIC_RELEASE);
	return 0;
}

static task*fx_spawn(runnable_t*fn,fx_thread_arg*arg){
	task*t=task_create_kernel_ex("led-bus-test",fn,arg,TASK_PRIORITY_DEFAULT,false);
	if(t&&task_start(t)){
		task_free(t);
		t=NULL;
	}
	return t;
}

static void fx_join(task*t){
	if(t)(void)task_join(t,NULL);
}

static bool fx_reregister(fx_led*f){
	fx_clean(f);
	return !f->led.registered&&!led_device_register(&f->led);
}

static fx_led*fa,*fb,*fc,*fd,*fe;

/* Brightness, triggers, blink and patterns that succeed. */
static void test_core_ops(void){
	static const led_trigger blinking[]={LED_TRIGGER_TIMER,LED_TRIGGER_HEARTBEAT,LED_TRIGGER_PATTERN};
	static const char*const manual_stops[]={
		"a manual brightness stops timer, trigger none, the value held",
		"a manual brightness stops heartbeat, trigger none, the value held",
		"a manual brightness clears a pattern, trigger none, the value held",
	};
	static const char*const kernel_stops[]={
		"a kernel brightness stops timer, trigger none, the value held",
		"a kernel brightness stops heartbeat, trigger none, the value held",
		"a kernel brightness clears a pattern, trigger none, the value held",
	};
	uint64_t s0,generation;
	unsigned on,off,count;
	check(fx_reset(fa,100)&&fa->led.brightness==100&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE,
		"a manual brightness sets the output and the set state");
	s0=fx_seq(fa);
	check(!led_set_brightness_manual(&fa->led,120)&&fx_seq(fa)==s0+1,"a manual brightness sends one snapshot");
	check(led_set_brightness_manual(&fa->led,256)==EINVAL&&fx_seq(fa)==s0+1&&fa->led.brightness==120,
		"a brightness over the maximum is refused, nothing sent");
	for(unsigned kernel=0;kernel<2;kernel++)for(unsigned i=0;i<ARRAY_SIZE(blinking);i++){
		led_trigger t=blinking[i];
		unsigned value=40+i+kernel*10,clears=fx_load(&fa->clears);
		int r=t==LED_TRIGGER_PATTERN?led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1):
			led_set_trigger(&fa->led,t);
		check(!r&&led_get_trigger(&fa->led)==t,"enter a blinking or pattern trigger");
		if(t!=LED_TRIGGER_PATTERN)check(fx_steps(fa,2,1000),"the trigger's worker drives the output");
		s0=fx_seq(fa);
		r=kernel?led_set_brightness(&fa->led,value):led_set_brightness_manual(&fa->led,value);
		count=fx_load(&fa->sets);
		task_msleep(t==LED_TRIGGER_HEARTBEAT?900:80);
		check(!r&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&fa->led.brightness==value&&
			fx_load(&fa->hw)==value&&fx_load(&fa->sets)==count&&fx_seq(fa)==s0+1&&
			(t!=LED_TRIGGER_PATTERN||fx_load(&fa->clears)==clears+1),
			kernel?kernel_stops[i]:manual_stops[i]);
	}
	check(fx_reset(fa,30),"back to none");
	s0=fx_seq(fa);
	count=fx_load(&fa->sets);
	check(!led_set_trigger(&fa->led,LED_TRIGGER_DEFAULT_ON)&&fx_seq(fa)==s0+1&&fa->led.brightness==255&&
		fx_load(&fa->hw)==255&&fx_load(&fa->sets)==count+1,"default-on sends one snapshot, not two");
	check(fx_reset(fa,33),"back to none");
	check(!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	s0=fx_seq(fa);
	check(fx_steps(fa,4,1000)&&fx_seq(fa)==s0&&fa->led.brightness==33,
		"blink steps send nothing and leave the set brightness");
	check(led_set_blink(&fa->led,0,10)==EINVAL&&led_set_blink(&fa->led,10,10001)==EINVAL&&fx_seq(fa)==s0,
		"blink delays of 0 and 10001 are refused");
	led_get_blink(&fb->led,&on,&off);
	check(on==500&&off==500,"an unset delay reads as 500 ms");
	check(!led_set_blink(&fa->led,5000,5000)&&fx_seq(fa)==s0+1,"a blink write sends one snapshot");
	task_msleep(50);
	count=fx_load(&fa->sets);
	task_msleep(100);
	check(fx_load(&fa->sets)==count,"long delays hold the step");
	check(!led_set_blink(&fa->led,10,10)&&fx_steps(fa,3,200)&&fx_seq(fa)==s0+2,
		"a blink change while blinking applies at once");
	led_get_blink(&fa->led,&on,&off);
	check(on==10&&off==10,"the blink delays read back");
	check(!led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1)&&fa->pairs_ok&&fa->pair_count==4,
		"a pattern reaches pattern_set as pairs");
	generation=fa->led.pattern_generation;
	s0=fx_seq(fa);
	check(!led_set_pattern(&fa->led,fx_four,ARRAY_SIZE(fx_four),1)&&fa->led.pattern_generation==generation+1&&
		fx_seq(fa)==s0+1&&fa->led.pattern&&fa->led.pattern_count==8&&fa->led.pattern[2].brightness==100&&
		fa->led.pattern_repeat==1,"a pattern replacing another is a new snapshot with a higher generation");
	check(!led_set_trigger(&fa->led,LED_TRIGGER_NONE)&&fx_seq(fa)==s0+2,"a kernel trigger change sends one snapshot");
}

/* Failed writes, the unknown-output rule and the fault's lifetime. */
static void test_core_faults(void){
	uint64_t s0;
	unsigned count;
	check(fx_reset(fa,40),"back to none at 40");
	fa->gets=0;
	fa->fail_for[77]=EIO;
	s0=fx_seq(fa);
	check(led_set_brightness_manual(&fa->led,77)==EIO&&fx_load(&fa->hw)==40&&fa->led.brightness==40&&
		!fa->led.fault&&fx_seq(fa)==s0,"a partly written failure from none reapplies the previous brightness");
	fa->fail_for[40]=EIO;
	check(led_set_brightness_manual(&fa->led,77)==EIO&&fx_load(&fa->hw)==0&&fa->led.brightness==0&&
		!fa->led.fault&&fx_seq(fa)==s0+1&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE,
		"a failed reapply forces the output off and records 0, one snapshot");
	check(fx_fault(fa)&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE,
		"a failed forced off leaves the LED faulted");
	s0=fx_seq(fa);
	check(!led_set_brightness_manual(&fa->led,90)&&!fa->led.fault&&fx_seq(fa)==s0+1&&fx_load(&fa->hw)==90,
		"a later successful write clears the fault, one snapshot");
	check(!fa->gets,"the driver's stale getter is never consulted");
	/* While faulted, rollbacks take the unknown-output rule. */
	check(fx_fault(fa),"faulted");
	fa->fail_for[77]=fa->fail_for[0]=EIO;
	s0=fx_seq(fa);
	count=fx_load(&fa->sets);
	check(led_set_brightness_manual(&fa->led,77)==EIO&&fa->led.fault&&fx_seq(fa)==s0+1&&
		fx_load(&fa->sets)==count+2,"a failing manual brightness while faulted forces off, one snapshot");
	fa->fail_for[255]=EIO;
	count=fx_load(&fa->sets);
	check(led_set_trigger(&fa->led,LED_TRIGGER_DEFAULT_ON)==EIO&&fa->led.fault&&fx_seq(fa)==s0+2&&
		led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&fx_load(&fa->sets)==count+2,
		"a failing default-on while faulted forces off, one snapshot");
	fa->pattern_error=EIO;
	count=fx_load(&fa->clears);
	check(led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1)==EIO&&fa->led.fault&&fx_seq(fa)==s0+3&&
		led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&fx_load(&fa->clears)==count,
		"a failing pattern while faulted forces off, one snapshot");
	fx_clean(fa);
	check(!led_set_trigger(&fa->led,LED_TRIGGER_NONE)&&fa->led.fault&&fx_seq(fa)==s0+4,
		"trigger none leaves the fault");
	check(!led_set_trigger(&fa->led,LED_TRIGGER_TIMER)&&fa->led.fault&&fx_seq(fa)==s0+5,
		"trigger timer leaves the fault");
	check(!led_set_blink(&fa->led,10,10)&&fa->led.fault&&fx_seq(fa)==s0+6,"a blink write leaves the fault");
	check(fx_steps(fa,3,1000)&&fa->led.fault&&fx_seq(fa)==s0+6,"no blink step clears the fault");
	check(!led_set_brightness_manual(&fa->led,90)&&!fa->led.fault&&fx_seq(fa)==s0+7,
		"a successful manual brightness clears the fault");
	check(fx_fault(fa),"faulted");
	s0=fx_seq(fa);
	check(!led_set_trigger(&fa->led,LED_TRIGGER_DEFAULT_ON)&&!fa->led.fault&&fx_seq(fa)==s0+1,
		"a successful default-on clears the fault");
	check(fx_fault(fa),"faulted");
	s0=fx_seq(fa);
	check(!led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1)&&!fa->led.fault&&fx_seq(fa)==s0+1,
		"a successful pattern clears the fault");
	/* Kernel brightness takes the same rules. */
	check(fx_fault(fa),"faulted");
	s0=fx_seq(fa);
	check(!led_set_brightness(&fa->led,60)&&!fa->led.fault&&fx_seq(fa)==s0+1,
		"a kernel brightness clears the fault, one snapshot");
	fa->fail_for[77]=EIO;
	check(led_set_brightness(&fa->led,77)==EIO&&fx_load(&fa->hw)==60&&fx_seq(fa)==s0+1,
		"a failed kernel brightness from none reapplies the previous one");
	check(fx_fault(fa),"faulted");
	fa->fail_for[77]=fa->fail_for[0]=EIO;
	s0=fx_seq(fa);
	check(led_set_brightness(&fa->led,77)==EIO&&fa->led.fault&&fx_seq(fa)==s0+1,
		"a failed kernel brightness while faulted forces off, one snapshot");
	fx_clean(fa);
}

/* Rollbacks from a blinking trigger, and workers that will not (re)start. */
static void test_core_restarts(void){
	static const led_trigger blinking[]={LED_TRIGGER_TIMER,LED_TRIGGER_HEARTBEAT};
	uint64_t s0;
	unsigned on,off,count;
	for(unsigned i=0;i<ARRAY_SIZE(blinking);i++){
		led_trigger t=blinking[i];
		check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,t),"enter a blinking trigger");
		fa->fail_task=task_current();
		fa->fail_for[77]=EIO;
		s0=fx_seq(fa);
		check(led_set_brightness_manual(&fa->led,77)==EIO&&led_get_trigger(&fa->led)==t&&
			fx_seq(fa)==s0&&fx_steps(fa,2,1000),"a failed manual brightness restores blinking, nothing sent");
		check(led_set_brightness(&fa->led,77)==EIO&&led_get_trigger(&fa->led)==t&&
			fx_seq(fa)==s0&&fx_steps(fa,2,1000),"a failed kernel brightness restores blinking, nothing sent");
		hk_fail_starts(fa,1,EAGAIN);
		check(led_set_brightness(&fa->led,77)==EIO&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
			fx_seq(fa)==s0+1&&!fa->led.fault&&fa->led.brightness==0,
			"a failed kernel brightness whose worker will not restart: none, forced off, one snapshot");
		fa->fail_task=NULL;
		fa->pattern_error=EIO;
		check(!led_set_trigger(&fa->led,t),"enter a blinking trigger");
		s0=fx_seq(fa);
		check(led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1)==EIO&&led_get_trigger(&fa->led)==t&&
			fx_seq(fa)==s0&&fx_steps(fa,2,1000),"a failed pattern from blinking restarts the worker");
		hk_fail_starts(fa,1,EAGAIN);
		check(led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1)==EIO&&
			led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&fx_seq(fa)==s0+1,
			"a failed pattern whose worker will not restart: none, one snapshot");
	}
	check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	fa->fail_task=task_current();
	fa->fail_for[77]=EIO;
	hk_fail_starts(fa,1,EAGAIN);
	s0=fx_seq(fa);
	check(led_set_brightness_manual(&fa->led,77)==EIO&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_seq(fa)==s0+1&&fa->led.brightness==0,
		"a failed manual brightness whose worker will not restart: none, forced off, one snapshot");
	check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	hk_fail_starts(fa,1,ENOMEM);
	s0=fx_seq(fa);
	check(led_set_blink(&fa->led,20,30)==ENOMEM&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_seq(fa)==s0+1,"a blink change whose restart fails: none, one snapshot, the restart's error");
	led_get_blink(&fa->led,&on,&off);
	check(on==20&&off==30,"the new delays are kept");
	(void)led_set_blink(&fa->led,10,10);
	/* Worker starts, from each old trigger class. */
	check(fx_reset(fa,40),"back to none at 40");
	hk_fail_starts(fa,1,EAGAIN);
	s0=fx_seq(fa);
	count=fx_load(&fa->sets);
	check(led_set_trigger(&fa->led,LED_TRIGGER_TIMER)==EAGAIN&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_load(&fa->hw)==40&&fx_load(&fa->sets)==count&&fx_seq(fa)==s0,
		"timer from none whose worker will not start keeps none and the output");
	check(!led_set_trigger(&fa->led,LED_TRIGGER_DEFAULT_ON),"enter default-on");
	hk_fail_starts(fa,1,EAGAIN);
	s0=fx_seq(fa);
	check(led_set_trigger(&fa->led,LED_TRIGGER_TIMER)==EAGAIN&&led_get_trigger(&fa->led)==LED_TRIGGER_DEFAULT_ON&&
		fx_load(&fa->hw)==255&&fx_seq(fa)==s0,"timer from default-on whose worker will not start keeps default-on");
	check(!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	hk_fail_starts(fa,1,EAGAIN);
	s0=fx_seq(fa);
	check(led_set_trigger(&fa->led,LED_TRIGGER_HEARTBEAT)==EAGAIN&&led_get_trigger(&fa->led)==LED_TRIGGER_TIMER&&
		fx_seq(fa)==s0&&fx_steps(fa,2,1000),"heartbeat from timer whose start fails restarts timer, nothing sent");
	hk_fail_starts(fa,2,EAGAIN);
	check(led_set_trigger(&fa->led,LED_TRIGGER_HEARTBEAT)==EAGAIN&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_seq(fa)==s0+1,"heartbeat from timer when neither worker starts: none, one snapshot");
	check(fx_reset(fa,40)&&!led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1),"enter a pattern");
	fa->fail_for[255]=EIO;
	s0=fx_seq(fa);
	count=fx_load(&fa->clears);
	check(led_set_trigger(&fa->led,LED_TRIGGER_DEFAULT_ON)==EIO&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_load(&fa->clears)==count+1&&fx_seq(fa)==s0+1&&fa->led.brightness==0,
		"default-on from a cleared pattern whose write fails: the unknown-output rule");
	/* Failed trigger and pattern changes. */
	check(fx_reset(fa,40)&&!led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1),"enter a pattern");
	fa->clear_error=EIO;
	s0=fx_seq(fa);
	check(led_set_trigger(&fa->led,LED_TRIGGER_NONE)==EIO&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_seq(fa)==s0+1&&fa->led.brightness==0&&!fa->led.fault,
		"a failing pattern_clear leaving a pattern: the unknown-output rule, one snapshot");
	check(fx_reset(fa,40),"back to none at 40");
	fa->fail_for[255]=EIO;
	s0=fx_seq(fa);
	check(led_set_trigger(&fa->led,LED_TRIGGER_DEFAULT_ON)==EIO&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_load(&fa->hw)==40&&fx_seq(fa)==s0,"default-on from none whose write fails reapplies, nothing sent");
	fa->fail_for[40]=EIO;
	check(led_set_trigger(&fa->led,LED_TRIGGER_DEFAULT_ON)==EIO&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_seq(fa)==s0+1&&fa->led.brightness==0,"default-on whose reapply fails too: the unknown-output rule");
	check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	fa->fail_task=task_current();
	fa->fail_for[255]=EIO;
	s0=fx_seq(fa);
	check(led_set_trigger(&fa->led,LED_TRIGGER_DEFAULT_ON)==EIO&&led_get_trigger(&fa->led)==LED_TRIGGER_TIMER&&
		fx_seq(fa)==s0&&fx_steps(fa,2,1000),"default-on from timer whose write fails restores timer, nothing sent");
	check(fx_reset(fa,40),"back to none at 40");
	fa->pattern_error=EIO;
	s0=fx_seq(fa);
	count=fx_load(&fa->clears);
	check(led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1)==EIO&&led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&
		fx_load(&fa->clears)==count+1&&fx_load(&fa->hw)==40&&fx_seq(fa)==s0,
		"a failed pattern from none clears and reapplies, nothing sent");
	fa->pattern_error=0;
	check(!led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1),"enter a pattern");
	fa->pattern_error=EIO;
	s0=fx_seq(fa);
	check(led_set_pattern(&fa->led,fx_four,ARRAY_SIZE(fx_four),1)==EIO&&
		led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&fx_seq(fa)==s0+1,
		"a failed pattern from another pattern: the partial state, one snapshot");
	fx_clean(fa);
}

/* Refusals, before the worker stops and between the stop and the second check. */
static void test_core_refusals(void){
	uint64_t s0;
	unsigned step;
	check(fx_reset(fc,40)&&!led_set_trigger(&fc->led,LED_TRIGGER_TIMER)&&!led_flash_strobe_set(&fc->led,true),
		"a flash LED blinks and strobes");
	s0=fx_seq(fc);
	step=fx_blink_step(fc);
	check(led_set_brightness_manual(&fc->led,5)==EBUSY&&led_get_trigger(&fc->led)==LED_TRIGGER_TIMER&&
		fx_seq(fc)==s0&&WAIT_FOR(fx_blink_step(fc)!=step,500),
		"a manual brightness on a strobing LED is refused before the worker stops");
	step=fx_blink_step(fc);
	check(led_set_brightness(&fc->led,5)==EBUSY&&led_get_trigger(&fc->led)==LED_TRIGGER_TIMER&&
		fx_seq(fc)==s0&&WAIT_FOR(fx_blink_step(fc)!=step,500),
		"a kernel brightness on a strobing LED is refused before the worker stops");
	check(!led_flash_strobe_set(&fc->led,false),"the strobe ends");
	hk.stop_led=&fc->led;
	hk.stop_action=FX_STOP_STROBE;
	check(led_set_brightness_manual(&fc->led,5)==EBUSY&&hk.stop_hits==1&&
		led_get_trigger(&fc->led)==LED_TRIGGER_TIMER&&fx_seq(fc)==s0,
		"a strobe started after the stop is refused, nothing sent");
	step=fx_blink_step(fc);
	check(WAIT_FOR(fx_blink_step(fc)!=step,500),"the refused change restarted the worker");
	check(!led_flash_strobe_set(&fc->led,false),"the strobe ends");
	hk_fail_starts(fc,1,EAGAIN);
	check(led_set_brightness_manual(&fc->led,5)==EBUSY&&hk.stop_hits==2&&
		led_get_trigger(&fc->led)==LED_TRIGGER_NONE&&fx_seq(fc)==s0+1,
		"a strobe after the stop whose restart fails: none, one snapshot");
	(void)led_flash_strobe_set(&fc->led,false);
	hk_reset();
	check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	__atomic_store_n(&fa->led.teardown,true,__ATOMIC_RELEASE);
	s0=fx_seq(fa);
	check(led_set_brightness_manual(&fa->led,5)==ENODEV&&led_get_trigger(&fa->led)==LED_TRIGGER_TIMER&&
		fx_seq(fa)==s0&&fx_steps(fa,2,1000),"a manual brightness on an LED being unregistered is refused first");
	check(led_set_brightness(&fa->led,5)==ENODEV&&led_get_trigger(&fa->led)==LED_TRIGGER_TIMER&&
		fx_seq(fa)==s0&&fx_steps(fa,2,1000),"a kernel brightness on an LED being unregistered is refused first");
	__atomic_store_n(&fa->led.teardown,false,__ATOMIC_RELEASE);
	hk.stop_led=&fa->led;
	hk.stop_action=FX_STOP_TEARDOWN;
	check(led_set_brightness_manual(&fa->led,5)==ENODEV&&hk.stop_hits==1&&
		led_get_trigger(&fa->led)==LED_TRIGGER_TIMER&&fx_seq(fa)==s0&&fx_steps(fa,2,1000),
		"an unregister begun after the stop restarts the worker, nothing sent");
	__atomic_store_n(&fa->led.teardown,false,__ATOMIC_RELEASE);
	hk_reset();
}

/* Worker steps that fail, and the recovery's lifetime. */
static void test_core_recovery(void){
	static const led_trigger blinking[]={LED_TRIGGER_TIMER,LED_TRIGGER_HEARTBEAT};
	fx_thread_arg holder={.f=fd},unregister={.f=fa};
	task*thread;
	uint64_t s0;
	unsigned count;
	for(unsigned i=0;i<ARRAY_SIZE(blinking);i++){
		check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,blinking[i]),"enter a blinking trigger");
		s0=fx_seq(fa);
		fa->fail_for[255]=EIO;
		check(WAIT_FOR(led_get_trigger(&fa->led)==LED_TRIGGER_NONE,1500)&&WAIT_FOR(fx_seq(fa)==s0+1,500)&&
			fa->led.brightness==0&&!fa->led.fault&&fx_load(&fa->hw)==0,
			"a failed step: the recovery ends the trigger with the unknown-output rule, one snapshot");
		fx_clean(fa);
	}
	/* A trigger change, or a blink restart, between the step and its recovery. */
	for(unsigned i=0;i<2;i++){
		check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
		hk.recovery_led=&fa->led;
		hk.recovery_hold=true;
		fa->fail_for[255]=EIO;
		check(!wait_for_completion_timeout(&hk.recovery_entered,1500),"the failed step queues the recovery");
		fx_clean(fa);
		s0=fx_seq(fa);
		check(i?!led_set_blink(&fa->led,10,10):!led_set_trigger(&fa->led,LED_TRIGGER_HEARTBEAT),
			"change the trigger or the blink before the recovery runs");
		complete(&hk.recovery_release);
		(void)flush_work(&fa->led.recovery);
		check(led_get_trigger(&fa->led)==(i?LED_TRIGGER_TIMER:LED_TRIGGER_HEARTBEAT)&&fx_seq(fa)==s0+1&&
			fx_steps(fa,2,1000),i?"a blink restart makes the recovery a no-op":
			"a trigger change racing the recovery is left alone");
		hk_reset();
	}
	/* An unregister while the recovery is queued behind another LED's. */
	check(fx_reset(fe,40)&&!led_set_trigger(&fe->led,LED_TRIGGER_TIMER),"a second LED blinks");
	check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	hk.recovery_led=&fe->led;
	hk.recovery_hold=true;
	fe->fail_for[255]=EIO;
	check(!wait_for_completion_timeout(&hk.recovery_entered,1500),"the other LED's recovery holds the queue");
	count=fx_load(&fa->failures);
	fa->fail_for[255]=EIO;
	check(WAIT_FOR(fx_load(&fa->failures)>count,1500),"the step fails and queues the recovery");
	s0=fx_seq(fa);
	count=fx_load(&fa->sets);
	check(!led_device_unregister(&fa->led)&&!fa->led.registered&&fx_seq(fa)==s0&&fx_load(&fa->sets)==count+1,
		"an unregister cancels a queued recovery, which never writes");
	complete(&hk.recovery_release);
	(void)flush_work(&fe->led.recovery);
	check(led_get_trigger(&fe->led)==LED_TRIGGER_NONE,"the other LED's recovery still runs");
	hk_reset();
	fx_clean(fe);
	check(fx_reregister(fa),"register again");
	/* An unregister while the recovery waits on led_trigger_lock. */
	check(fx_reset(fa,40)&&!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	fd->hold_pattern=true;
	completion_reinit(&fd->held);
	completion_reinit(&fd->release);
	thread=fx_spawn(fx_thread_pattern,&holder);
	check(thread&&!wait_for_completion_timeout(&fd->held,1500),"another LED's pattern holds led_trigger_lock");
	hk.recovery_led=&fa->led;
	fa->fail_for[255]=EIO;
	check(!wait_for_completion_timeout(&hk.recovery_entered,1500),"the recovery runs and waits on the lock");
	s0=fx_seq(fa);
	count=fx_load(&fa->sets);
	task*remover=fx_spawn(fx_thread_unregister,&unregister);
	task_msleep(50);
	check(remover&&!__atomic_load_n(&unregister.done,__ATOMIC_ACQUIRE),
		"the unregister waits for the waiting recovery");
	complete(&fd->release);
	fx_join(thread);
	fx_join(remover);
	fd->hold_pattern=false;
	check(unregister.done&&!unregister.result&&!fa->led.registered&&fx_seq(fa)==s0&&fx_load(&fa->sets)==count+1,
		"the waiting recovery finished without writing or sending");
	hk_reset();
	check(fx_reregister(fa),"register again");
	(void)led_set_trigger(&fd->led,LED_TRIGGER_NONE);
}

/* Concurrent writers, and failed unregisters. */
static void test_core_order_teardown(void){
	fx_thread_arg one={.f=fa,.value=10,.count=200},two={.f=fa,.value=20,.count=200};
	task*first,*second;
	uint64_t s0;
	check(fx_reset(fa,40),"back to none at 40");
	s0=fx_seq(fa);
	first=fx_spawn(fx_thread_writes,&one);
	second=fx_spawn(fx_thread_writes,&two);
	fx_join(first);
	fx_join(second);
	check(first&&second&&!one.result&&!two.result&&fx_seq(fa)==s0+400&&
		(fa->led.brightness==10||fa->led.brightness==20)&&fx_load(&fa->hw)==fa->led.brightness,
		"concurrent writers: one snapshot each, the last one the final state");
	check(fx_reset(fa,40)&&!led_set_pattern(&fa->led,fx_two,ARRAY_SIZE(fx_two),-1),"enter a pattern");
	fa->clear_error=EIO;
	s0=fx_seq(fa);
	check(led_device_unregister(&fa->led)==EIO&&fa->led.registered&&!fa->led.teardown&&
		led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&fa->led.brightness==0&&fx_seq(fa)==s0+1,
		"a failing pattern_clear at unregister: registered, none, forced off, one snapshot");
	fx_clean(fa);
	check(!led_set_brightness_manual(&fa->led,9)&&fx_load(&fa->hw)==9,"the LED works after a failed unregister");
	check(!led_set_trigger(&fa->led,LED_TRIGGER_TIMER),"enter timer");
	fa->fail_task=task_current();
	fa->fail_for[0]=EIO;
	s0=fx_seq(fa);
	check(led_device_unregister(&fa->led)==EIO&&fa->led.registered&&!fa->led.teardown&&fa->led.fault&&
		led_get_trigger(&fa->led)==LED_TRIGGER_NONE&&fx_seq(fa)==s0+1,
		"a failing teardown write of a blinking LED: registered, none, faulted, one snapshot");
	fx_clean(fa);
	check(!led_device_unregister(&fa->led)&&!fa->led.registered,"a second unregister succeeds");
	check(fx_reregister(fa),"register again");
}

static int led_bus_test(void){
	int r=0;
	passed=failed=0;
	completion_init(&hk.recovery_entered,"led-bus-recovery");
	completion_init(&hk.recovery_release,"led-bus-recovery-release");
	completion_init(&hk.send_entered,"led-bus-send");
	completion_init(&hk.send_release,"led-bus-send-release");
	hk_reset();
	if((r=fx_dt_build()))goto out;
	led_test_hooks_active=&fx_hooks;
	fa=fx_new("led-bus-a",&fx_ops,NULL,"/leds/led-a");
	fb=fx_new("led-bus-b",&fx_ops_unlimited,NULL,"/leds/led-b");
	if(fb)fb->led.delay_on_ms=fb->led.delay_off_ms=0;
	fc=fx_new("led-bus-flash",&fx_ops,&fx_flash_ops,"/leds/led-c");
	fd=fx_new("led-bus-d",&fx_ops,NULL,NULL);
	fe=fx_new("led-bus-e",&fx_ops,NULL,NULL);
	if(!check(fa&&fb&&fc&&fd&&fe,"register the fixture LEDs")){r=ENOMEM;goto out;}
	test_core_ops();
	test_core_faults();
	test_core_restarts();
	test_core_refusals();
	test_core_recovery();
	test_core_order_teardown();
out:
	hk_reset();
	fx_free(fa);fx_free(fb);fx_free(fc);fx_free(fd);fx_free(fe);
	fa=fb=fc=fd=fe=NULL;
	led_test_hooks_active=NULL;
	log_info("LED bus self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(led_bus,"led-bus","LED set state, failure rules and bus object",
	led_bus_test,SELFTEST_DEFAULT);
