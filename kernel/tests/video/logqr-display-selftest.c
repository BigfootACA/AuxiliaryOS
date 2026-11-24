/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "logqr-display-selftest"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>
#include<stdlib.h>
#include"../../drivers/interaction/display/core/display/endpoint-private.h"
#include"../../video/logqr/logqr-private.h"

#define WIDTH 480U
#define HEIGHT 480U
#define STRIDE (WIDTH*4U)
#define LENGTH (STRIDE*HEIGHT)

static const display_mode mode={
	.width=WIDTH,
	.height=HEIGHT,
	.stride=STRIDE,
	.buffer_length=LENGTH,
	.format=FORMAT_BGRA8888,
};
typedef struct output_fixture{
	display_device display;
	device dev;
	uint8_t*pixels;
	struct output_fixture*withdraw_on_release;
	struct output_fixture*previous_output;
	task*handoff_task;
	int withdrawal;
	bool saw_claimed_previous;
	bool publish_later;
}output_fixture;

static int output_publish(output_fixture*out){
	if(out->dev.features.early)
		return display_device_init_private(&out->display,&out->dev,out->pixels,LENGTH,&mode,1,0);
	return display_device_init(&out->display,&out->dev,out->pixels,LENGTH,&mode,1,0);
}

static int output_probe(device*dev){
	output_fixture*out=dev->data;
	if(out->publish_later)return 0;
	return output_publish(out);
}

static int output_remove(device*dev){
	output_fixture*out=dev->data;
	return display_device_unregister(&out->display);
}

static int output_flush(device*dev,const area*dirty){
	output_fixture*out=dev->data;
	(void)dirty;
	if(display_console_claim_owner(dev)){
		output_fixture*previous=out->previous_output;
		if(previous&&(display_console_claim_owner(&previous->dev)||display_layer_count(&previous->dev)))
			out->saw_claimed_previous=true;
	}else if(task_current()==__atomic_load_n(&out->handoff_task,__ATOMIC_ACQUIRE)){
		output_fixture*gone=__atomic_exchange_n(&out->withdraw_on_release,NULL,__ATOMIC_ACQ_REL);
		if(gone)out->withdrawal=display_endpoint_suspend(gone->display.endpoint);
	}
	return 0;
}

static const display_ops ops={.flush=output_flush};
static const display_driver driver_fixture={
	.driver={
		.id="logqr-display-fixture",
		.name="Logqr display fixture",
		.type=DRIVER_DISPLAY,
		.probe=output_probe,
		.remove=output_remove,
	},
	.ops=&ops,
};

static int output_init(output_fixture*out,const char*id,bool early){
	int r;
	if(!(out->pixels=zalloc(LENGTH)))return ENOMEM;
	out->dev.driver=&driver_fixture.driver;
	out->dev.data=&out->display;
	out->dev.features.early=early;
	strlcpy(out->dev.id,id,sizeof(out->dev.id));
	if((r=device_register(drv_system,&out->dev)))return r;
	if((r=driver_call_probe(&out->dev)))return r;
	if(out->publish_later)return output_publish(out);
	return 0;
}

static int output_fini(output_fixture*out){
	int r;
	if(out->display.registered&&(r=display_device_unregister(&out->display)))return r;
	if(out->dev.parent){
		out->dev.status=DEVICE_STOPPED;
		if((r=device_unregister(&out->dev)))return r;
	}
	free(out->pixels);
	return 0;
}

static bool has_finder(const output_fixture*out){
	uint8_t black[4],white[4];
	if(color_gen_pixel(mode.format,color_black,black)||color_gen_pixel(mode.format,color_white,white))return false;
	/* Top-left QR finder: a black rim, a white ring, and a black 3x3 center. */
	for(unsigned y=0;y<7;y++)for(unsigned x=0;x<7;x++){
		bool ring=x==1||x==5||y==1||y==5;
		bool edge=x==0||x==6||y==0||y==6;
		const uint8_t*pixel=out->pixels+(39U+y*3U)*STRIDE+(65U+x*3U)*4U;
		if(memcmp(pixel,ring&&!edge?white:black,4))return false;
	}
	return true;
}

static bool stream_advanced(logqr_test_progress before){
	logqr_test_progress after=logqr_test_get_progress();
	return after.id==before.id&&after.next==before.next+1&&after.frames==before.frames+1;
}

