/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-console-test"
#include<kernel/core/cmdline.h>
#include<kernel/interaction/display/display.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/tty/tty.h>
#include<kernel/tty/tty-stream.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include"../../drivers/interaction/display/core/display/endpoint-private.h"
#include"../../tty/core/tty-private.h"
#include<kernel/fs/devtmpfs.h>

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

static const char*const handover_names[]={"console","tty0","tty"};

/* The backend that serves all of the console's names, or NULL. */
static device*handover_console(void){
	device*console=NULL,*backend;
	for(size_t i=0;i<ARRAY_SIZE(handover_names);i++){
		if(!tty_endpoint_find(handover_names[i],&backend)||!backend)return NULL;
		if(i&&backend!=console)return NULL;
		console=backend;
	}
	return console;
}

static bool handover_unnamed(void){
	device*backend;
	for(size_t i=0;i<ARRAY_SIZE(handover_names);i++)
		if(tty_endpoint_find(handover_names[i],&backend))return false;
	return true;
}

/* A receiver that was just started winds down briefly. */
static int handover_remove_tty(device*backend){
	int r;
	for(unsigned tries=0;(r=tty_unregister_backend(backend))==EBUSY&&tries<200U;tries++)task_msleep(5);
	return r;
}

static bool handover_request(const char*backend){
	size_t written=0,total=0;
	tty_record*records;
	char line[TTY_STREAM_NAME_MAX+16];
	bool found=false;
	if(tty_inventory_snapshot(NULL,0,&written,&total)||!total)return false;
	if(!(records=calloc(total,sizeof(*records))))return false;
	if(!tty_inventory_snapshot(records,total,&written,&total))for(size_t i=0;i<written&&!found;i++){
		bool alias=false;
		for(size_t n=0;n<ARRAY_SIZE(handover_names);n++)
			if(!strcmp(records[i].name,handover_names[n]))alias=true;
		if(alias||strcmp(records[i].backend_name,backend))continue;
		snprintf(line,sizeof(line),"console=%s",records[i].name);
		cmdline_set(line,0);
		found=true;
	}
	free(records);
	return found;
}

/* Loses its port as soon as it is given a name, as when its receiver ends then. */
static device*handover_victim;

static void handover_inventory_changed(uint64_t generation){
	device*victim=__atomic_load_n(&handover_victim,__ATOMIC_ACQUIRE),*backend;
	(void)generation;
	if(!victim||!tty_endpoint_find("console",&backend)||backend!=victim)return;
	tty_port*port=console_tty_port(victim);
	if(!port)return;
	spinlock_lock(&port->lock);
	port->disconnected=true;
	spinlock_unlock(&port->lock);
}

REGISTER_TTY_OBSERVER(console_handover_test,handover_inventory_changed);

/*
 * Takes the real console's tty away and brings it back, which renumbers it:
 * only for a boot that runs nothing else.
 */
