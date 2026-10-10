/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-endpoint-test"
#include"display-endpoint-fixture.h"

static int set_mode(device*dev,const display_mode*mode){
	(void)mode;
	display_endpoint_fixture*fixture=container_of(dev->data,display_endpoint_fixture,display);
	fixture->mode_calls++;
	return fixture->fail_mode?EIO:0;
}

static int flush(device*dev,const area*dirty){
	display_endpoint_fixture*fixture=container_of(dev->data,display_endpoint_fixture,display);
	fixture->flush_calls++;
	fixture->flushed=*dirty;
	return 0;
}

static const display_ops test_ops={.set_mode=set_mode,.flush=flush};
static display_driver test_driver={
	.driver={
		.id="display-endpoint-test",
		.name="Display endpoint fixture",
		.type=DRIVER_DISPLAY,
	},
	.ops=&test_ops,
};

static int added(device*dev){
	(void)dev;
	return 0;
}

static int removed(device*dev){
	if(dev->driver!=&test_driver.driver)return ENODEV;
	display_endpoint_fixture*fixture=container_of(dev->data,display_endpoint_fixture,display);
	return fixture->deny_remove?EBUSY:0;
}

static display_client test_client={.added=added,.removed=removed};

display_endpoint_fixture*display_endpoint_test_create(const char*id){
	display_endpoint_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture)return NULL;
	strlcpy(fixture->dev.id,id,sizeof(fixture->dev.id));
	fixture->dev.driver=&test_driver.driver;
	fixture->dev.data=&fixture->display;
	fixture->dev.status=DEVICE_STARTED;
	spinlock_init(&fixture->dev.lock);
	spinlock_init(&fixture->dev.tx_lock);
	fixture->modes[0]=(display_mode){.id=0,.width=4,.height=4,.stride=16,.buffer_length=64,.format=FORMAT_BGRA8888};
	fixture->modes[1]=(display_mode){.id=1,.width=2,.height=2,.stride=8,.buffer_length=16,.format=FORMAT_RGBA8888};
	int r=display_device_init(&fixture->display,&fixture->dev,fixture->pixels,sizeof(fixture->pixels),fixture->modes,2,0);
	if(r){
		free(fixture);
		errno=r;
		return NULL;
	}
	return fixture;
}

void display_endpoint_test_destroy(display_endpoint_fixture*fixture){
	if(!fixture)return;
	fixture->deny_remove=false;
	if(fixture->display.registered&&!display_endpoint_test_check(!display_device_unregister(&fixture->display),"unregister fixture before freeing hardware"))
		return;
	free(fixture);
}

static void fixture_init(void){
	int r=display_client_register(&test_client);
	if(r&&r!=EALREADY)log_warn("fixture display client registration failed: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(fixture_init);
