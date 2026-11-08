/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* GPIO infrared receiver, based on Linux drivers/media/rc/gpio-ir-recv.c. */

#define TAG "gpio-ir-receiver"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/time/timer.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/irq.h>
#include<kernel/interaction/input/input.h>
#include"rc-core.h"

/* Shared with sunxi-cir: bit 30 is pulse, lower bits are microseconds. */
#define GPIO_IR_RAW_PULSE       BIT(30)
#define GPIO_IR_DURATION_MAX    (GPIO_IR_RAW_PULSE-1U)
#define GPIO_IR_TIMEOUT_US      125000U
#define GPIO_IR_WORKER_POLL_MS  5U

typedef struct gpio_ir_receiver{
	device*dev;
	gpio_desc*gpio;
	input_dev input;
	rc_dev rc;
	task*worker;
	spinlock lock;
	unsigned irq;
	uint64_t frequency;
	uint64_t last_tick;
	uint32_t timeout_us;
	bool last_level;
	bool have_edge;
	bool packet_active;
	bool stopping;
	bool irq_registered;
	bool input_registered;
}gpio_ir_receiver;

static uint64_t gpio_ir_ticks_to_us(gpio_ir_receiver*ir,uint64_t ticks){
	uint64_t whole=ticks/ir->frequency,remainder=ticks%ir->frequency;
	if(whole>UINT64_MAX/1000000U)return UINT64_MAX;
	return whole*1000000U+(remainder*1000000U)/ir->frequency;
}

static bool gpio_ir_irq(unsigned irq,void*arg){
	gpio_ir_receiver*ir=arg;
	uint64_t now,duration;
	uintn_t flags;
	uint32_t raw;
	int level;
	(void)irq;
	if(unlikely(!ir))return false;
	level=gpiod_get_value(ir->gpio);
	if(level<0||level>1)return false;
	now=timer_read_tick();
	flags=spinlock_lock_irqsave(&ir->lock);
	if(ir->stopping){
		spinlock_unlock_irqrestore(&ir->lock,flags);
		return false;
	}
	if(!ir->have_edge){
		ir->have_edge=true;
		ir->last_tick=now;
		ir->last_level=!!level;
		spinlock_unlock_irqrestore(&ir->lock,flags);
		return true;
	}
	duration=gpio_ir_ticks_to_us(ir,now-ir->last_tick);
	if(duration>=ir->timeout_us){
		if(ir->packet_active){
			input_sync(&ir->input);
			rc_rx_timeout(&ir->rc);
		}
		ir->packet_active=false;
		ir->last_tick=now;
		ir->last_level=!!level;
		spinlock_unlock_irqrestore(&ir->lock,flags);
		return true;
	}
	if(duration){
		raw=(uint32_t)MIN(duration,(uint64_t)GPIO_IR_DURATION_MAX);
		if(ir->last_level)raw|=GPIO_IR_RAW_PULSE;
		input_report_msc(&ir->input,MSC_SCAN,(int)raw);
		(void)rc_rx_pulse(&ir->rc,raw&GPIO_IR_DURATION_MAX,
			!!ir->last_level);
		ir->packet_active=true;
	}
	ir->last_tick=now;
	ir->last_level=!!level;
	spinlock_unlock_irqrestore(&ir->lock,flags);
	return true;
}

static int gpio_ir_worker(void*arg){
	gpio_ir_receiver*ir=arg;
	uint64_t now,duration;
	while(true){
		uintn_t flags;
		task_msleep(GPIO_IR_WORKER_POLL_MS);
		now=timer_read_tick();
		flags=spinlock_lock_irqsave(&ir->lock);
		if(ir->stopping){
			spinlock_unlock_irqrestore(&ir->lock,flags);
			break;
		}
		if(ir->have_edge&&ir->packet_active){
			duration=gpio_ir_ticks_to_us(ir,now-ir->last_tick);
			if(duration>=ir->timeout_us){
				input_sync(&ir->input);
				rc_rx_timeout(&ir->rc);
				ir->packet_active=false;
			}
		}
		spinlock_unlock_irqrestore(&ir->lock,flags);
	}
	return 0;
}

