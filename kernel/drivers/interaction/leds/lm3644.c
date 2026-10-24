/* SPDX-License-Identifier: GPL-2.0-only */
/* LM3644 torch and flash; timing follows TI SNVSA52E. */

#define TAG "lm3644"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include<kernel/connections/i2c.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/interaction/led.h>
#include"lm3644.h"

static int lm3644_set(led_device*led,unsigned brightness){
	lm3644*chip=led->private;
	i2c_client*c=chip->bus.client;
	int r;
	if(brightness&&chip->stopping)return ENODEV;
	if((r=i2c_smbus_write_byte_data(c,1,0))!=0)return r;
	if(!brightness)return chip->torch?gpiod_set_value(chip->torch,false):0;
	if((r=i2c_smbus_write_byte_data(c,5,0x80|(brightness-1)))!=0)return r;
	if((r=i2c_smbus_write_byte_data(c,6,brightness-1))!=0)return r;
	if(chip->torch&&(r=gpiod_set_value(chip->torch,true))!=0)return r;
	return i2c_smbus_write_byte_data(c,1,0x0b|(chip->torch?BIT(4):0));
}

const led_ops lm3644_ops={.set_brightness=lm3644_set};

static int lm3644_flash_current(led_device*led,unsigned ua){
	lm3644*chip=led->private;
	unsigned code;
	int r;
	if(ua<21800||ua>2999950)return ERANGE;
	code=(ua/2-10900)/11725;
	if((r=i2c_smbus_write_byte_data(chip->bus.client,3,0x80|code))!=0)return r;
	return i2c_smbus_write_byte_data(chip->bus.client,4,code);
}

static int lm3644_flash_timeout(led_device*led,unsigned us){
	lm3644*chip=led->private;
	unsigned unit=chip->tt?40000:10000,code;
	uint8_t old;
	int r;
	if(us<unit||us>40*unit)return ERANGE;
	if(us<=10*unit)code=us/unit-1;
	else code=9+(us/unit-10)/5;
	if((r=i2c_smbus_read_byte_data(chip->bus.client,8,&old))!=0)return r;
	if((r=i2c_smbus_write_byte_data(chip->bus.client,8,(old&0xf0)|code))!=0)return r;
	chip->timeout_us=(code<10?code+1:10+(code-9)*5)*unit;
	return 0;
}

static int lm3644_strobe_get(led_device*led,bool*enable){
	lm3644*chip=led->private;
	uint8_t value;
	int r=i2c_smbus_read_byte_data(chip->bus.client,1,&value);
	if(!r)*enable=(value&0x0c)==0x0c;
	return r;
}

static int lm3644_strobe_set(led_device*led,bool enable){
	lm3644*chip=led->private;
	int r;
	if(enable&&chip->stopping)return ENODEV;
	if((r=lm3644_set(led,0))!=0)return r;
	if(!enable){cancel_delayed_work(&chip->timeout);return 0;}
	if((r=lm3644_flash_current(led,led->flash_brightness_ua))!=0)return r;
	if((r=lm3644_flash_timeout(led,led->flash_timeout_us))!=0)return r;
	if((r=i2c_smbus_write_byte_data(chip->bus.client,1,0x0f))!=0)return r;
	mod_delayed_work(system_wq,&chip->timeout,(chip->timeout_us+999)/1000);
	return 0;
}

void lm3644_timeout(work_struct*work){
	lm3644*chip=container_of(to_delayed_work(work),lm3644,timeout);
	mutex_lock_uninterruptible(&chip->led.lock);
	if(chip->led.flash_strobing&&!chip->stopping){
		if(!lm3644_strobe_set(&chip->led,false))chip->led.flash_strobing=false;
		else mod_delayed_work(system_wq,&chip->timeout,10);
	}
	mutex_unlock(&chip->led.lock);
}

static int lm3644_fault(led_device*led,unsigned*fault){
	lm3644*chip=led->private;
	uint8_t first,second;
	int r;
	if((r=i2c_smbus_read_byte_data(chip->bus.client,10,&first))!=0)return r;
	if((r=i2c_smbus_read_byte_data(chip->bus.client,11,&second))!=0)return r;
	*fault=0;
	if(first&1)*fault|=LED_FLASH_FAULT_TIMEOUT;
	if((first&BIT(1))||(second&BIT(1)))*fault|=LED_FLASH_FAULT_INPUT_VOLTAGE;
	if((first&BIT(2))||(second&1))*fault|=LED_FLASH_FAULT_OVER_TEMPERATURE;
	if(first&BIT(3))*fault|=LED_FLASH_FAULT_OVER_CURRENT;
	if((first&0x70)||(second&0x18))*fault|=LED_FLASH_FAULT_SHORT_CIRCUIT;
	return 0;
}

