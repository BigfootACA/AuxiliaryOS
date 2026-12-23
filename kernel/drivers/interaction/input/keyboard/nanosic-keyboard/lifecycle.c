/* SPDX-License-Identifier: GPL-2.0-only */

#ifdef ACPI_DT_HOST
#include<kernel/firmware/acpi-dt.h>
#else
#include"nanosic.h"

static int nanosic_start_refresh(nanosic*nano){
	int r;
	__atomic_store_n(&nano->refresh_stopping,false,__ATOMIC_RELEASE);
	if(!(nano->refresh_worker=task_create_kernel_ex("nanosic-leds",nanosic_refresh_thread,nano,TASK_PRIORITY_DEFAULT,false)))
		return errno?:ENOMEM;
	if((r=task_start(nano->refresh_worker))!=0){
		task_free(nano->refresh_worker);
		nano->refresh_worker=NULL;
		return r;
	}
	return 0;
}

static int nanosic_stop_refresh(nanosic*nano){
	int r;
	if(!nano->refresh_worker)return 0;
	__atomic_store_n(&nano->refresh_stopping,true,__ATOMIC_RELEASE);
	(void)task_wake(nano->refresh_worker);
	do{
		r=task_join(nano->refresh_worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	nano->refresh_worker=NULL;
	return 0;
}

static int nanosic_backlight_set(led_device*led,unsigned brightness){
	nanosic*nano=led?led->private:NULL;
	int r;
	if(!nano||brightness>NANOSIC_BACKLIGHT_MAX)return EINVAL;
	if((r=mutex_lock(&nano->state_lock))!=0)return r;
	nano->backlight_level=(uint8_t)brightness;
	r=nanosic_leds_send_locked(nano);
	mutex_unlock(&nano->state_lock);
	return r;
}

static int nanosic_backlight_get(led_device*led,unsigned*brightness){
	nanosic*nano=led?led->private:NULL;
	if(!nano||!brightness)return EINVAL;
	*brightness=nano->backlight_level;
	return 0;
}

static int nanosic_caps_set(led_device*led,unsigned brightness){
	nanosic*nano=led?led->private:NULL;
	int r;
	if(!nano||brightness>1)return EINVAL;
	if((r=mutex_lock(&nano->state_lock))!=0)return r;
	nano->leds=NANOSIC_LEDS_RESERVED|
		(brightness?NANOSIC_LEDS_CAPS_LOCK:0);
	r=nanosic_leds_send_locked(nano);
	mutex_unlock(&nano->state_lock);
	return r;
}

static int nanosic_caps_get(led_device*led,unsigned*brightness){
	nanosic*nano=led?led->private:NULL;
	if(!nano||!brightness)return EINVAL;
	*brightness=!!(nano->leds&NANOSIC_LEDS_CAPS_LOCK);
	return 0;
}

static const led_ops nanosic_backlight_ops={
	.set_brightness=nanosic_backlight_set,
	.get_brightness=nanosic_backlight_get,
};

static const led_ops nanosic_caps_ops={
	.set_brightness=nanosic_caps_set,
	.get_brightness=nanosic_caps_get,
};

static int nanosic_keyboard_output(input_dev*input,unsigned type,unsigned code,int value){
	nanosic*nano=input_get_drvdata(input);
	if(!nano||type!=EV_LED||code!=LED_CAPSL)return ENOTSUP;
	return led_set_brightness(&nano->caps_led,value?1U:0U);
}

static int nanosic_register_leds(nanosic*nano){
	int r;
	nano->leds=NANOSIC_LEDS_RESERVED;
	nano->caps_led=(led_device){
		.name="nanosic::capslock",
		.dev=&nano->dev,
		.ops=&nanosic_caps_ops,
		.private=nano,
		.max_brightness=1,
		.trigger=LED_TRIGGER_NONE,
	};
	if((r=led_device_register(&nano->caps_led))!=0)return r;
	nano->caps_led_registered=true;
	nano->backlight_led=(led_device){
		.name="nanosic::kbd_backlight",
		.dev=&nano->dev,
		.ops=&nanosic_backlight_ops,
		.private=nano,
		.max_brightness=NANOSIC_BACKLIGHT_MAX,
		.trigger=LED_TRIGGER_NONE,
	};
	if((r=led_device_register(&nano->backlight_led))!=0)return r;
	nano->backlight_led_registered=true;
	return 0;
}

static int nanosic_unregister_leds(nanosic*nano){
	int r;
	if(nano->backlight_led_registered){
		r=led_device_unregister(&nano->backlight_led);
		if(r&&r!=ENOENT)return r;
		nano->backlight_led_registered=false;
	}
	if(nano->caps_led_registered){
		r=led_device_unregister(&nano->caps_led);
		if(r&&r!=ENOENT)return r;
		nano->caps_led_registered=false;
	}
	return 0;
}

static void nanosic_input_identity(input_dev*input,nanosic*nano,const char*name,const char*phys,input_device_kind kind,uint16_t product){
	memzero(input,sizeof(*input));
	input->name=name;
	input->phys=phys;
	input->dev=&nano->dev;
	input->driver_data=nano;
	input->kind=kind;
	input->id.bustype=BUS_I2C;
	input->id.vendor=0x15d9;
	input->id.product=product;
	input->id.version=0x0100;
}

static int nanosic_configure_inputs(nanosic*nano){
	static const uint16_t mouse_buttons[]={BTN_LEFT,BTN_RIGHT,BTN_MIDDLE,BTN_SIDE,BTN_EXTRA};
	int r;
	nanosic_input_identity(&nano->keyboard,nano,"Nanosic Keyboard","nanosic/input0",INPUT_DEVICE_KEYBOARD,0x00a1);
	nano->keyboard.output_event=nanosic_keyboard_output;
	nano->keyboard.keyboard_dock=true;
	for(unsigned i=0;i<ARRAY_SIZE(nanosic_keyboard_map);i++)
		if(nanosic_keyboard_map[i]&&(r=input_set_capability(&nano->keyboard,EV_KEY,nanosic_keyboard_map[i]))!=0)return r;
	if((r=input_set_capability(&nano->keyboard,EV_MSC,MSC_SCAN))!=0)return r;
	if((r=input_set_capability(&nano->keyboard,EV_LED,LED_CAPSL))!=0)return r;

	nanosic_input_identity(&nano->mouse,nano,"Nanosic Mouse","nanosic/input1",INPUT_DEVICE_MOUSE,0x00a1);
	nano->mouse.properties=INPUT_PROP_POINTER;
	for(unsigned i=0;i<ARRAY_SIZE(mouse_buttons);i++)
		if((r=input_set_capability(&nano->mouse,EV_KEY,mouse_buttons[i]))!=0)return r;
	if((r=input_set_capability(&nano->mouse,EV_REL,REL_X))!=0)return r;
	if((r=input_set_capability(&nano->mouse,EV_REL,REL_Y))!=0)return r;
	if((r=input_set_capability(&nano->mouse,EV_REL,REL_WHEEL))!=0)return r;

	nanosic_input_identity(&nano->touchpad,nano,"Nanosic Precision Touchpad","nanosic/input2",INPUT_DEVICE_TOUCHPAD,0x00a1);
	nano->touchpad.properties=INPUT_PROP_POINTER|INPUT_PROP_BUTTONPAD;
	if((r=input_set_capability(&nano->touchpad,EV_KEY,BTN_LEFT))!=0)return r;
	if((r=input_set_capability(&nano->touchpad,EV_KEY,BTN_TOUCH))!=0)return r;
	if((r=input_set_capability(&nano->touchpad,EV_KEY,BTN_TOOL_FINGER))!=0)return r;
	if((r=input_set_abs_params(&nano->touchpad,ABS_X,0,3199,0,0,34))!=0)return r;
	if((r=input_set_abs_params(&nano->touchpad,ABS_Y,0,2135,0,0,51))!=0)return r;
	if((r=input_set_abs_params(&nano->touchpad,ABS_MT_SLOT,0,NANOSIC_TOUCH_SLOTS-1,0,0,0))!=0)return r;
	if((r=input_set_abs_params(&nano->touchpad,ABS_MT_POSITION_X,0,3199,0,0,34))!=0)return r;
	if((r=input_set_abs_params(&nano->touchpad,ABS_MT_POSITION_Y,0,2135,0,0,51))!=0)return r;
	if((r=input_set_abs_params(&nano->touchpad,ABS_MT_TOOL_TYPE,MT_TOOL_FINGER,MT_TOOL_PALM,0,0,0))!=0)return r;
	if((r=input_set_abs_params(&nano->touchpad,ABS_MT_TRACKING_ID,-1,255,0,0,0))!=0)return r;
	for(unsigned i=0;i<NANOSIC_TOUCH_SLOTS;i++)nano->slots[i].tracking_id=-1;

	nanosic_input_identity(&nano->consumer,nano,"Nanosic Consumer Control","nanosic/input3",INPUT_DEVICE_BUTTONS,0x00a1);
	if((r=input_set_capability(&nano->consumer,EV_MSC,MSC_SCAN))!=0)return r;
	if((r=input_set_capability(&nano->consumer,EV_KEY,KEY_UNKNOWN))!=0)return r;
	if((r=input_set_capability(&nano->consumer,EV_REL,REL_HWHEEL))!=0)return r;
	if((r=input_set_abs_params(&nano->consumer,ABS_VOLUME,0,1,0,0,0))!=0)return r;
	for(size_t i=0;i<nanosic_consumer_key_count;i++)
		if((r=input_set_capability(&nano->consumer,EV_KEY,nanosic_consumer_keys[i].key))!=0)return r;

	nanosic_input_identity(&nano->status,nano,"Nanosic Keyboard Status","nanosic/input4",INPUT_DEVICE_BUTTONS,0x00a5);
	if((r=input_set_capability(&nano->status,EV_SW,SW_DOCK))!=0)return r;
	if((r=input_set_capability(&nano->status,EV_SW,SW_LID))!=0)return r;
	if((r=input_set_capability(&nano->status,EV_SW,SW_MACHINE_COVER))!=0)return r;

	nanosic_input_identity(&nano->wake,nano,"Nanosic Keyboard Wakeup","nanosic/input5",INPUT_DEVICE_BUTTONS,0x0094);
	nano->wake.id.vendor=0x0827;
	return input_set_capability(&nano->wake,EV_KEY,KEY_WAKEUP);
}

static int nanosic_register_inputs(nanosic*nano){
	int r;
	if((r=nanosic_configure_inputs(nano))!=0)return r;
	/* Until the cover reports itself attached. */
	nano->keyboard.detached=true;
	nano->touchpad.detached=true;
	if((r=input_register_device(&nano->keyboard))!=0)return r;
	nano->keyboard_registered=true;
	if((r=input_register_device(&nano->mouse))!=0)return r;
	nano->mouse_registered=true;
	if((r=input_register_device(&nano->touchpad))!=0)return r;
	nano->touchpad_registered=true;
	if((r=input_register_device(&nano->consumer))!=0)return r;
	nano->consumer_registered=true;
	if((r=input_register_device(&nano->status))!=0)return r;
	nano->status_registered=true;
	if((r=input_register_device(&nano->wake))!=0)return r;
	nano->wake_registered=true;
	return 0;
}

static int nanosic_unregister_inputs(nanosic*nano){
	input_dev*inputs[]={&nano->wake,&nano->status,&nano->consumer,&nano->touchpad,&nano->mouse,&nano->keyboard};
	bool*registered[]={
		&nano->wake_registered,&nano->status_registered,&nano->consumer_registered,
		&nano->touchpad_registered,&nano->mouse_registered,&nano->keyboard_registered,
	};
	for(unsigned i=0;i<ARRAY_SIZE(inputs);i++)if(*registered[i]){
		int r=input_unregister_device(inputs[i]);
		if(r&&r!=ENOENT)return r;
		*registered[i]=false;
	}
	return 0;
}

static int nanosic_get_resources(nanosic*nano){
	int r;
	if((r=pinctrl_apply_default(&nano->dev))!=0&&r!=ENOENT)return r;
	if(!(nano->vdd=regulator_get(&nano->dev,"vdd")))return errno?:EPROBE_DEFER;
	nano->dvdd=regulator_get_optional(&nano->dev,"dvdd");
	if(!nano->dvdd&&errno!=ENODEV){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	/* Downstream names its lines *_pin and drives reset by level, low holding the MCU in reset. */
	nano->downstream=of_read_bool(&nano->dev.of,"reset_pin");
	if(!(nano->reset_gpio=gpiod_get(&nano->dev,nano->downstream?"reset_pin":"reset",nano->downstream?GPIO_ACTIVE_LOW:0))){
		r=errno?:EINVAL;
		goto fail;
	}
	if((r=gpiod_request(nano->reset_gpio,"nanosic-reset"))!=0)goto fail;
	if(!(nano->sleep_gpio=gpiod_get(&nano->dev,nano->downstream?"sleep_pin":"sleep",0))){
		r=errno?:EINVAL;
		goto fail;
	}
	if((r=gpiod_request(nano->sleep_gpio,"nanosic-sleep"))!=0)goto fail;
	if(nano->downstream){
		if(!(nano->irq_gpio=gpiod_get(&nano->dev,"irq_pin",0))){
			r=errno?:EINVAL;
			goto fail;
		}
		if((r=gpiod_request(nano->irq_gpio,"nanosic-irq"))!=0)goto fail;
		if((r=gpiod_direction_input(nano->irq_gpio))!=0)goto fail;
	}
	nano->wake_gpio=gpiod_get_optional(&nano->dev,nano->downstream?"status_pin":"wakeup",0);
	if(!nano->wake_gpio&&errno!=ENODEV){
		r=errno?:EINVAL;
		goto fail;
	}
	if(nano->wake_gpio){
		if((r=gpiod_request(nano->wake_gpio,"nanosic-wakeup"))!=0)goto fail;
		if((r=gpiod_direction_input(nano->wake_gpio))!=0)goto fail;
	}
	return 0;
fail:
	if(nano->wake_gpio)gpiod_put(nano->wake_gpio);
	nano->wake_gpio=NULL;
	if(nano->irq_gpio)gpiod_put(nano->irq_gpio);
	nano->irq_gpio=NULL;
	if(nano->sleep_gpio)gpiod_put(nano->sleep_gpio);
	nano->sleep_gpio=NULL;
	if(nano->reset_gpio)gpiod_put(nano->reset_gpio);
	nano->reset_gpio=NULL;
	regulator_put(nano->dvdd);
	nano->dvdd=NULL;
	regulator_put(nano->vdd);
	nano->vdd=NULL;
	return r;
}

static int nanosic_power_on(nanosic*nano){
	int r;
	if((r=regulator_enable(nano->vdd))!=0)return r;
	nano->vdd_enabled=true;
	if(nano->dvdd&&(r=regulator_enable(nano->dvdd))!=0)return r;
	if(nano->dvdd)nano->dvdd_enabled=true;
	/* Both rails are now valid. Assert reset first, park sleep low, then
	 * release reset into the ROM loader and finally run the MCU. */
	if((r=gpiod_direction_output(nano->reset_gpio,true))!=0)return r;
	if((r=gpiod_direction_output(nano->sleep_gpio,false))!=0)return r;
	task_msleep(2);
	if((r=gpiod_set_value(nano->reset_gpio,false))!=0)return r;
	task_msleep(500);
	if((r=gpiod_set_value(nano->sleep_gpio,true))!=0)return r;
	task_msleep(50);
	return 0;
}

static int nanosic_power_off(nanosic*nano){
	int r=0,cleanup;
	if(nano->reset_gpio&&nano->vdd_enabled&&(!nano->dvdd||nano->dvdd_enabled)){
		cleanup=gpiod_set_value(nano->sleep_gpio,false);
		if(cleanup)r=r?:cleanup;
		cleanup=gpiod_set_value(nano->reset_gpio,true);
		if(cleanup)r=r?:cleanup;
	}
	if(nano->dvdd_enabled){
		cleanup=regulator_disable(nano->dvdd);
		if(cleanup)r=r?:cleanup;
		else nano->dvdd_enabled=false;
	}
	if(nano->vdd_enabled){
		cleanup=regulator_disable(nano->vdd);
		if(cleanup)r=r?:cleanup;
		else nano->vdd_enabled=false;
	}
	return r;
}

static void nanosic_put_resources(nanosic*nano){
	gpiod_put(nano->wake_gpio);
	nano->wake_gpio=NULL;
	gpiod_put(nano->irq_gpio);
	nano->irq_gpio=NULL;
	gpiod_put(nano->sleep_gpio);
	nano->sleep_gpio=NULL;
	gpiod_put(nano->reset_gpio);
	nano->reset_gpio=NULL;
	regulator_put(nano->dvdd);
	nano->dvdd=NULL;
	regulator_put(nano->vdd);
	nano->vdd=NULL;
}

static int nanosic_release(nanosic*nano){
	int r;
	if(!nano)return EINVAL;
	__atomic_store_n(&nano->removing,true,__ATOMIC_RELEASE);
	if((r=nanosic_stop_irqs(nano))!=0)return r;
	if((r=nanosic_stop_attach_worker(nano))!=0)return r;
	if((r=nanosic_stop_refresh(nano))!=0)return r;
	if((r=nanosic_unregister_inputs(nano))!=0)return r;
	if((r=nanosic_unregister_leds(nano))!=0)return r;
	if((r=nanosic_power_off(nano))!=0)return r;
	nanosic_put_resources(nano);
	return 0;
}

static int nanosic_probe(i2c_client*client,const i2c_device_id*id){
	const firmware*fw=NULL;
	nanosic*nano;
	uint8_t arg=1;
	int r;
	(void)id;
	if(unlikely(!client||client->data||!client->adapter||!client->adapter->dev))return EINVAL;
	if(unlikely(!(nano=zalloc(sizeof(*nano)))))return ENOMEM;
	nano->client=client;
	nano->dev=(device){
		.parent=client->adapter->dev,
		.of=client->of_node,
		.data=nano,
	};
	strlcpy(nano->dev.id,"nanosic-803",sizeof(nano->dev.id));
	client->data=nano;
	mutex_init(&nano->io_lock,"nanosic-io");
	mutex_init(&nano->state_lock,"nanosic-state");
	spinlock_init(&nano->irq_lock);
	nano->irq_wait=(wait_queue)wait_queue_initiator("nanosic-irq");
	spinlock_init(&nano->attach_lock);
	nano->attach_wait=(wait_queue)wait_queue_initiator("nanosic-attach");
	/* Before power-up, so waiting for the firmware's partition costs no power cycles. */
	if((r=nanosic_request_firmware(nano,&fw))!=0)goto fail;
	if((r=nanosic_get_resources(nano))!=0)goto fail;
	if((r=nanosic_power_on(nano))!=0)goto fail;
	r=nanosic_boot_firmware(nano,fw);
	release_firmware(fw);
	fw=NULL;
	if(r)goto fail;
	task_msleep(200);
	if((r=nanosic_register_inputs(nano))!=0)goto fail;
	if((r=nanosic_register_leds(nano))!=0)goto fail;
	if((r=nanosic_start_attach_worker(nano))!=0)goto fail;
	if((r=nanosic_start_wake_irq(nano))!=0)goto fail;
	__atomic_store_n(&nano->ready,true,__ATOMIC_RELEASE);
	if((r=nanosic_start_data_irq(nano))!=0)goto fail;
	if((r=nanosic_start_refresh(nano))!=0)
		dev_warn(&nano->dev,"LED refresh worker unavailable: %s",strerror(r));
	if((r=nanosic_send_cmd(nano,NANOSIC_DEV_HOST,NANOSIC_CMD_VERSION,NULL,0))!=0)
		dev_warn(&nano->dev,"host version query failed: %s",strerror(r));
	task_msleep(10);
	if((r=nanosic_send_cmd(nano,NANOSIC_DEV_KEYBOARD,NANOSIC_CMD_HALL_STATE,&arg,1))!=0)
		dev_warn(&nano->dev,"hall query failed: %s",strerror(r));
	task_msleep(10);
	if((r=nanosic_send_cmd(nano,NANOSIC_DEV_KEYBOARD,NANOSIC_CMD_VERSION,NULL,0))!=0)
		dev_warn(&nano->dev,"keyboard version query failed: %s",strerror(r));
	dev_info(&nano->dev,"Nanosic 803 keyboard MCU ready");
	return 0;
fail:
	release_firmware(fw);
	{
		int cleanup=nanosic_release(nano);
		if(cleanup){
			dev_warn(
				&nano->dev,"probe failed (%s), retain binding for teardown retry: %s",strerror(r),strerror(cleanup)
			);
			return 0;
		}
		client->data=NULL;
		nano->client=NULL;
		free(nano);
		return r;
	}
}

static int nanosic_remove(i2c_client*client){
	nanosic*nano=client?client->data:NULL;
	int r;
	if(!nano)return 0;
	if((r=nanosic_release(nano))!=0)return r;
	client->data=NULL;
	nano->client=NULL;
	free(nano);
	return 0;
}

#endif
static const of_match nanosic_of_matches[]={
	{"nanosic,803",NULL},{NULL,NULL},
};

#ifdef ACPI_DT_HOST
ACPI_DRIVER_HOST(nanosic_acpi,nanosic_of_matches,false);
#else
static const i2c_device_id nanosic_i2c_ids[]={
	{"nanosic-803",0},{{0},0},
};

extern const struct driver_acpi_ops nanosic_acpi;

static i2c_driver nanosic_driver={
	.acpi=&nanosic_acpi,
	.name="nanosic",
	.id_table=nanosic_i2c_ids,
	.of_match_table=nanosic_of_matches,
	.probe=nanosic_probe,
	.remove=nanosic_remove,
};

static void nanosic_init(void){
	int r=i2c_register_driver(&nanosic_driver);
	if(r&&r!=EEXIST)log_warn("driver registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(nanosic_init);
INITDATA(nanosic_driver,INITDATA_I2C_DRIVER,&nanosic_driver);
#endif
