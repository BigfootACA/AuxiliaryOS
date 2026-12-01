/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A radio's body proximity (SAR) detector wired to one GPIO. Each settled
 * level is reported as SW_FRONT_PROXIMITY, for whatever lowers the transmit
 * power to act on.
 */

#define TAG "sar-gpio"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/task/sync.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/interaction/input/input.h>

#define SAR_GPIO_DEBOUNCE_MS 30U

typedef struct sar_gpio{
	input_dev input;
	gpio_desc*gpio;
	task*worker;
	completion event;
	unsigned irq;
	unsigned debounce_ms;
	bool state;
	bool irq_registered;
	bool worker_started;
	bool stopping;
	bool input_registered;
}sar_gpio;

static int sar_gpio_worker(void*argument){
	sar_gpio*sar=argument;
	for(;;){
		int r,level;
		do{
			r=wait_for_completion_handoff(&sar->event);
		}while(r==EINTR);
		if(__atomic_load_n(&sar->stopping,__ATOMIC_ACQUIRE))break;
		msleep(sar->debounce_ms);
		if((level=gpiod_get_value(sar->gpio))<0||!!level==sar->state)continue;
		sar->state=level;
		input_report_switch(&sar->input,SW_FRONT_PROXIMITY,sar->state);
		input_sync(&sar->input);
		dev_debug(sar->input.dev,"body %s",sar->state?"near":"away");
	}
	return 0;
}

static bool sar_gpio_irq(unsigned irq,void*argument){
	sar_gpio*sar=argument;
	if(!sar||irq!=sar->irq)return false;
	complete(&sar->event);
	return true;
}

static int sar_gpio_cleanup(sar_gpio*sar){
	int r;
	if(sar->irq_registered){
		irq_disable(sar->irq);
		if((r=irq_unregister_handler(sar->irq,sar_gpio_irq,sar))!=0&&r!=ENOENT)return r;
		sar->irq_registered=false;
	}
	if(sar->worker){
		__atomic_store_n(&sar->stopping,true,__ATOMIC_RELEASE);
		complete_all(&sar->event);
		if(sar->worker_started){
			do{
				r=task_join(sar->worker,NULL);
			}while(r==EINTR);
			if(r)return r;
		}else task_free(sar->worker);
		sar->worker=NULL;
	}
	if(sar->input_registered){
		if((r=input_unregister_device(&sar->input))!=0)return r;
		sar->input_registered=false;
	}
	if(sar->gpio){
		gpiod_free(sar->gpio);
		gpiod_put(sar->gpio);
		sar->gpio=NULL;
	}
	return 0;
}

static int sar_gpio_probe(device*dev){
	sar_gpio*sar;
	int r,level;
	if(unlikely(!dev||!(sar=dev->data)))return EINVAL;
	memzero(sar,sizeof(*sar));
	completion_init(&sar->event,"sar-gpio");
	if(of_read_u32(&dev->of,"debounce-time",&sar->debounce_ms))sar->debounce_ms=SAR_GPIO_DEBOUNCE_MS;
	if((r=pinctrl_apply_default(dev))!=0&&r!=ENOENT)return r;
	if(!(sar->gpio=gpiod_get(dev,NULL,0)))return errno?:EINVAL;
	if((r=gpiod_request(sar->gpio,"sar"))!=0){
		gpiod_put(sar->gpio);
		sar->gpio=NULL;
		return r;
	}
	if((r=gpiod_direction_input(sar->gpio))!=0)goto fail;
	if((level=gpiod_get_value(sar->gpio))<0){
		r=EIO;
		goto fail;
	}
	sar->state=level;
	memzero(&sar->input,sizeof(sar->input));
	sar->input.name="sar-gpio";
	sar->input.dev=dev;
	sar->input.driver_data=sar;
	sar->input.id.bustype=BUS_HOST;
	sar->input.kind=INPUT_DEVICE_BUTTONS;
	if((r=input_set_capability(&sar->input,EV_SW,SW_FRONT_PROXIMITY))!=0)goto fail;
	if((r=input_register_device(&sar->input))!=0)goto fail;
	sar->input_registered=true;
	input_report_switch(&sar->input,SW_FRONT_PROXIMITY,sar->state);
	input_sync(&sar->input);
	if(!(sar->worker=task_create_kernel_ex("sar-gpio",sar_gpio_worker,sar,TASK_PRIORITY_DEFAULT,false))){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=gpiod_to_irq(sar->gpio,&sar->irq))!=0)goto fail;
	if((r=irq_set_type(sar->irq,IRQ_TYPE_EDGE_BOTH))!=0&&r!=ENOTSUP)goto fail;
	if((r=irq_register(sar->irq,sar_gpio_irq,sar,"sar"))!=0)goto fail;
	sar->irq_registered=true;
	if((r=task_start(sar->worker))!=0)goto fail;
	sar->worker_started=true;
	irq_enable(sar->irq);
	dev_info(dev,"radio proximity detector, body %s",sar->state?"near":"away");
	return 0;
fail:
	if(sar_gpio_cleanup(sar)!=0)dev->remove_pending=true;
	return r;
}

static int sar_gpio_remove(device*dev){
	return sar_gpio_cleanup(dev?dev->data:NULL);
}

static of_match sar_gpio_of_match[]={
	{"xiaomi,xiaomi-wifi",NULL},
	{NULL,NULL},
};

static driver sar_gpio_driver={
	.id="sar-gpio",
	.name="Radio proximity detector",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sar_gpio),
	.probe=sar_gpio_probe,
	.remove=sar_gpio_remove,
	.of=sar_gpio_of_match,
};

REGISTER_DRIVER(sar_gpio_driver);