const led_flash_ops lm3644_flash_ops={
	.set_flash_brightness=lm3644_flash_current,.set_flash_timeout=lm3644_flash_timeout,
	.set_strobe=lm3644_strobe_set,.get_strobe=lm3644_strobe_get,.get_fault=lm3644_fault,
};

static int lm3644_gpio(device*dev,const char*name,gpio_desc**out,bool value){
	int r;
	errno=0;
	*out=gpiod_get_optional(dev,name,0);
	if(!*out)return errno;
	if((r=gpiod_request(*out,"lm3644"))!=0){gpiod_put(*out);*out=NULL;return r;}
	return gpiod_direction_output(*out,value);
}

static int lm3644_remove(device*dev){
	lm3644*chip=dev->data;
	int r;
	chip->stopping=true;
	cancel_delayed_work_sync(&chip->timeout);
	if(chip->led.registered&&(r=led_device_unregister(&chip->led))!=0)return r;
	if(chip->enable){
		if((r=gpiod_set_value(chip->enable,false))!=0)return r;
		gpiod_free(chip->enable);gpiod_put(chip->enable);chip->enable=NULL;
	}
	if(chip->torch){gpiod_free(chip->torch);gpiod_put(chip->torch);chip->torch=NULL;}
	if(chip->tx){gpiod_free(chip->tx);gpiod_put(chip->tx);chip->tx=NULL;}
	return chip->bus.client?i2c_device_release(&chip->bus):0;
}

static int lm3644_probe(device*dev){
	lm3644*chip=dev->data;
	uint8_t id;
	uint32_t value;
	int r,cleanup;
	INIT_DELAYED_WORK(&chip->timeout,lm3644_timeout);
	if((r=i2c_device_init(dev,&chip->bus))!=0)return r;
	r=pinctrl_select_state(dev,"lm3644_led_active");
	if(r&&r!=ENOENT)goto fail;
	if((r=lm3644_gpio(dev,"lm3644,hwen",&chip->enable,true))!=0)goto fail;
	if((r=lm3644_gpio(dev,"lm3644,torch",&chip->torch,false))!=0)goto fail;
	if((r=lm3644_gpio(dev,"lm3644,tx",&chip->tx,false))!=0)goto fail;
	usleep(1000);
	r=i2c_smbus_read_byte_data(chip->bus.client,12,&id);
	if(r){if(r==ENXIO||r==EREMOTEIO)r=ENODEV;goto fail;}
	if(id!=2&&id!=4){r=ENODEV;goto fail;}
	chip->tt=id==4;
	chip->led=(led_device){.name=dev->id,.dev=dev,.ops=&lm3644_ops,.private=chip,.max_brightness=128,
		.flash_ops=&lm3644_flash_ops,.flash_brightness_ua=100000,.flash_brightness_max_ua=1000000,
		.flash_timeout_us=chip->tt?40000:10000,.flash_timeout_max_us=chip->tt?1600000:400000};
	if(!of_read_u32(&dev->of,"flash-max-microamp",&value)){
		if(value<21800||value>2999950){r=ERANGE;goto fail;}
		chip->led.flash_brightness_max_ua=value;
		chip->led.flash_brightness_ua=MIN(chip->led.flash_brightness_ua,value);
	}
	if(!of_read_u32(&dev->of,"flash-max-timeout-us",&value)){
		if(value<chip->led.flash_timeout_us||value>chip->led.flash_timeout_max_us){r=ERANGE;goto fail;}
		chip->led.flash_timeout_max_us=value;
	}
	if((r=lm3644_set(&chip->led,0))!=0)goto fail;
	if((r=led_device_register(&chip->led))!=0)goto fail;
	return 0;
fail:
	cleanup=lm3644_remove(dev);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

static of_match lm3644_matches[]={{"leds-lm3644",NULL},{"ti,lm3644",NULL},{NULL,NULL}};
static driver lm3644_driver={
	.id="lm3644",.name="LM3644 flash LED",.type=DRIVER_GENERIC,
	.data_size=sizeof(lm3644),.probe=lm3644_probe,.remove=lm3644_remove,.of=lm3644_matches,
};
REGISTER_DRIVER(lm3644_driver);
