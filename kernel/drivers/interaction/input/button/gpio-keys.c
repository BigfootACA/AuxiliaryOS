/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/mm/memory.h>
#include<kernel/time/timer.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/regulator.h>
#include<kernel/task/task-api.h>
#include<kernel/interaction/input/input.h>
#include<platform.h>
#include"gpio-keys.h"

#define GPIO_KEYS_POLL_MS 10U
#define GPIO_KEYS_DEBOUNCE_MS 20U
#define GPIO_KEYS_REPEAT_DELAY_MS 250U
#define GPIO_KEYS_REPEAT_PERIOD_MS 33U
/*
 * A powered hall switch (docs/design/described-supplies.md 5): its sensor's
 * supply is requested at the 1.8 V I/O level of the line it drives, and its
 * output is trusted one sensor period (100 ms at most) plus half after power-up.
 */
#define GPIO_KEYS_HALL_SUPPLY_MIN_UV 1800000
#define GPIO_KEYS_HALL_SUPPLY_MAX_UV 1900000
#define GPIO_KEYS_HALL_SETTLE_MS 150U
#define GPIO_KEYS_SUPPLY_BUSY_RETRIES 3U
#define GPIO_KEYS_SUPPLY_BUSY_MS 10U

struct gpio_keys_data;

struct gpio_key{
	device consumer;
	struct gpio_keys_data*owner;
	gpio_desc*gpio;
	const char*label;
	gpio_key_debounce_state debounce_state;
	/* EV_KEY by default, or what linux,input-type says (EV_SW for a switch). */
	unsigned type;
	unsigned code;
	/*
	 * Pressed, or closed, is the line's inactive level: a hall switch whose
	 * GPIO carries no active-low flag, read by the binding's own convention.
	 */
	bool invert;
	/* wakeup-source: kept for the system suspend AuxOS does not have yet. */
	bool wakeup;
	unsigned debounce;
	unsigned irq;
	bool irq_available;
	bool irq_registered;
};

struct gpio_keys_data{
	input_dev input;
	struct gpio_key*keys;
	unsigned count;
	unsigned capacity;
	unsigned irq_count;
	task*worker;
	spinlock wake_lock;
	wait_queue wake_wait;
	bool wake_pending;
	bool polling;
	bool autorepeat;
	bool stopping;
	bool input_registered;
	/* A hall switch's vdd-supply (live or described): held, and enabled. */
	regulator*supply;
	bool supply_enabled;
};

static struct{unsigned count;int error;}test_fail[GPIO_KEYS_TEST_STEPS];

void gpio_keys_test_fail(enum gpio_keys_test_step step,unsigned count,int error){
	if(step>=GPIO_KEYS_TEST_STEPS)return;
	test_fail[step].count=count,test_fail[step].error=error;
}

/* The error a selftest asked this step to fail with, or 0. */
static int test_injected(enum gpio_keys_test_step step){
	if(likely(!test_fail[step].count))return 0;
	test_fail[step].count--;
	return test_fail[step].error;
}

unsigned gpio_key_debounce_update(
	gpio_key_debounce_state*state,bool sample,uint64_t now,
	unsigned debounce,bool*changed
){
	uint64_t elapsed;
	if(unlikely(!state||!changed))return UINT_MAX;
	*changed=false;
	if(sample!=state->sample){
		state->sample=sample;
		state->changed_at=now;
	}
	if(state->state==state->sample)return UINT_MAX;
	elapsed=now-state->changed_at;
	if(elapsed<debounce)return debounce-(unsigned)elapsed;
	state->state=state->sample;
	*changed=true;
	return UINT_MAX;
}

static unsigned gpio_keys_scan(struct gpio_keys_data*d){
	uint64_t now=timer_read_milliseconds();
	unsigned delay=d->polling?GPIO_KEYS_POLL_MS:UINT_MAX;
	bool changed,sync=false;
	int value;
	for(unsigned i=0;i<d->count;i++){
		struct gpio_key*key=&d->keys[i];
		value=gpiod_get_value(key->gpio);
		if(value<0||value>1){
			if(delay>GPIO_KEYS_POLL_MS)delay=GPIO_KEYS_POLL_MS;
			continue;
		}
		unsigned remaining=gpio_key_debounce_update(
			&key->debounce_state,!!value!=key->invert,now,key->debounce,&changed
		);
		if(delay>remaining)delay=remaining;
		if(changed){
			input_event(&d->input,key->type,key->code,key->debounce_state.state);
			sync=true;
		}
	}
	if(sync)input_sync(&d->input);
	return delay;
}

