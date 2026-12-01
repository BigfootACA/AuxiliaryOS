/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Switches, such as a cover's magnet sensor, that a remote processor watches
 * and reports through "open" and "close" interrupts. A GPIO, when described,
 * gives the current level; it is only read, never claimed for interrupts, as
 * the remote processor owns its routing.
 */

#define TAG "remote-switch"
#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/connections/gpio.h>
#include<kernel/interaction/input/input.h>

#define REMOTE_SWITCH_OPEN  BIT(0)
#define REMOTE_SWITCH_CLOSE BIT(1)

struct remote_switch_data;

typedef struct remote_switch{
	device consumer;
	struct remote_switch_data*owner;
	gpio_desc*gpio;
	const char*label;
	unsigned type;
	unsigned code;
	unsigned irq[2];
	bool irq_registered[2];
	unsigned pending;
	bool state;
}remote_switch;

struct remote_switch_data{
	input_dev input;
	remote_switch*switches;
	unsigned count;
	task*worker;
	completion event;
	bool worker_started;
	bool stopping;
	bool input_registered;
};

static void remote_switch_report(remote_switch*sw,bool state){
	if(sw->type==EV_SW)input_report_switch(&sw->owner->input,sw->code,state);
	else input_report_key(&sw->owner->input,sw->code,state);
}

static int remote_switch_worker(void*argument){
	struct remote_switch_data*d=argument;
	for(;;){
		bool sync=false;
		int r;
		do{
			r=wait_for_completion_handoff(&d->event);
		}while(r==EINTR);
		if(__atomic_load_n(&d->stopping,__ATOMIC_ACQUIRE))break;
		for(unsigned i=0;i<d->count;i++){
			remote_switch*sw=&d->switches[i];
			unsigned pending=__atomic_exchange_n(&sw->pending,0,__ATOMIC_ACQ_REL);
			int level=sw->gpio?gpiod_get_value(sw->gpio):-1;
			bool state;
			if(!pending)continue;
			if(level==0||level==1)state=level;
			else if(pending==REMOTE_SWITCH_OPEN)state=false;
			else if(pending==REMOTE_SWITCH_CLOSE)state=true;
			else continue;
			if(state==sw->state)continue;
			sw->state=state;
			remote_switch_report(sw,state);
			sync=true;
			dev_debug(d->input.dev,"%s %s",sw->label,state?"closed":"open");
		}
		if(sync)input_sync(&d->input);
	}
	return 0;
}

static bool remote_switch_irq(unsigned irq,void*argument){
	remote_switch*sw=argument;
	if(!sw)return false;
	for(unsigned i=0;i<2;i++)if(sw->irq_registered[i]&&sw->irq[i]==irq){
		__atomic_or_fetch(&sw->pending,i?REMOTE_SWITCH_CLOSE:REMOTE_SWITCH_OPEN,__ATOMIC_RELEASE);
		complete(&sw->owner->event);
		return true;
	}
	return false;
}

static int remote_switch_add(device*dev,struct remote_switch_data*d,fdt tree,int node){
	static const char*const names[2]={"open_irq","close_irq"};
	remote_switch*sw=&d->switches[d->count];
	uint32_t type=EV_SW,code;
	irq_type irq_kind;
	int r,level;
	sw->consumer.of=(of_node){.fdt=dev->of.fdt,.node=node};
	sw->consumer.parent=dev;
	sw->owner=d;
	if(!(sw->label=fdt_getprop(tree,node,"label",NULL)))sw->label=fdt_get_name(tree,node,NULL);
	if(of_read_u32(&sw->consumer.of,"linux,code",&code))return EINVAL;
	(void)of_read_u32(&sw->consumer.of,"linux,input-type",&type);
	if(type!=EV_SW&&type!=EV_KEY)return ENOTSUP;
	sw->type=type,sw->code=code;
	errno=0;
	if((sw->gpio=gpiod_get_optional(&sw->consumer,NULL,0))&&gpiod_request_shared(sw->gpio,sw->label)!=0){
		gpiod_put(sw->gpio);
		sw->gpio=NULL;
	}
	if(sw->gpio&&(level=gpiod_get_value(sw->gpio))>=0)sw->state=level;
	else if(!sw->gpio&&errno&&errno!=ENOENT&&errno!=ENODEV)return errno;
	for(unsigned i=0;i<2;i++){
		int index=fdt_stringlist_search(tree,node,"interrupt-names",names[i]);
		if(index<0)continue;
		if((r=of_irq_get(&sw->consumer.of,index,&sw->irq[i],&irq_kind))!=0)return r;
		if((r=irq_register(sw->irq[i],remote_switch_irq,sw,sw->label))!=0)return r;
		sw->irq_registered[i]=true;
	}
	if(!sw->irq_registered[0]&&!sw->irq_registered[1])return ENODEV;
	if((r=input_set_capability(&d->input,type,code))!=0)return r;
	d->count++;
	return 0;
}

