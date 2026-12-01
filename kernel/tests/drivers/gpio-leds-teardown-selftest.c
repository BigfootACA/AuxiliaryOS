/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A GPIO LED whose turn-off fails stays whole, and a second teardown finishes. */
#define TAG "gpio-leds-teardown-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/leds/gpio-leds-private.h"

#define LED_NAME "gpio-leds-teardown"

struct teardown_fixture{
	device gpio_dev,led_dev;
	gpio_chip chip;
	gpio_leds data;
	int off_error;
	unsigned offs;
	bool output,value;
};

static unsigned passed,failed;
static struct teardown_fixture*retained;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int line_set(gpio_chip*chip,unsigned offset,bool value){
	struct teardown_fixture*f=gpiochip_get_data(chip);
	(void)offset;
	if(!value){
		f->offs++;
		if(f->off_error)return f->off_error;
	}
	f->output=true,f->value=value;
	return 0;
}

static int line_get(gpio_chip*chip,unsigned offset){
	struct teardown_fixture*f=gpiochip_get_data(chip);
	(void)offset;
	return f->value;
}

static int line_input(gpio_chip*chip,unsigned offset){
	struct teardown_fixture*f=gpiochip_get_data(chip);
	(void)offset;
	f->output=false;
	return 0;
}

static int line_direction(gpio_chip*chip,unsigned offset){
	struct teardown_fixture*f=gpiochip_get_data(chip);
	(void)offset;
	return f->output?GPIO_DIRECTION_OUTPUT:GPIO_DIRECTION_INPUT;
}

static const gpio_ops line_ops={
	.get_direction=line_direction,.direction_input=line_input,
	.direction_output=line_set,.get=line_get,.set=line_set,
};

// one LED, lit, registered as gpio-leds probe leaves it
static int fixture_init(struct teardown_fixture*f){
	gpio_led*gpio;
	int r;
	strlcpy(f->gpio_dev.id,"gpio-leds-teardown-chip",sizeof(f->gpio_dev.id));
	strlcpy(f->led_dev.id,"gpio-leds-teardown",sizeof(f->led_dev.id));
	f->chip=(gpio_chip){
		.label="gpio-leds-teardown",.dev=&f->gpio_dev,.ops=&line_ops,
		.driver_data=f,.ngpio=1,.base=-1,
	};
	if((r=gpiochip_add(&f->chip))!=0)return r;
	if(!(f->data.leds=zalloc(sizeof(*f->data.leds))))return ENOMEM;
	f->data.dev=&f->led_dev;
	gpio=&f->data.leds[0];
	spinlock_init(&gpio->io_lock);
	if(!(gpio->name=strdup(LED_NAME)))return ENOMEM;
	if(!(gpio->gpio=gpio_to_desc(&f->chip,0,GPIO_ACTIVE_HIGH)))return errno?:EIO;
	if((r=gpiod_request(gpio->gpio,gpio->name))!=0)return r;
	if((r=gpiod_direction_output(gpio->gpio,true))!=0)return r;
	gpio->led=(led_device){
		.name=gpio->name,.dev=&f->led_dev,.ops=&gpio_led_ops,.private=gpio,
		.brightness=1,.max_brightness=1,.trigger=LED_TRIGGER_NONE,
	};
	if((r=led_device_register(&gpio->led))!=0)return r;
	gpio->registered=true;
	f->data.count=1;
	return 0;
}

static void teardown_cases(struct teardown_fixture*f){
	gpio_led*gpio=&f->data.leds[0];
	gpio_led*leds=f->data.leds;
	int r;
	f->off_error=EIO;
	r=gpio_leds_cleanup(&f->data,false);
	check(r==EIO&&f->offs>0,"a turn-off that fails fails the teardown");
	// otherwise the LED memory is gone: nothing below may read it
	if(!check(f->data.count==1&&f->data.leds==leds,"the LED stays counted"))return;
	check(gpio->registered&&gpio->led.registered,"the LED stays registered");
	check(gpio->gpio&&gpio->name&&!strcmp(gpio->name,LED_NAME),
		"its line and its name stay held");
	check(led_find_device(LED_NAME)==&gpio->led,"the core still finds the LED");
	check(f->data.notifier_registered,"the reboot force-off covers the LED left");
	check(led_set_brightness(&gpio->led,1)==0&&f->value,"the LED left still works");
	f->off_error=0;
	r=gpio_leds_cleanup(&f->data,false);
	check(r==0&&f->data.count==0&&!f->data.leds&&!f->data.notifier_registered,
		"a second teardown finishes and releases the LEDs");
	check(!led_find_device(LED_NAME)&&!f->value,"the LED is gone and off");
}

static int fixture_cleanup(struct teardown_fixture*f){
	int r;
	f->off_error=0;
	if((r=gpio_leds_cleanup(&f->data,false))!=0)return r;
	if(f->chip.registered&&(r=gpiochip_remove(&f->chip))!=0)return r;
	return 0;
}

static int gpio_leds_teardown_test(void){
	struct teardown_fixture*f;
	int r,cleanup;
	if(retained)return EBUSY;
	if(!(f=zalloc(sizeof(*f))))return ENOMEM;
	passed=failed=0;
	r=fixture_init(f);
	if(!r)teardown_cases(f);
	else log_error("GPIO LED fixture setup returned %s",strerror(r));
	if((cleanup=fixture_cleanup(f))!=0){
		log_error("GPIO LED fixture cleanup returned %s; kept",strerror(cleanup));
		retained=f;
		return cleanup;
	}
	free(f);
	log_info("GPIO LED teardown self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(gpio_leds_teardown,"gpio-leds-teardown",
	"a GPIO LED whose turn-off fails stays whole until a second teardown",
	gpio_leds_teardown_test,SELFTEST_DEFAULT);