static int gpio_keys_wait(struct gpio_keys_data*d,unsigned delay){
	uintn_t flags;
	int r=0;
	flags=spinlock_lock_irqsave(&d->wake_lock);
	while(!d->stopping&&!d->wake_pending){
		if(delay==UINT_MAX)
			r=sched_handoff_wait_uninterruptible(&d->wake_wait,&d->wake_lock,&flags,0);
		else r=sched_handoff_wait_uninterruptible(&d->wake_wait,&d->wake_lock,&flags,delay?:1U);
		if(r==ETIMEDOUT)break;
		if(r)break;
	}
	if(d->stopping)r=ECANCELED;
	d->wake_pending=false;
	spinlock_unlock_irqrestore(&d->wake_lock,flags);
	return r==ETIMEDOUT?0:r;
}

static int gpio_keys_worker(void*arg){
	struct gpio_keys_data*d=arg;
	unsigned delay;
	int r;
	for(;;){
		/* A pending edge can skip the wait and its freeze point. */
		sched_handoff_checkpoint();
		delay=gpio_keys_scan(d);
		r=gpio_keys_wait(d,delay);
		if(r==ECANCELED)break;
		if(r)return r;
	}
	return 0;
}

static bool gpio_key_irq(unsigned irq,void*arg){
	struct gpio_key*key=arg;
	struct gpio_keys_data*d;
	uintn_t flags;
	if(unlikely(!key||!(d=key->owner)||irq!=key->irq))return false;
	flags=spinlock_lock_irqsave(&d->wake_lock);
	if(!key->irq_registered||d->stopping){
		spinlock_unlock_irqrestore(&d->wake_lock,flags);
		return false;
	}
	d->wake_pending=true;
	wait_queue_wake_all(&d->wake_wait);
	spinlock_unlock_irqrestore(&d->wake_lock,flags);
	return true;
}

static bool gpio_keys_irq_unavailable(int r){
	return r==ENODEV||r==ENXIO||r==EPROBE_DEFER||r==ENOTSUP;
}

static void gpio_key_use_polling(struct gpio_keys_data*d,struct gpio_key*key){
	key->irq_available=false;
	d->polling=true;
}

/*
 * How a node describes its key: a gpio-keys child, with its gpios, its
 * linux,code and its linux,input-type; or a downstream qcom,hall-switch,
 * whose own node is the lid switch, with hall-gpio.
 *
 * A key is pressed, and a switch on, at its GPIO's active level, which the
 * GPIO's flags state. A downstream hall switch usually carries no flags; its
 * sensor pulls the line low while the lid's magnet is near, so without an
 * active-low flag a low line is a closed lid, unless the node says
 * auxiliaryos,hall-active-high. With GPIO_ACTIVE_LOW the flags alone decide.
 * docs/design/lid-switch-binding.md describes the binding.
 */
typedef struct gpio_key_binding{
	const char*gpio;
	unsigned type,code;
	bool fixed,hall;
}gpio_key_binding;
static const gpio_key_binding gpio_key_child={.type=EV_KEY};
static const gpio_key_binding gpio_key_hall={.gpio="hall",.type=EV_SW,.code=SW_LID,.fixed=true,.hall=true};