static int gpio_ir_cleanup(gpio_ir_receiver*ir){
	uintn_t flags;
	int r,joined;
	if(!ir)return 0;
	if(ir->irq_registered){
		irq_disable(ir->irq);
		if((r=irq_unregister_handler(ir->irq,gpio_ir_irq,ir))!=0)return r;
		ir->irq_registered=false;
	}
	flags=spinlock_lock_irqsave(&ir->lock);
	ir->stopping=true;
	spinlock_unlock_irqrestore(&ir->lock,flags);
	if(ir->worker){
		do{
			joined=task_join(ir->worker,NULL);
		}while(joined==EINTR);
		ir->worker=NULL;
		if(joined)return joined;
	}
	if(ir->rc.published){
		if((r=rc_unregister_device(&ir->rc))!=0)return r;
	}
	if(ir->input_registered){
		if((r=input_unregister_device(&ir->input))!=0)return r;
		ir->input_registered=false;
	}
	gpiod_put(ir->gpio);
	ir->gpio=NULL;
	return 0;
}

static int gpio_ir_probe(device*dev){
	gpio_ir_receiver*ir;
	int level,r;
	if(unlikely(!dev||!(ir=dev->data)))return EINVAL;
	memzero(ir,sizeof(*ir));
	ir->dev=dev;
	ir->timeout_us=GPIO_IR_TIMEOUT_US;
	if(!(ir->frequency=timer_read_freq()))return EPROBE_DEFER;
	spinlock_init(&ir->lock);
	ir->gpio=gpiod_get(dev,NULL,0);
	if(!ir->gpio)return errno?:EPROBE_DEFER;
	if((r=gpiod_request(ir->gpio,"gpio-ir-receiver"))!=0)goto fail;
	if((r=gpiod_direction_input(ir->gpio))!=0)goto fail;
	level=gpiod_get_value(ir->gpio);
	if(level<0||level>1){
		r=EIO;
		goto fail;
	}
	ir->last_level=!!level;
	ir->last_tick=timer_read_tick();
	ir->have_edge=true;
	if((r=gpiod_to_irq(ir->gpio,&ir->irq))!=0)goto fail;
	ir->input.name="gpio-ir-receiver";
	ir->input.phys="gpio-ir-receiver/input0";
	ir->input.dev=dev;
	ir->input.driver_data=ir;
	ir->input.id.bustype=BUS_HOST;
	ir->input.kind=INPUT_DEVICE_REMOTE_CONTROL;
	if((r=input_set_capability(&ir->input,EV_MSC,MSC_SCAN))!=0)goto fail;
	if((r=input_register_device(&ir->input))!=0)goto fail;
	ir->input_registered=true;
	ir->rc.dev=dev;
	ir->rc.device_name="gpio-ir-receiver";
	ir->rc.driver_name="gpio-ir-receiver";
	ir->rc.priv=ir;
	ir->rc.protocols=RC_PROTOCOL_MASK(RC_PROTO_NEC);
	ir->rc.can_receive=true;
	if((r=rc_register_device(&ir->rc))!=0)goto fail;
	if((r=irq_register(ir->irq,gpio_ir_irq,ir,"gpio-ir-receiver"))!=0)
		goto fail;
	ir->irq_registered=true;
	if((r=irq_set_type(ir->irq,IRQ_TYPE_EDGE_BOTH))!=0)goto fail;
	ir->worker=task_create_kernel_ex(
		"gpio-ir",
		gpio_ir_worker,
		ir,
		TASK_PRIORITY_DEFAULT,
		false
	);
	if(!ir->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(ir->worker))!=0){
		task_free(ir->worker);
		ir->worker=NULL;
		goto fail;
	}
	irq_enable(ir->irq);
	dev_info(
		dev,
		"GPIO raw IR receiver on IRQ %u, timeout %u us",
		ir->irq,
		ir->timeout_us
	);
	return 0;
fail:
	(void)gpio_ir_cleanup(ir);
	return r;
}

static int gpio_ir_remove(device*dev){
	return gpio_ir_cleanup(dev?dev->data:NULL);
}

static const of_match gpio_ir_matches[]={
	{"gpio-ir-receiver",NULL},
	{NULL,NULL},
};

static driver gpio_ir_driver={
	.id="gpio-ir-receiver",
	.name="GPIO infrared receiver",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(gpio_ir_receiver),
	.probe=gpio_ir_probe,
	.remove=gpio_ir_remove,
	.of=(of_match*)gpio_ir_matches,
};
REGISTER_DRIVER(gpio_ir_driver);
