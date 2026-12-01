/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A PCA9552 probe that fails and cannot unwind stays bound until a teardown finishes it. */
#define TAG "pca9552-teardown-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/connections/i2c.h>
#include<kernel/interaction/led.h>
#include<kernel/tests/selftest.h>

#define CHIP_ADDR 0x60

struct teardown_fixture{
	i2c_adapter adapter;
	i2c_client client;
	device bus_dev,dummy_dev;
	led_device dummy;
	uint8_t regs[32];
	unsigned position;
	int write_error;
};

static unsigned passed,failed;
static struct teardown_fixture*retained;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

// reads always work; writes fail while write_error is set
static int chip_transfer(i2c_adapter*adapter,i2c_msg*messages,int count,int*done){
	struct teardown_fixture*f=adapter->algo_data;
	*done=0;
	for(int i=0;i<count;i++){
		i2c_msg*m=&messages[i];
		if(m->addr!=CHIP_ADDR)return ENXIO;
		if(m->flags&I2C_M_RD){
			for(unsigned j=0;j<m->len;j++)m->buf[j]=f->regs[f->position++%sizeof(f->regs)];
		}else if(m->len){
			f->position=m->buf[0]%sizeof(f->regs);
			if(m->len>1&&f->write_error)return f->write_error;
			for(unsigned j=1;j<m->len;j++)f->regs[f->position++%sizeof(f->regs)]=m->buf[j];
		}
	}
	*done=count;
	return 0;
}

static uint32_t chip_functions(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C;
}

static const i2c_algorithm chip_ops={.master_xfer=chip_transfer,.functionality=chip_functions};

static int dummy_set(led_device*led,unsigned brightness){
	(void)led;(void)brightness;
	return 0;
}

static const led_ops dummy_ops={.set_brightness=dummy_set};

static bool chip_leds(unsigned count){
	static const char*const names[]={"pca9552:0","pca9552:1","pca9552:2"};
	for(unsigned i=0;i<count&&i<ARRAY_SIZE(names);i++)
		if(!led_find_device(names[i]))return false;
	return true;
}

static void teardown_cases(struct teardown_fixture*f){
	int r;
	/* LED 3's name is taken, and LEDs 0-2 cannot be turned off */
	strlcpy(f->dummy_dev.id,"pca9552-teardown-dummy",sizeof(f->dummy_dev.id));
	f->dummy=(led_device){.name="pca9552:3",.dev=&f->dummy_dev,.ops=&dummy_ops,.max_brightness=1};
	if(!check(led_device_register(&f->dummy)==0,"register the LED that takes pca9552:3"))return;
	f->write_error=EIO;
	f->client=(i2c_client){.adapter=&f->adapter,.addr=CHIP_ADDR};
	strlcpy(f->client.name,"pca9552",sizeof(f->client.name));
	if(!check(i2c_register_client(&f->client)==0,"register the PCA9552 client"))return;
	check(f->client.driver&&f->client.data,"a probe that cannot unwind stays bound");
	check(chip_leds(3)&&led_find_device("pca9552:3")==&f->dummy,"the LEDs it could not unregister stay");
	r=i2c_del_adapter(&f->adapter);
	check(r!=0&&f->adapter.registered&&f->client.driver&&chip_leds(3),
		"an adapter teardown that cannot turn the LEDs off is refused");
	f->write_error=0;
	r=i2c_del_adapter(&f->adapter);
	check(r==0&&!f->adapter.registered,"a second adapter teardown finishes");
	check(!led_find_device("pca9552:0")&&!led_find_device("pca9552:2"),
		"the teardown removed the LEDs first");
}

static int fixture_cleanup(struct teardown_fixture*f){
	int r;
	f->write_error=0;
	if(f->adapter.registered&&(r=i2c_del_adapter(&f->adapter))!=0)return r;
	if(chip_leds(1))return EBUSY;	// the chip's LEDs still point into this fixture
	if(f->dummy.registered&&(r=led_device_unregister(&f->dummy))!=0)return r;
	return 0;
}

static int pca9552_teardown_test(void){
	struct teardown_fixture*f;
	int r,cleanup;
	if(retained)return EBUSY;
	if(!(f=zalloc(sizeof(*f))))return ENOMEM;
	passed=failed=0;
	strlcpy(f->bus_dev.id,"pca9552-teardown-bus",sizeof(f->bus_dev.id));
	f->adapter=(i2c_adapter){.nr=-1,.algo=&chip_ops,.algo_data=f,.dev=&f->bus_dev};
	strlcpy(f->adapter.name,"pca9552-teardown-i2c",sizeof(f->adapter.name));
	if((r=i2c_add_adapter(&f->adapter))==0)teardown_cases(f);
	else log_error("PCA9552 fixture adapter returned %s",strerror(r));
	if((cleanup=fixture_cleanup(f))!=0){
		log_error("PCA9552 fixture cleanup returned %s; kept",strerror(cleanup));
		retained=f;
		return cleanup;
	}
	free(f);
	log_info("PCA9552 teardown self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pca9552_teardown,"pca9552-teardown",
	"a PCA9552 probe that cannot unwind stays bound until a teardown finishes it",
	pca9552_teardown_test,SELFTEST_DEFAULT);
