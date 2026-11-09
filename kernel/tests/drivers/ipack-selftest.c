// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "ipack-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/ipack.h>
#include<kernel/tests/selftest.h>

static int ipack_remove_fail(ipack_device*dev){
	(void)dev;
	return EBUSY;
}

static int ipack_remove_ok(ipack_device*dev){
	(void)dev;
	return 0;
}

static ipack_driver ipack_test_driver={.remove=ipack_remove_fail};
static ipack_driver ipack_test_driver_ok={.remove=ipack_remove_ok};

static int ipack_selftest(void){
	ipack_bus bus={0};
	ipack_device*dev=zalloc(sizeof(*dev));
	int r;
	if(!dev)return ENOMEM;
	dev->bus=&bus;
	dev->driver=&ipack_test_driver;
	bus.devices=dev;
	if((r=ipack_device_destroy(dev))!=EBUSY||bus.devices!=dev){
		log_error("FAIL: retain IPack device after remove failure");
		return EIO;
	}
	dev->driver=&ipack_test_driver_ok;
	if((r=ipack_device_destroy(dev))!=0||bus.devices){
		log_error("FAIL: release IPack device after remove retry");
		return r?:EIO;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(ipack,"ipack","IPack remove retry",ipack_selftest,SELFTEST_DEFAULT);