static int gpio_keys_add(device*dev,struct gpio_keys_data*d,fdt tree,int node,const gpio_key_binding*binding){
	struct gpio_key*key;
	uint32_t code=binding->code,type=binding->type,debounce=GPIO_KEYS_DEBOUNCE_MS;
	int r,value;
	if(unlikely(d->count>=d->capacity))return EOVERFLOW;
	key=&d->keys[d->count];
	key->consumer.of=(of_node){.fdt=dev->of.fdt,.node=node};
	key->consumer.parent=dev;
	key->owner=d;
	key->label=fdt_getprop(tree,node,"label",NULL);
	if(!key->label)key->label=fdt_get_name(tree,node,NULL);
	if(unlikely(!key->label))return EINVAL;
	if(!binding->fixed){
		if(unlikely(of_read_u32(&key->consumer.of,"linux,code",&code)))return EINVAL;
		if(of_read_u32(&key->consumer.of,"linux,input-type",&type))type=EV_KEY;
		if(unlikely(type!=EV_KEY&&type!=EV_SW))return ENOTSUP;
	}
	if(of_read_u32(&key->consumer.of,"debounce-interval",&debounce))debounce=GPIO_KEYS_DEBOUNCE_MS;
	if(unlikely(!(key->gpio=gpiod_get(&key->consumer,binding->gpio,0))))return errno?:EINVAL;
	if(unlikely((r=gpiod_request(key->gpio,key->label))!=0))goto fail;
	if(unlikely((r=gpiod_direction_input(key->gpio))!=0))goto fail;
	value=gpiod_get_value(key->gpio);
	if(unlikely(value<0||value>1)){
		r=EIO;
		goto fail;
	}
	key->type=type;
	key->code=code;
	key->invert=binding->hall&&!(gpiod_get_flags(key->gpio)&GPIO_ACTIVE_LOW)&&
		!fdt_getprop(tree,node,"auxiliaryos,hall-active-high",NULL);
	key->wakeup=fdt_getprop(tree,node,"wakeup-source",NULL)||fdt_getprop(tree,node,"gpio-key,wakeup",NULL);
	/* An explicit debounce-interval of 0 is no debounce: each scan's sample is the state. */
	key->debounce=debounce;
	key->debounce_state.state=key->debounce_state.sample=!!value!=key->invert;
	if(unlikely((r=input_set_capability(&d->input,key->type,key->code))!=0))goto fail;
	r=gpiod_to_irq(key->gpio,&key->irq);
	if(!r)key->irq_available=true;
	else if(gpio_keys_irq_unavailable(r))gpio_key_use_polling(d,key);
	else goto fail;
	d->count++;
	return 0;
fail:
	gpiod_put(key->gpio);
	key->gpio=NULL;
	return r;
}

static int gpio_keys_unregister_irqs(struct gpio_keys_data*d){
	int first=0,r;
	if((r=test_injected(GPIO_KEYS_TEST_IRQ_RELEASE))!=0)return r;
	for(unsigned i=0;i<d->count;i++){
		struct gpio_key*key=&d->keys[i];
		if(!key->irq_registered)continue;
		irq_disable(key->irq);
		r=irq_unregister_handler(key->irq,gpio_key_irq,key);
		if(!r||r==ENOENT){
			key->irq_registered=false;
			if(d->irq_count)d->irq_count--;
		}else if(!first)first=r;
	}
	return first;
}

static int gpio_keys_register_irqs(struct gpio_keys_data*d){
	int r;
	for(unsigned i=0;i<d->count;i++){
		struct gpio_key*key=&d->keys[i];
		if(!key->irq_available)continue;
		r=irq_set_type(key->irq,IRQ_TYPE_EDGE_BOTH);
		if(r==ENOTSUP){
			gpio_key_use_polling(d,key);
			continue;
		}
		if(r)goto fail;
		if((r=irq_register(key->irq,gpio_key_irq,key,key->label))!=0)goto fail;
		key->irq_registered=true;
		d->irq_count++;
	}
	return 0;
fail:
	(void)gpio_keys_unregister_irqs(d);
	return r;
}

static void gpio_keys_enable_irqs(struct gpio_keys_data*d){
	for(unsigned i=0;i<d->count;i++)if(d->keys[i].irq_registered)
		irq_enable(d->keys[i].irq);
}

