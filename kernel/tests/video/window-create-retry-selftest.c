/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-create-retry-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/window.h>
#include"../../video/window/device-private.h"
#include"../../video/window/window-private.h"

typedef struct window_create_retry_state{
	display_device display;
	display_mode mode;
}window_create_retry_state;

typedef struct window_create_retry_fixture{
	window_create_retry_state state;
	window_device windowdev;
	window_file opened;
	window_file duplicate;
}window_create_retry_fixture;

static unsigned window_create_retry_failures;

static int window_create_retry_flush(device*dev,const area*dirty){
	if(unlikely(!dev||!dirty))RET(EINVAL);
	return 0;
}

static const display_ops window_create_retry_ops={
	.flush=window_create_retry_flush,
};

static display_driver window_create_retry_driver={
	.driver={
		.id="window-create-retry-selftest",
		.name="Window create retry self test",
		.type=DRIVER_DISPLAY,
	},
	.ops=&window_create_retry_ops,
};

static void window_create_retry_check(bool valid,const char*message){
	if(valid)return;
	window_create_retry_failures++;
	log_error("FAIL: %s",message);
}

static void window_create_retry_set_busy(window_compositor*compositor,bool busy){
	uintn_t flags=spinlock_lock_irqsave(&compositor->lock);
	compositor->committing=busy;
	spinlock_unlock_irqrestore(&compositor->lock,flags);
}

static int window_create_retry_release(void*arg){
	window_compositor*compositor=arg;
	task_msleep(5);
	window_create_retry_set_busy(compositor,false);
	return 0;
}

static void window_create_retry_opened(window_file*opened,window_device*windowdev){
	memzero(opened,sizeof(*opened));
	opened->device=windowdev;
	opened->window_id=WINDOW_UAPI_ID_AUTO;
	spinlock_init(&opened->event_lock);
	spinlock_init(&opened->mapping_lock);
	opened->event_wait=wait_queue_initiator("window-create-retry");
}

static int window_create_retry_selftest(void){
	uint8_t output[16]={0};
	window_create_retry_fixture*fixture=zalloc(sizeof(*fixture));
	device dev={.driver=&window_create_retry_driver.driver};
	window_config config={
		.id=77,
		.width=2,
		.height=2,
		.format=FORMAT_RGBA8888,
		.opacity=255,
		.visible=true,
	};
	struct window_ioctl_create request={
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_CREATE_VISIBLE,
		.id=77,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=2,
		.height=2,
		.format=WINDOW_FORMAT_RGBA8888,
		.opacity=255,
	};
	struct window_ioctl_damage damage={
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_DAMAGE_FULL,
	};
	window_compositor*compositor=NULL;
	window_desktop*desktop=NULL;
	window*failed=NULL;
	task*worker=NULL;
	bool worker_started=false;
	int r=0,join_result=0;
	window_create_retry_failures=0;
	if(unlikely(!fixture))return ENOMEM;
	fixture->state.mode=(display_mode){
		.id=0,
		.width=2,
		.height=2,
		.stride=8,
		.buffer_length=16,
		.format=FORMAT_RGBA8888,
	};
	dev.data=&fixture->state;
	fixture->windowdev.display=&dev;
	spinlock_init(&fixture->windowdev.files_lock);
	window_create_retry_opened(&fixture->opened,&fixture->windowdev);
	window_create_retry_opened(&fixture->duplicate,&fixture->windowdev);
	if((r=display_device_init(
		&fixture->state.display,&dev,output,sizeof(output),&fixture->state.mode,1,0
	))!=0)goto out;
	if((r=window_compositor_create(&dev,&compositor))!=0)goto out;
	fixture->windowdev.compositor=compositor;
	if((r=window_compositor_active_desktop(compositor,&desktop))!=0)goto out;
	window_create_retry_set_busy(compositor,true);
	worker=task_create_kernel_ex(
		"window-create-release",window_create_retry_release,compositor,
		TASK_PRIORITY_DEFAULT,false
	);
	if(worker&&task_start(worker)==0)worker_started=true;
	else{
		if(worker)task_free(worker);
		worker=NULL;
		window_create_retry_set_busy(compositor,false);
		window_create_retry_check(false,"transient create retry worker starts");
		goto out;
	}
	r=window_file_create(&fixture->opened,&request);
	join_result=task_join(worker,NULL);
	worker=NULL,worker_started=false;
	window_create_retry_check(
		r==0&&join_result==0&&fixture->opened.win&&fixture->opened.staging&&request.id==77&&
		window_compositor_count(compositor)==1,
		"a transient compositor commit does not reject client window creation"
	);
	if(r)goto out;
	window_create_retry_set_busy(compositor,true);
	worker=task_create_kernel_ex(
		"window-damage-release",window_create_retry_release,compositor,
		TASK_PRIORITY_DEFAULT,false
	);
	if(worker&&task_start(worker)==0)worker_started=true;
	else{
		if(worker)task_free(worker);
		worker=NULL;
		window_create_retry_set_busy(compositor,false);
		window_create_retry_check(false,"transient damage retry worker starts");
		goto out;
	}
	r=window_file_damage(&fixture->opened,&damage);
	join_result=task_join(worker,NULL);
	worker=NULL,worker_started=false;
	window_create_retry_check(
		r==0&&join_result==0,
		"a transient compositor commit does not reject client damage"
	);
	r=window_file_create(&fixture->opened,&request);
	window_create_retry_check(
		r==EBUSY&&fixture->opened.win&&window_compositor_count(compositor)==1,
		"a file that already owns a window still rejects another create"
	);
	r=window_file_create(&fixture->duplicate,&request);
	window_create_retry_check(
		r==EEXIST&&!fixture->duplicate.win&&!fixture->duplicate.staging&&
		window_compositor_count(compositor)==1,
		"a permanent create error returns without changing file state"
	);
	window_create_retry_set_busy(compositor,true);
	r=window_file_create_retry(desktop,&config,&failed,2);
	window_create_retry_set_busy(compositor,false);
	window_create_retry_check(
		r==EBUSY&&!failed&&window_compositor_count(compositor)==1,
		"persistent compositor contention stops at the retry limit"
	);
out:
	if(worker){
		window_create_retry_set_busy(compositor,false);
		if(worker_started)(void)task_join(worker,NULL);
		else task_free(worker);
	}
	if(failed)(void)window_destroy(failed);
	if(fixture->opened.win)(void)window_file_destroy_surface(&fixture->opened,false);
	if(fixture->duplicate.win)(void)window_file_destroy_surface(&fixture->duplicate,false);
	if(desktop)window_desktop_put(desktop);
	if(compositor){
		window_create_retry_set_busy(compositor,false);
		(void)window_compositor_commit(compositor);
		(void)window_compositor_destroy(compositor);
	}
	if(fixture->state.display.registered)(void)display_device_unregister(&fixture->state.display);
	free(fixture);
	if(window_create_retry_failures)return EIO;
	return r==EBUSY?0:r;
}

REGISTER_DRIVER_SELFTEST(
	window_create_retry,"window-create-retry","window client creation retry self test",
	window_create_retry_selftest,SELFTEST_DEFAULT
);
