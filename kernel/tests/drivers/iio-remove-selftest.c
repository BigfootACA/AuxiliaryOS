/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A device registered while another is being removed stays registered
 */

#define TAG "iio-remove-test"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/sensors/iio.h>
#include<kernel/tests/selftest.h>

static int read_raw(iio_device*device,const iio_channel*channel,int*value,int*value2,long mask){
	(void)device,(void)channel,(void)value,(void)value2,(void)mask;
	return ENOTSUP;
}

static const iio_info info={.read_raw=read_raw};
static const iio_channel channel={0};
static iio_device leaving={.name="iio-remove-leaving",.info=&info,.channels=&channel,.num_channels=1};
static iio_device coming={.name="iio-remove-coming",.info=&info,.channels=&channel,.num_channels=1};
static int came;

/* Runs where the removal holds no lock. */
static void arrive(void){
	iio_selftest_unregister_window=NULL;
	came=iio_device_register(&coming);
}

static int iio_remove_selftest(void){
	int removed,again;
	leaving.dev=zalloc(sizeof(*leaving.dev));
	coming.dev=zalloc(sizeof(*coming.dev));
	if(!leaving.dev||!coming.dev||iio_device_register(&leaving)){
		free(leaving.dev),free(coming.dev);
		return ENOMEM;
	}
	came=EINVAL;
	iio_selftest_unregister_window=arrive;
	removed=iio_device_unregister(&leaving);
	iio_selftest_unregister_window=NULL;
	again=came?came:iio_device_unregister(&coming);
	free(leaving.dev),free(coming.dev);
	if(removed||came||again){
		log_error("FAIL: a device that arrived during a removal is lost: %d %d %d",removed,came,again);
		return EIO;
	}
	log_info("iio removal self test: 0 failed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(iio_remove,"iio-remove","IIO removal against a concurrent registration",
	iio_remove_selftest,SELFTEST_DEFAULT);
