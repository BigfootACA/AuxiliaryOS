/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-console-test"
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>
#include<kernel/tty/tty.h>
#include<kernel/tty/tty-stream.h>
#include<stdlib.h>
#include<string.h>
#include"../../drivers/interaction/display/core/display/endpoint-private.h"
#include"../../tty/core/tty-private.h"

static const display_ops console_test_ops={0};
static display_driver console_test_driver={
	.driver={.id="display-console-test",.type=DRIVER_DISPLAY,.features={.console=true}},
	.ops=&console_test_ops,
};

static display_driver console_no_backend_driver={
	.driver={.id="display-console-no-backend",.type=DRIVER_DISPLAY},
	.ops=&console_test_ops,
};

static const driver console_collision_driver={
	.id="display-console-collision",
	.name="Display console collision",
	.type=DRIVER_GENERIC,
};

static unsigned console_children(device*parent,device**first){
	unsigned count=0;
	list_ext*entry;
	if(first)*first=NULL;
	if(unlikely(!parent))return 0;
	spinlock_lock(&parent->lock);
	for(entry=list_first_ext(parent->children);entry;entry=list_next_ext(entry)){
		device*child=LIST_DATA(entry,device*);
		if(!child||!child->driver||strcmp(child->driver->id,"screen-vconsole"))continue;
		if(first&&!*first)*first=child;
		count++;
	}
	spinlock_unlock(&parent->lock);
	return count;
}

static bool console_tty_connected(const char*backend){
	size_t written=0,total=0;
	tty_record*records;
	bool connected=false;
	if(!backend||tty_inventory_snapshot(NULL,0,&written,&total)||!total)return false;
	if(!(records=calloc(total,sizeof(*records))))return true;
	if(!tty_inventory_snapshot(records,total,&written,&total))
		for(size_t i=0;i<written;i++)
			if(!strcmp(records[i].backend_name,backend)&&records[i].connected)connected=true;
	free(records);
	return connected;
}

static tty_port*console_tty_port(device*backend){
	tty_port*port=NULL;
	list*entry;
	spinlock_lock(&tty_ports_lock);
	for(entry=list_first(tty_ports);entry;entry=list_next(entry)){
		tty_port*at=container_of(entry,tty_port,node);
		if(at->backend==backend){
			port=at;
			break;
		}
	}
	spinlock_unlock(&tty_ports_lock);
	return port;
}

static bool console_tty_hold(device*backend){
	device*held=NULL;
	tty_port*port=console_tty_port(backend);
	return port&&!tty_backend_enter(port,&held);
}

static bool console_tty_release(device*backend){
	tty_port*port=console_tty_port(backend);
	if(!port)return false;
	tty_backend_exit(port);
	return true;
}

