/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-lifecycle-selftest"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include"../../video/window/device-private.h"

typedef struct window_lifecycle_test_state{
	display_device display;
	display_mode mode;
	unsigned claims;
	unsigned releases;
}window_lifecycle_test_state;

static int window_lifecycle_test_flush(device*dev,const area*dirty){
	(void)dev,(void)dirty;
	return 0;
}

static const display_ops window_lifecycle_test_ops={
	.flush=window_lifecycle_test_flush,
};

static display_driver window_lifecycle_test_driver={
	.driver={
		.id="window-lifecycle-selftest",
		.name="Window lifecycle self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_lifecycle_test_ops,
};

static int window_lifecycle_selftest(void){
	uint8_t output[16]={0};
	window_lifecycle_test_state*state=calloc(1,sizeof(*state));
	window_device*windowdev=NULL;
	window_device*managerdev=NULL;
	device dev={.driver=&window_lifecycle_test_driver.driver};
	window_client*first=NULL,*second=NULL;
	int r;
	if(unlikely(!state))return ENOMEM;
	state->mode=(display_mode){
			.id=0,
			.width=4,
			.height=1,
			.stride=16,
			.buffer_length=16,
			.format=FORMAT_RGBA8888,
	};
	dev.data=state;
	if((r=display_device_init(&state->display,&dev,output,sizeof(output),&state->mode,1,0))!=0)goto out;
	if(!(windowdev=calloc(1,sizeof(*windowdev)))||!(managerdev=calloc(1,sizeof(*managerdev)))||
		!(first=calloc(1,sizeof(*first)))||!(second=calloc(1,sizeof(*second)))){
		r=ENOMEM;
		goto out;
	}
	windowdev->display=&dev;
	managerdev->display=&dev;
	window_client_init(first,windowdev);
	window_client_init(second,managerdev);
	first->listed=second->listed=true;
	first->manager=second->manager=true;
	second->listed=true;
	window_method_manager_claim(&(window_request){.client=first});
	window_method_manager_claim(&(window_request){.client=second});
	if(first->manager||!second->manager){r=EIO;goto out;}
	window_client_close(first);
	if(first->manager||!first->closing){r=EIO;goto out;}
	window_client_close(second);
	if(second->manager||!second->closing){r=EIO;goto out;}
out:
	if(state)display_device_unregister(&state->display);
	free(second);
	free(first);
	free(windowdev);
	free(managerdev);
	free(state);
	return r;
}

REGISTER_DRIVER_SELFTEST(window_lifecycle,"window-lifecycle",
	"Window owner replacement lifetime",window_lifecycle_selftest,SELFTEST_DEFAULT);
