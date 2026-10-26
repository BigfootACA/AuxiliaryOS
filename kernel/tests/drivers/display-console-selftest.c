/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-console-test"
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>

static const display_ops console_test_ops={0};
static display_driver console_test_driver={
	.driver={.id="display-console-test",.type=DRIVER_DISPLAY,.features={.console=true}},
	.ops=&console_test_ops,
};

static int display_console_selftest(void){
	static const display_mode mode={
		.width=128,.height=128,.stride=512,.buffer_length=65536,.format=FORMAT_BGRA8888,
	};
	display_device display={0};
	device dev={.id="display-console-test",.driver=&console_test_driver.driver,.data=&display,.status=DEVICE_STARTED};
	void*pixels=zalloc(mode.buffer_length);
	device*child=NULL;
	list_ext*entry;
	int passed=0,failed=0,r;
	#define check(_condition,_message) do{ \
		if(_condition)passed++; \
		else failed++,log_error("FAIL: %s",_message); \
	}while(0)
	if(!pixels)return ENOMEM;
	spinlock_init(&dev.lock);
	spinlock_init(&dev.tx_lock);
	r=display_device_init(&display,&dev,pixels,mode.buffer_length,&mode,1,0);
	check(!r,"register an output after its parent probe completes");
	if(r)goto out;
	if((entry=list_first_ext(dev.children)))child=LIST_DATA(entry,device*);
	check(child&&child->driver==driver_find_by_id("screen-vconsole")&&child->status==DEVICE_STARTED,
		"attach and start the late output's console");
	check(atomic_read(&display.screen_references)>0,"the console retains its screen while attached");
	r=display_device_unregister(&display);
	check(!r&&!dev.children&&!atomic_read(&display.screen_references),
		"detach the console and release its screen before removing the output");
out:
	free(pixels);
	log_info("display console self test done: %d passed, %d failed",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(display_console,"display-console","late display console lifetime",display_console_selftest,SELFTEST_DEFAULT);