static int console_handover_selftest(void){
	static const display_mode mode={
		.width=128,.height=128,.stride=512,.buffer_length=65536,.format=FORMAT_BGRA8888,
	};
	static const file_operations foreign_ops={0};
	static char saved[8192];
	static display_device display[2];
	device dev[2]={
		{.id="console-handover-a",.driver=&console_test_driver.driver,.data=&display[0],.status=DEVICE_STARTED},
		{.id="console-handover-b",.driver=&console_test_driver.driver,.data=&display[1],.status=DEVICE_STARTED},
	};
	void*pixels[2]={zalloc(mode.buffer_length),zalloc(mode.buffer_length)};
	device*real,*child[2]={0};
	file*held=NULL;
	size_t got=0;
	char byte;
	bool foreign=false;
	int passed=0,failed=0,r=0;
	#define check(_condition,_message) do{ \
		if(_condition)passed++; \
		else failed++,log_error("FAIL: %s",_message); \
	}while(0)
	#define attach(_index) display_device_init( \
		&display[_index],&dev[_index],pixels[_index],mode.buffer_length,&mode,1,0)
	memzero(display,sizeof(display));
	cmdline_copy(saved,sizeof(saved));
	if(!pixels[0]||!pixels[1]){r=ENOMEM;goto out;}
	for(unsigned i=0;i<2;i++){
		spinlock_init(&dev[i].lock);
		spinlock_init(&dev[i].tx_lock);
	}
	if((r=tty_init())!=0)goto out;
	real=handover_console();
	check(real,"the boot console has every name");
	if(!real)goto out;
	check(!attach(0)&&console_children(&dev[0],&child[0])==1,"attach a second console");
	check(handover_console()==real,"a second console takes no name from the first");
	check(!file_open(NULL,&held,"/dev/console",FILE_READ),"open the console");
	check(!handover_remove_tty(real),"remove the boot console's tty");
	check(child[0]&&handover_console()==child[0],"the names move to the console that is left");
	if(held){
		check(file_poll(held,NULL)&POLLHUP,"a handle on the removed console hangs up");
		check(file_read(held,&byte,1,&got)==ENODEV,"a read of the removed console fails at once");
		(void)file_close(held);
	}

	/* As a display driver takes over from the boot framebuffer. */
	check(!display_device_unregister(&display[0])&&handover_unnamed(),"the last console takes the names with it");
	check(!attach(0)&&handover_console(),"the names return with the next console");
	check(handover_console()==real,"the boot console is preferred to a display's");

	/* One name cannot be had: the others work, and it joins them once it is free. */
	check(!handover_remove_tty(real)&&!display_device_unregister(&display[0])&&handover_unnamed(),
		"remove both consoles");
	check(!tty_populate_backend(real)&&handover_console()==real,"a port populated alone takes the free names");
	check(!handover_remove_tty(real)&&handover_unnamed(),"remove that port again");
	foreign=!devfs_register("tty0",FILE_CHAR,makedev(4,0),0600,&foreign_ops,NULL);
	check(foreign,"occupy one of the names");
	check(!attach(0)&&console_children(&dev[0],NULL)==1,"a display keeps its console while a name is taken");
	check(!tty_populate(),"a name that is taken does not fail the tty population");
	device*partial=NULL;
	check(tty_endpoint_find("console",&partial)&&partial==real,"the names that can be had are not lost");
	if(foreign)check(!devfs_unregister("tty0",FILE_CHAR,makedev(4,0)),"free the name");
	if(display[0].registered)(void)display_device_unregister(&display[0]);
	check(!attach(0)&&handover_console()==real,"the missing name joins the others");

	child[0]=child[1]=NULL;
	check(console_children(&dev[0],&child[0])==1&&!handover_remove_tty(real)&&
		handover_console()==child[0],"leave the console to a display");
	check(!attach(1)&&console_children(&dev[1],&child[1])==1&&console_tty_port(real)&&
		handover_console()==child[0],"names in use stay where they are when better ports arrive");
	check(child[1]&&handover_request(child[1]->id),"ask for the second display by console=");
	check(!display_device_unregister(&display[0])&&handover_console()==child[1],
		"console= decides who takes the names over");
	cmdline_set(saved,0);
	check(!display_device_unregister(&display[1])&&handover_console()==real,
		"the boot console has every name again");

	/* The first choice goes away between two of its names: the next one gets the rest. */
	child[0]=child[1]=NULL;
	check(!attach(0)&&!attach(1)&&console_children(&dev[0],&child[0])==1&&
		console_children(&dev[1],&child[1])==1&&handover_console()==real,"attach both displays again");
	__atomic_store_n(&handover_victim,child[0],__ATOMIC_RELEASE);
	check(!handover_remove_tty(real),"remove the boot console while the next one goes away");
	__atomic_store_n(&handover_victim,NULL,__ATOMIC_RELEASE);
	device*rest[2]={0};
	check(child[1]&&tty_endpoint_find("tty0",&rest[0])&&rest[0]==child[1]&&
		tty_endpoint_find("tty",&rest[1])&&rest[1]==child[1],"another console gets the names that are left");
	check(!display_device_unregister(&display[0])&&child[1]&&handover_console()==child[1],
		"the last name follows once the lost port is removed");

	/* A name on a port that is no console does not make it one. */
	if(child[1]){
		child[1]->features.console=false;
		check(!handover_remove_tty(child[1])&&handover_unnamed(),"a port that is no console gets no name");
		check(!tty_register_port_mode("tty0",4,0,child[1],0660),"name a port that is no console");
		device*others[3]={0};
		check(!tty_populate(),"populate the boot console again");
		for(size_t i=0;i<ARRAY_SIZE(handover_names);i++)(void)tty_endpoint_find(handover_names[i],&others[i]);
		check(others[0]==real&&others[2]==real,"the other names go to a real console");
		check(others[1]==child[1],"the name in use stays");
	}
	check(!display_device_unregister(&display[1])&&handover_console()==real,"the boot console ends with every name");
out:
	__atomic_store_n(&handover_victim,NULL,__ATOMIC_RELEASE);
	cmdline_set(saved,0);
	for(unsigned i=0;i<2;i++){
		if(display[i].registered)(void)display_device_unregister(&display[i]);
		free(pixels[i]);
	}
	log_info("console handover self test done: %d passed, %d failed",passed,failed);
	#undef attach
	#undef check
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(console_handover,"console-handover","the console's names follow a console that is left",
	console_handover_selftest,SELFTEST_EXPLICIT);