static int display_console_selftest(void){
	static const display_mode mode={
		.width=128,.height=128,.stride=512,.buffer_length=65536,.format=FORMAT_BGRA8888,
	};
	static const display_mode small_mode={
		.width=32,.height=64,.stride=128,.buffer_length=8192,.format=FORMAT_BGRA8888,
	};
	static display_device display,small,missing;
	device dev={.id="display-console-test",.driver=&console_test_driver.driver,.data=&display,.status=DEVICE_STARTED};
	device small_dev={.id="display-console-small",.driver=&console_test_driver.driver,.data=&small,.status=DEVICE_STARTED};
	device missing_dev={
		.id="display-console-no-backend",.driver=&console_no_backend_driver.driver,
		.data=&missing,.status=DEVICE_STARTED,
	};
	void*pixels=zalloc(mode.buffer_length),*small_pixels=zalloc(small_mode.buffer_length);
	device*collision=NULL,*child=NULL;
	char child_id[64]={0};
	area dirty={{0,0},{1,1}};
	int passed=0,failed=0,r;
	memzero(&display,sizeof(display));
	memzero(&small,sizeof(small));
	memzero(&missing,sizeof(missing));
	#define check(_condition,_message) do{ \
		if(_condition)passed++; \
		else failed++,log_error("FAIL: %s",_message); \
	}while(0)
	if(!pixels||!small_pixels){r=ENOMEM;goto out;}
	spinlock_init(&dev.lock);
	spinlock_init(&dev.tx_lock);
	spinlock_init(&small_dev.lock);
	spinlock_init(&small_dev.tx_lock);
	spinlock_init(&missing_dev.lock);
	spinlock_init(&missing_dev.tx_lock);
	if((r=tty_init())!=0)goto out;
	collision=device_create_by_driver(&console_collision_driver);
	if(collision){
		strlcpy(collision->id,"console0",sizeof(collision->id));
		if(device_register(drv_system,collision)!=0){
			free(collision);
			collision=NULL;
		}
	}
	r=display_device_init(&display,&dev,pixels,mode.buffer_length,&mode,1,0);
	check(!r,"register an output after its parent probe completes");
	if(r)goto out;
	check(console_children(&dev,&child)==1,"attach exactly one console to a late output");
	if(child)strlcpy(child_id,child->id,sizeof(child_id));
	check(child&&child->driver==driver_find_by_id("screen-vconsole")&&child->status==DEVICE_STARTED,
		"start the late output's console");
	check(strcmp(child_id,"console0"),"skip a colliding console device ID");
	check(atomic_read(&display.screen_references)>0,"the console retains its screen while attached");
	check(console_tty_connected(child_id),"publish tty endpoints for the attached console");
	check(child&&console_tty_hold(child),
		"hold an in-flight TTY reference on the console backend");
	r=display_device_unregister(&display);
	check(r==EBUSY&&display.registered&&display.dev==&dev&&!display.unregistering,
		"return cleanup EBUSY and keep the output registered");
	check(child&&console_children(&dev,NULL)==1&&device_find_by_id(child_id)==child&&
		child->status==DEVICE_STARTED&&console_tty_port(child),
		"retain the live console backend after cleanup refuses removal");
	check(atomic_read(&display.screen_references)>0,
		"retain the console's screen after cleanup refuses removal");
	check(console_tty_release(child),"release the in-flight TTY reference");
	check(!display_endpoint_suspend(display.endpoint),
		"suspend the output endpoint before retrying removal");
	check(display_endpoint_refresh(display.endpoint,&dirty)==ENODEV,
		"reject endpoint access while the output is suspended");
	r=display_device_unregister(&display);
	check(!r&&!console_children(&dev,NULL)&&!atomic_read(&display.screen_references),
		"detach the console and release its screen from a suspended endpoint");
	check(!console_tty_connected(child_id),"disconnect the console tty before freeing its device");
	check(!collision||device_find_by_id(collision->id)==collision,"leave unrelated child devices alone");
	if(collision&&collision->parent&&!device_unregister(collision)){
		free(collision);
		collision=NULL;
	}
	r=display_device_init(&missing,&missing_dev,pixels,mode.buffer_length,&mode,1,0);
	check(!r,"register an output without a console backend");
	if(!r){
		check(console_populate_one(&missing_dev,NULL)==ENOTSUP,
			"report a missing console backend");
		check(!console_children(&missing_dev,NULL),
			"leave an output unchanged when its console backend is missing");
		r=display_device_unregister(&missing);
		check(!r,"remove an output without a console backend");
	}
	r=display_device_init(&small,&small_dev,small_pixels,small_mode.buffer_length,&small_mode,1,0);
	check(!r,"publish an output whose console child probe fails");
	check(!console_children(&small_dev,NULL),
		"roll back a console whose child probe fails");
	if(small.registered){
		int cleanup=display_device_unregister(&small);
		if(!r&&cleanup)r=cleanup;
	}
out:
	if(display.registered)(void)display_device_unregister(&display);
	if(small.registered)(void)display_device_unregister(&small);
	if(missing.registered)(void)display_device_unregister(&missing);
	if(collision&&collision->parent&&!device_unregister(collision)){
		free(collision);
		collision=NULL;
	}
	free(collision);
	free(small_pixels);
	free(pixels);
	log_info("display console self test done: %d passed, %d failed",passed,failed);
	#undef check
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(display_console,"display-console","late display console lifetime",display_console_selftest,SELFTEST_DEFAULT);
