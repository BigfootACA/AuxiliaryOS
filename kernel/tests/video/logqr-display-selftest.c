/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "logqr-display-selftest"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/tests/selftest.h>
#include<stdlib.h>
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
static const display_ops ops={0};
static const display_driver driver_fixture={
	.driver={
		.id="logqr-display-fixture",
		.name="Logqr display fixture",
		.type=DRIVER_DISPLAY,
	},
	.ops=&ops,
};

typedef struct output_fixture{
	display_device display;
	device dev;
	uint8_t*pixels;
}output_fixture;

static int output_init(output_fixture*out,const char*id){
	int r;
	if(!(out->pixels=zalloc(LENGTH)))return ENOMEM;
	out->dev.driver=&driver_fixture.driver;
	out->dev.data=&out->display;
	strlcpy(out->dev.id,id,sizeof(out->dev.id));
	if((r=device_register(drv_system,&out->dev)))return r;
	if((r=display_device_init_private(&out->display,&out->dev,out->pixels,LENGTH,&mode,1,0)))return r;
	out->dev.status=DEVICE_STARTED;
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

static int logqr_display_selftest(void){
	output_fixture*boot=zalloc(sizeof(*boot)),*native=zalloc(sizeof(*native));
	unsigned passed=0,failed=0;
	int r=ENOMEM,cleanup;
	if(!boot||!native)goto out;
	#define check(ok,message) do{ \
		if(ok)passed++; \
		else{failed++;log_error("FAIL: %s",message);} \
	}while(0)
	r=logqr_test_enter();
	check(r==ENOENT,"headless logqr returns ENOENT");
	if(!r&&(r=logqr_test_exit()))goto out;
	if((r=output_init(boot,"logqr-boot-output")))goto out;
	if((r=console_populate_one(&boot->dev,driver_find_by_id("screen-vconsole"))))goto out;
	boot->dev.features.early=true;
	/* Keep the real console running while its backing device is not started. */
	boot->dev.status=DEVICE_STOPPED;
	r=logqr_test_enter();
	check(!r,"logqr enters with only the boot console");
	check(!r&&has_finder(boot),"logqr draws a QR finder on the boot framebuffer");
	if(!r&&(r=logqr_test_exit()))goto out;
	if((r=output_init(native,"logqr-native-output")))goto out;
	boot->dev.status=DEVICE_STARTED;
	r=logqr_test_enter();
	check(!r&&has_finder(native),"logqr prefers the started display");
	check(!display_console_claim_owner(&boot->dev),"logqr leaves the boot console unclaimed when a native display is started");
	if(!r&&(r=logqr_test_exit()))goto out;

	boot->dev.status=DEVICE_STOPPED;
	native->dev.status=DEVICE_STOPPED;
	memzero(native->pixels,LENGTH);
	if((r=logqr_test_enter()))goto out;
	native->dev.status=DEVICE_STARTED;
	r=logqr_test_frame();
	check(!r&&has_finder(boot)&&!has_finder(native),"a native display appearing late does not split an active beacon");
	if((r=output_fini(boot)))goto exit;
	free(boot);
	boot=NULL;
	r=logqr_test_frame();
	check(!r&&has_finder(native),"retiring the boot framebuffer moves the beacon to the native display");
exit:
	cleanup=logqr_test_exit();
	if(!r)r=cleanup;
	#undef check
out:
	if(native){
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
