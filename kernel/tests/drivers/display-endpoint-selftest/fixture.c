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
static bool test_client_registered;

display_endpoint_fixture*display_endpoint_test_create_identity(
	const char*id,const char*connector_key,display_endpoint_role role,
	display_endpoint_scanout scanout
){
	display_endpoint_fixture*fixture=zalloc(sizeof(*fixture));
	int r=0;
	if(!fixture)return NULL;
	if(!test_client_registered){
		r=display_client_register(&test_client);
		if(r&&r!=EALREADY)goto fail;
		test_client_registered=true;
	}
	strlcpy(fixture->dev.id,id,sizeof(fixture->dev.id));
	fixture->dev.driver=&test_driver.driver;
	fixture->dev.data=&fixture->display;
	spinlock_init(&fixture->dev.lock);
	spinlock_init(&fixture->dev.tx_lock);
	fixture->tree=fixture->tree_storage;
	if(fdt_create_empty_tree(fixture->tree,sizeof(fixture->tree_storage)))goto fail;
	int bus=fdt_add_subnode(fixture->tree,0,"display-bus@2000");
	int node=fdt_add_subnode(fixture->tree,bus,"panel@1000");
	if(bus<0||node<0)goto fail;
	strlcpy(fixture->parent.id,"display-bus",sizeof(fixture->parent.id));
	fixture->parent.of=(of_node){.fdt=&fixture->tree,.node=bus};
	fixture->dev.parent=&fixture->parent;
	fixture->dev.of=(of_node){.fdt=&fixture->tree,.node=node};
	fixture->resource=(device_mem){.base=0x300000,.real=0x300000,.length=0x1000};
	fixture->dev.res=&fixture->resource;
	fixture->modes[0]=(display_mode){.id=0,.width=4,.height=4,.stride=16,.buffer_length=64,.format=FORMAT_BGRA8888};
	fixture->modes[1]=(display_mode){.id=1,.width=2,.height=2,.stride=8,.buffer_length=16,.format=FORMAT_RGBA8888};
	if((r=display_device_set_identity(&fixture->display,connector_key,role,scanout))!=0)
		goto fail;
	r=display_device_init(&fixture->display,&fixture->dev,fixture->pixels,sizeof(fixture->pixels),fixture->modes,2,0);
	if(r){
		goto fail;
	}
	return fixture;
fail:
	free(fixture);
	errno=r?:ENOMEM;
	return NULL;
}

display_endpoint_fixture*display_endpoint_test_create(const char*id){
	return display_endpoint_test_create_identity(id,NULL,
		DISPLAY_ENDPOINT_ROLE_UNKNOWN,DISPLAY_ENDPOINT_SCANOUT_UNKNOWN);
}

void display_endpoint_test_destroy(display_endpoint_fixture*fixture){
	if(!fixture)return;
	fixture->deny_remove=false;
	if(fixture->display.registered&&!display_endpoint_test_check(!display_device_unregister(&fixture->display),"unregister fixture before freeing hardware"))
		return;
	free(fixture);
}