static int gpio_keys_stop(struct gpio_keys_data*d){
	uintn_t flags;
	int r;
	if(!d||!d->worker)return 0;
	if((r=test_injected(GPIO_KEYS_TEST_WORKER_STOP))!=0)return r;
	flags=spinlock_lock_irqsave(&d->wake_lock);
	d->stopping=true;
	wait_queue_wake_all(&d->wake_wait);
	spinlock_unlock_irqrestore(&d->wake_lock,flags);
	do{
		r=task_join(d->worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	d->worker=NULL;
	return 0;
}

static void gpio_keys_release(struct gpio_keys_data*d){
	while(d->count){
		d->count--;
		gpiod_put(d->keys[d->count].gpio);
		d->keys[d->count].gpio=NULL;
	}
	kvfree(d->keys);
	d->keys=NULL;
	d->capacity=0;
}

/*
 * Teardown, by what is still held (docs/design/described-supplies.md 5.4), in
 * the order that keeps each step's users stopped before it: the worker, then
 * the interrupts (both report through the input device), then the input
 * device; the first that fails ends the call with its state kept, and a later
 * call continues from it. Only then the supply: a failed disable keeps the
 * handle, and a failed put keeps it too (the regulator core's retry contract).
 * The lines go last. dev->data belongs to the device core and is never freed.
 */
static int gpio_keys_cleanup(struct gpio_keys_data*d){
	int r;
	if(!d)return 0;
	if((r=gpio_keys_stop(d))!=0)return r;
	if((r=gpio_keys_unregister_irqs(d))!=0)return r;
	if(d->input_registered){
		if((r=test_injected(GPIO_KEYS_TEST_INPUT_UNREGISTER))!=0)return r;
		if((r=input_unregister_device(&d->input))!=0)return r;
		d->input_registered=false;
	}
	if(d->supply){
		if(d->supply_enabled){
			if((r=regulator_disable(d->supply))!=0)return r;
			d->supply_enabled=false;
		}
		if((r=regulator_put_checked(d->supply))!=0)return r;
		d->supply=NULL;
	}
	gpio_keys_release(d);
	return 0;
}

/*
 * The hall sensor's supply, set to its voltage and enabled, then the settle
 * wait. An EBUSY (RPMh had no free TCS, or the resource in flight) is retried;
 * every other error is the caller's to unwind.
 */
static int gpio_keys_hall_power(device*dev,struct gpio_keys_data*d,fdt tree,const char**step){
	uint32_t min=GPIO_KEYS_HALL_SUPPLY_MIN_UV,max=GPIO_KEYS_HALL_SUPPLY_MAX_UV;
	int len,r;
	const fdt32_t*range=fdt_getprop(tree,dev->of.node,"auxiliaryos,vdd-microvolt",&len);
	if(range&&len==8)min=fdt32_ld(&range[0]),max=fdt32_ld(&range[1]);
	*step="set_voltage";
	if((r=regulator_set_voltage(d->supply,(int)min,(int)max))!=0)return r;
	*step="enable";
	for(unsigned tries=0;;tries++){
		r=regulator_enable(d->supply);
		if(r!=EBUSY||tries>=GPIO_KEYS_SUPPLY_BUSY_RETRIES)break;
		task_msleep(GPIO_KEYS_SUPPLY_BUSY_MS);
	}
	if(r)return r;
	d->supply_enabled=true;
	task_msleep(GPIO_KEYS_HALL_SETTLE_MS);
	return 0;
}

int gpio_keys_count_enabled(fdt tree,int parent,unsigned*out){
	unsigned count=0;
	int child;
	if(unlikely(!tree||parent<0||!out))return EINVAL;
	for(child=fdt_first_subnode(tree,parent);child>=0;child=fdt_next_subnode(tree,child)){
		if(!fdt_is_enabled(tree,child))continue;
		if(unlikely(count==UINT_MAX))return EOVERFLOW;
		count++;
	}
	if(!count)return ENODEV;
	*out=count;
	return 0;
}

static int gpio_keys_probe(device*dev){
	static bool policy_initialized;
	struct gpio_keys_data*d;
	task*worker;
	/* The step a powered hall switch is in, for the WARN if it fails (described-supplies.md 5.2). */
	const char*step=NULL;
	fdt tree;
	unsigned count;
	uintn_t flags;
	int child,r;
	if(unlikely(!dev||!dev->driver||!(d=dev->data)))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of))))return ENODEV;
	/* A downstream hall switch is one key, its own node; gpio-keys has one per enabled child. */
	bool hall=!fdt_node_check_compatible(tree,dev->of.node,"qcom,hall-switch");
	if(hall){
		count=1;
		if((r=pinctrl_apply_default(dev))!=0)return r;
	}else if((r=gpio_keys_count_enabled(tree,dev->of.node,&count))!=0)return r;
	memzero(d,sizeof(*d));
	spinlock_init(&d->wake_lock);
	d->wake_wait=(wait_queue)wait_queue_initiator("gpio-keys");
	d->capacity=count;
	if(unlikely((size_t)count>SIZE_MAX/sizeof(*d->keys)))return EOVERFLOW;
	if(unlikely(!(d->keys=kvzalloc(count*sizeof(*d->keys)))))return ENOMEM;
	d->input.name=hall?"hall-switch":"gpio-keys";
	d->input.dev=dev;
	d->input.driver_data=d;
	d->input.id.bustype=BUS_HOST;
	d->input.kind=INPUT_DEVICE_BUTTONS;
	if(hall){
		/* A supply the live DT or a machine description names; none is today's switch. */
		if(!(d->supply=regulator_get_optional(dev,"vdd"))){
			r=errno?:ENODEV;
			if(r!=ENODEV)goto fail;
		}else if((r=gpio_keys_hall_power(dev,d,tree,&step))!=0)goto fail;
	}
	if(d->supply)step="gpio";
	if(hall&&unlikely((r=gpio_keys_add(dev,d,tree,dev->of.node,&gpio_key_hall))!=0))goto fail;
	if(!hall)for(child=fdt_first_subnode(tree,dev->of.node);child>=0;child=fdt_next_subnode(tree,child)){
		of_node node={.fdt=dev->of.fdt,.node=child};
		if(!of_is_enabled(&node))continue;
		if(unlikely((r=gpio_keys_add(dev,d,tree,child,&gpio_key_child))!=0))goto fail;
	}
	d->autorepeat=fdt_getprop(tree,dev->of.node,"autorepeat",NULL)!=NULL;
	if(d->autorepeat){
		if((r=input_set_capability(&d->input,EV_REP,REP_DELAY))!=0)goto fail;
		if((r=input_set_capability(&d->input,EV_REP,REP_PERIOD))!=0)goto fail;
		input_enable_softrepeat(&d->input,GPIO_KEYS_REPEAT_DELAY_MS,GPIO_KEYS_REPEAT_PERIOD_MS);
	}
	if(d->supply)step="input";
	if(unlikely((r=input_register_device(&d->input))!=0))goto fail;
	d->input_registered=true;
	/* A switch states where it is from the start: the lid may already be closed. */
	bool switches=false;
	for(unsigned i=0;i<d->count;i++)if(d->keys[i].type==EV_SW){
		input_report_switch(&d->input,d->keys[i].code,d->keys[i].debounce_state.state);
		switches=true;
	}
	if(switches)input_sync(&d->input);
	if(!policy_initialized){
		r=input_power_policy_init();
		if(r&&r!=EEXIST)goto fail;
		policy_initialized=true;
	}
	if(d->supply)step="interrupt";
	if((r=gpio_keys_register_irqs(d))!=0)goto fail;
	if(d->supply)step="worker";
	// joined when it stops, so not detached
	worker=task_create_kernel_ex("gpio-keys",gpio_keys_worker,d,TASK_PRIORITY_DEFAULT,false);
	if(unlikely(!worker)){
		r=errno?:ENOMEM;
		goto fail;
	}
	d->worker=worker;
	if(unlikely((r=task_start(worker))!=0)){
		d->worker=NULL;
		task_free(worker);
		goto fail;
	}
	gpio_keys_enable_irqs(d);
	/*
	 * The worker's first scan may have run before the interrupts were on: an
	 * edge in between was not latched, so it scans once more now.
	 */
	flags=spinlock_lock_irqsave(&d->wake_lock);
	d->wake_pending=true;
	wait_queue_wake_all(&d->wake_wait);
	spinlock_unlock_irqrestore(&d->wake_lock,flags);
	unsigned wakeups=0;
	for(unsigned i=0;i<d->count;i++)if(d->keys[i].wakeup)wakeups++;
	if(wakeups)dev_info(dev,"%u wakeup-source key%s recorded; AuxOS has no system suspend or IRQ wake yet",
		wakeups,wakeups==1?"":"s");
	dev_info(
		dev,"registered %u GPIO key%s (%u IRQ, %u polled)%s",
		d->count,d->count==1?"":"s",d->irq_count,d->count-d->irq_count,d->autorepeat?", autorepeat":""
	);
	return 0;