static int logqr_display_selftest(void){
	output_fixture*boot=zalloc(sizeof(*boot)),*native=zalloc(sizeof(*native)),*gone=zalloc(sizeof(*gone));
	logqr_test_progress before;
	unsigned passed=0,failed=0;
	int r=ENOMEM,cleanup;
	bool entered=false;
	if(!boot||!native||!gone)goto out;
	#define check(ok,message) do{ \
		if(ok)passed++; \
		else{failed++;log_error("FAIL: %s",message);} \
	}while(0)
	r=logqr_test_enter();
	check(r==ENOENT,"headless logqr returns ENOENT");
	if(!r&&(r=logqr_test_exit()))goto out;
	if((r=output_init(boot,"logqr-boot-output",true)))goto out;
	if((r=console_populate_one(&boot->dev,driver_find_by_id("screen-vconsole"))))goto out;
	/* Keep the real console running while its backing device is not started. */
	boot->dev.status=DEVICE_STOPPED;
	r=logqr_test_enter();
	check(!r,"logqr enters with only the boot console");
	check(!r&&has_finder(boot),"logqr draws a QR finder on the boot framebuffer");
	if(r)goto out;
	entered=true;
	if((r=output_init(gone,"logqr-withdrawn-output",false)))goto out;
	before=logqr_test_get_progress();
	/* Make the native endpoint disappear after the old claim is released. */
	boot->withdrawal=EINPROGRESS;
	__atomic_store_n(&boot->handoff_task,task_current(),__ATOMIC_RELEASE);
	__atomic_store_n(&boot->withdraw_on_release,gone,__ATOMIC_RELEASE);
	r=logqr_test_frame();
	(void)__atomic_exchange_n(&boot->withdraw_on_release,NULL,__ATOMIC_ACQ_REL);
	check(!boot->withdrawal,"native becomes inaccessible during handoff");
	check(!r&&has_finder(boot)&&display_console_claim_owner(&boot->dev)&&stream_advanced(before),
		"native withdrawn during handoff leaves the same boot stream running");
	check(!has_finder(gone)&&!display_console_claim_owner(&gone->dev),"withdrawn native never receives a frame");
	if((r=output_fini(gone)))goto out;
	free(gone);
	gone=NULL;
	/* Also exercise publishing an output after its device has already started. */
	native->publish_later=true;
	if((r=output_init(native,"logqr-native-output",false)))goto out;
	native->previous_output=boot;
	before=logqr_test_get_progress();
	r=logqr_test_frame();
	check(!r&&has_finder(native)&&stream_advanced(before),"native display takes the next frame of the same stream");
	check(!native->saw_claimed_previous&&!display_console_claim_owner(&boot->dev)&&!display_layer_count(&boot->dev),
		"boot framebuffer is released before native scanout");
	if((r=output_fini(native)))goto out;
	free(native);
	native=NULL;
	before=logqr_test_get_progress();
	r=logqr_test_frame();
	check(!r&&has_finder(boot)&&stream_advanced(before),"native removal returns the same stream to the boot framebuffer");
	cleanup=logqr_test_exit();
	entered=false;
	if(!r)r=cleanup;
	if(r)goto out;
	if(!(native=zalloc(sizeof(*native)))){r=ENOMEM;goto out;}
	if((r=output_init(native,"logqr-preferred-output",false)))goto out;
	boot->dev.status=DEVICE_STARTED;
	r=logqr_test_enter();
	entered=!r;
	check(!r&&has_finder(native)&&!display_console_claim_owner(&boot->dev),"new entry prefers the native output");
	#undef check
out:
	if(entered){
		cleanup=logqr_test_exit();
		if(!r)r=cleanup;
	}
	if(gone){
		cleanup=output_fini(gone);
		if(!cleanup)free(gone);
		else if(!r)r=cleanup;
	}
	if(native){
		native->previous_output=NULL;
		cleanup=output_fini(native);
		if(!cleanup)free(native);
		else if(!r)r=cleanup;
	}
	if(boot){
		cleanup=output_fini(boot);
		if(!cleanup)free(boot);
		else if(!r)r=cleanup;
	}
	if(r)log_error("fixture returned %s",strerror(r));
	log_info("logqr display self test done: %u passed, %u failed",passed,failed+!!r);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(logqr_display,"logqr-display","Log QR output selection",logqr_display_selftest,SELFTEST_EXPLICIT);
