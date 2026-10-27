/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "screen-console-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/tty/serial.h>
#include<kernel/interaction/display/display.h>
#include<stdlib.h>
#include<string.h>

typedef struct screen_console_test{
	display_device display;
	device parent;
	display_mode mode;
	completion flushed;
	bool atomic;
	uint32_t pixels[320*240];
}screen_console_test;

static int screen_console_flush(device*dev,const area*dirty){
	screen_console_test*f=dev->data;
	(void)dirty;
	if(!irq_enabled()||cpu_get_current()->atomic_depth)
		__atomic_store_n(&f->atomic,true,__ATOMIC_RELEASE);
	complete(&f->flushed);
	return 0;
}

static const display_ops screen_console_ops={.flush=screen_console_flush};
static const display_driver screen_console_display={
	.driver={.id="screen-console-test-display",.name="Console test display",.type=DRIVER_DISPLAY},
	.ops=&screen_console_ops,
};

static int screen_console_selftest(void){
	screen_console_test*f=zalloc(sizeof(*f));
	const driver*drv=driver_find_by_id("screen-vconsole");
	device*console=NULL;
	unsigned passed=0,failed=0;
	bool initialized=false,probed=false;
	int r=0,cleanup;
	if(!f)return ENOMEM;
	#define check(c,m) do{if(c)passed++;else{failed++;log_error("FAIL: %s",m);}}while(0)
	if(!drv){r=ENODEV;goto out;}
	f->parent=(device){.driver=&screen_console_display.driver,.data=f,.status=DEVICE_STARTED};
	strcpy(f->parent.id,"screen-console-test-display");
	f->mode=(display_mode){.width=320,.height=240,.stride=1280,
		.buffer_length=sizeof(f->pixels),.format=FORMAT_RGBA8888};
	completion_init(&f->flushed,"console-test-flush");
	r=display_device_init_private(
		&f->display,&f->parent,f->pixels,sizeof(f->pixels),&f->mode,1,0
	);
	if(r)goto out;
	initialized=true;
	if(!(console=device_create_by_driver(drv))){r=ENOMEM;goto out;}
	console->parent=&f->parent;
	strcpy(console->id,"screen-console-test");
	if((r=drv->probe(console))!=0)goto out;
	probed=true;
	console->status=DEVICE_STARTED;
	log_info("testing console output under scheduler lock");
	sched_lock_acquire();
	ssize_t written=serial_print(console,"A");
	sched_lock_release();
	check(written==1,"accept console output with scheduler lock held and interrupts masked");
	check(!wait_for_completion_timeout(&f->flushed,3000),"render queued output in a worker");
	check(!__atomic_load_n(&f->atomic,__ATOMIC_ACQUIRE),"render with interrupts enabled and without serial spinlocks");
	check(serial_print(console,"pending output")==14,"queue output before removing its console");
out:
	if(probed){
		cleanup=drv->remove(console);
		check(!cleanup,"join the renderer before releasing its display");
		if(cleanup)return cleanup;
	}
	if(console){free(console->data);free(console);}
	if(initialized&&(cleanup=display_device_unregister(&f->display))!=0)return cleanup;
	free(f);
	log_info("screen console self test: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
	#undef check
}

REGISTER_DRIVER_SELFTEST(screen_console,"screen-console","Deferred framebuffer console",screen_console_selftest,SELFTEST_DEFAULT);