fail:
	if(d->supply&&step)dev_warn(dev,"lid switch unpowered: %s: %s",step,strerror(r));
	if(gpio_keys_cleanup(d)!=0){
		dev->remove_pending=true;
		if(d->supply)dev_err(dev,"lid switch unwind-pending: the next remove continues it");
	}
	return r;
}

static int gpio_keys_remove(device*dev){
	return gpio_keys_cleanup(dev?dev->data:NULL);
}

#endif
#ifdef ACPI_DT_HOST
static of_match gpio_keys_of_match[]={
	{"gpio-keys",NULL},
	{NULL,NULL},
};

ACPI_DRIVER_HOST(gpio_keys_acpi,gpio_keys_of_match,false);
#else
extern const struct driver_acpi_ops gpio_keys_acpi;

/* The kernel driver also binds the downstream hall switch; ACPI generation stays with gpio-keys nodes. */
static of_match gpio_keys_driver_match[]={
	{"gpio-keys",NULL},
	{"qcom,hall-switch",NULL},
	{NULL,NULL},
};

static driver gpio_keys_driver={
	.acpi=&gpio_keys_acpi,
	.id="gpio-keys",
	.name="GPIO Keys",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(struct gpio_keys_data),
	.probe=gpio_keys_probe,
	.remove=gpio_keys_remove,
	.of=gpio_keys_driver_match,
};

REGISTER_DRIVER(gpio_keys_driver);
#endif