static int remote_switch_cleanup(struct remote_switch_data*d){
	int r;
	if(!d)return 0;
	for(unsigned i=0;i<=d->count&&d->switches;i++){
		remote_switch*sw=&d->switches[i];
		for(unsigned j=0;j<2;j++)if(sw->irq_registered[j]){
			irq_disable(sw->irq[j]);
			if((r=irq_unregister_handler(sw->irq[j],remote_switch_irq,sw))!=0&&r!=ENOENT)return r;
			sw->irq_registered[j]=false;
		}
	}
	if(d->worker){
		__atomic_store_n(&d->stopping,true,__ATOMIC_RELEASE);
		complete_all(&d->event);
		if(d->worker_started){
			do{
				r=task_join(d->worker,NULL);
			}while(r==EINTR);
			if(r)return r;
		}else task_free(d->worker);
		d->worker=NULL;
	}
	if(d->input_registered){
		if((r=input_unregister_device(&d->input))!=0)return r;
		d->input_registered=false;
	}
	for(unsigned i=0;i<=d->count&&d->switches;i++)if(d->switches[i].gpio){
		gpiod_free(d->switches[i].gpio);
		gpiod_put(d->switches[i].gpio);
		d->switches[i].gpio=NULL;
	}
	free(d->switches);
	d->switches=NULL;
	d->count=0;
	return 0;
}

static int remote_switch_probe(device*dev){
	struct remote_switch_data*d;
	unsigned capacity=0;
	fdt tree;
	int child,r;
	if(unlikely(!dev||!(d=dev->data)))return EINVAL;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of))))return ENODEV;
	memzero(d,sizeof(*d));
	fdt_for_each_subnode(child,tree,dev->of.node)if(fdt_is_enabled(tree,child))capacity++;
	if(!capacity)return ENODEV;
	if(!(d->switches=zalloc((capacity+1U)*sizeof(*d->switches))))return ENOMEM;
	completion_init(&d->event,"remote-switch");
	memzero(&d->input,sizeof(d->input));
	d->input.name="remote-switch";
	d->input.dev=dev;
	d->input.driver_data=d;
	d->input.id.bustype=BUS_HOST;
	d->input.kind=INPUT_DEVICE_BUTTONS;
	fdt_for_each_subnode(child,tree,dev->of.node){
		if(!fdt_is_enabled(tree,child))continue;
		if((r=remote_switch_add(dev,d,tree,child))!=0)goto fail;
	}
	if((r=input_register_device(&d->input))!=0)goto fail;
	d->input_registered=true;
	for(unsigned i=0;i<d->count;i++)remote_switch_report(&d->switches[i],d->switches[i].state);
	input_sync(&d->input);
	if(!(d->worker=task_create_kernel_ex("remote-switch",remote_switch_worker,d,TASK_PRIORITY_DEFAULT,false))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(d->worker))!=0)goto fail;
	d->worker_started=true;
	for(unsigned i=0;i<d->count;i++)for(unsigned j=0;j<2;j++)
		if(d->switches[i].irq_registered[j])irq_enable(d->switches[i].irq[j]);
	for(unsigned i=0;i<d->count;i++)
		dev_info(dev,"%s %s%s",d->switches[i].label,d->switches[i].state?"closed":"open",d->switches[i].gpio?"":" (no level input)");
	return 0;
fail:
	if(remote_switch_cleanup(d)!=0)dev->remove_pending=true;
	return r;
}

static int remote_switch_remove(device*dev){
	return remote_switch_cleanup(dev?dev->data:NULL);
}

#endif
static of_match remote_switch_of_match[]={
	{"xiaomi-hall",NULL},
	{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(gpio_keys_acpi,remote_switch_of_match,false);
#else
extern const struct driver_acpi_ops gpio_keys_acpi;

static driver remote_switch_driver={
	.acpi=&gpio_keys_acpi,
	.id="remote-switch",
	.name="Remote processor switches",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(struct remote_switch_data),
	.probe=remote_switch_probe,
	.remove=remote_switch_remove,
	.of=remote_switch_of_match,
};

REGISTER_DRIVER(remote_switch_driver);
#endif
