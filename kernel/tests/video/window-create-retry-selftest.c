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
	window_client opened;
	window_client duplicate;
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

static void window_create_retry_role_policy(void){
	task*caller=zalloc(sizeof(*caller));
	if(!caller){window_create_retry_check(false,"role policy fixture allocates");return;}
	caller->name="desktop-session";
	window_create_retry_check(
		!window_role_authorized(WINDOW_ROLE_SHELL,caller),
		"a renamed non-service caller cannot gain a shell role");
	caller->aux_role=AUX_ROLE_SERVICE;
	caller->aux_role_instance=1;
	caller->aux_role_image=1;
	strlcpy(caller->aux_role_unit,"desktop-session",sizeof(caller->aux_role_unit));
	window_create_retry_check(
		(window_role_authorized(WINDOW_ROLE_SHELL,caller)),
		"the trusted desktop service gets the shell role");
	strlcpy(caller->aux_role_unit,"spoofed",sizeof(caller->aux_role_unit));
	window_create_retry_check(
		!window_role_authorized(WINDOW_ROLE_SHELL,caller),
		"a service from another unit cannot gain a shell role");
	strlcpy(caller->aux_role_unit,"desktop-session",sizeof(caller->aux_role_unit));
	caller->aux_role_image=0;
	window_create_retry_check(
		!window_role_authorized(WINDOW_ROLE_SHELL,caller),
		"a service lease without an image binding cannot gain a shell role");
	caller->aux_role_image=1;
	caller->aux_role_unit[0]=0;
	window_create_retry_check(
		!window_role_authorized(WINDOW_ROLE_SHELL,caller),
		"a service lease without a unit identity cannot gain a shell role");
	free(caller);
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

/* A call as the bus makes it: arguments written as a value, the answer left unsent. */
static int window_create_retry_call(
	window_client*client,window_method_fn method,bool create,uint32_t role
){
	window_request request={.device=client->device,.client=client};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	if(create){
		ipcbus_write_key(&args,"id");
		ipcbus_write_int(&args,77);
		ipcbus_write_key(&args,"width");
		ipcbus_write_int(&args,2);
		ipcbus_write_key(&args,"height");
		ipcbus_write_int(&args,2);
		ipcbus_write_key(&args,"format");
		ipcbus_write_int(&args,WINDOW_FORMAT_RGBA8888);
		ipcbus_write_key(&args,"visible");
		ipcbus_write_bool(&args,true);
		if(role){
			ipcbus_write_key(&args,"role");
			ipcbus_write_int(&args,role);
		}
	}
	ipcbus_write_map_end(&args);
	if((r=ipcbus_writer_finish(&args,&data,&length))==0){
		request.args=ipcbus_view_root(data,length,NULL);
		r=method(&request);
	}
	if(request.replying)ipcbus_writer_fini(&request.reply);
	ipcbus_writer_fini(&args);
	return r;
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
	window_compositor*compositor=NULL;
	window_desktop*desktop=NULL;
	window*failed=NULL;
	task*worker=NULL;
	bool worker_started=false;
	int r=0,join_result=0;
	window_create_retry_failures=0;
	window_create_retry_role_policy();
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
	spinlock_init(&fixture->windowdev.clients_lock);
	window_client_init(&fixture->opened,&fixture->windowdev);
	window_client_init(&fixture->duplicate,&fixture->windowdev);
	if((r=display_device_init(
		&fixture->state.display,&dev,output,sizeof(output),&fixture->state.mode,1,0
	))!=0)goto out;
	if((r=window_compositor_create(&dev,&compositor))!=0)goto out;
	fixture->windowdev.compositor=compositor;
	if((r=window_compositor_active_desktop(compositor,&desktop))!=0)goto out;
	r=window_create_retry_call(
		&fixture->duplicate,window_method_create,true,WINDOW_ROLE_SHELL
	);
	window_create_retry_check(
		r==EACCES&&!fixture->duplicate.win&&!fixture->duplicate.staging.buffer,
		"a renamed non-service cannot create a privileged shell window"
	);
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
	r=window_create_retry_call(&fixture->opened,window_method_create,true,0);
	join_result=task_join(worker,NULL);
	worker=NULL,worker_started=false;
	window_create_retry_check(
		r==0&&join_result==0&&fixture->opened.win&&fixture->opened.staging.buffer&&
		fixture->opened.window_id==77&&window_compositor_count(compositor)==1,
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
	r=window_create_retry_call(&fixture->opened,window_method_damage,false,0);
	join_result=task_join(worker,NULL);
	worker=NULL,worker_started=false;
	window_create_retry_check(
		r==0&&join_result==0,
		"a transient compositor commit does not reject client damage"
	);
	r=window_create_retry_call(&fixture->opened,window_method_create,true,0);
	window_create_retry_check(
		r==EBUSY&&fixture->opened.win&&window_compositor_count(compositor)==1,
		"a client that already owns a window still rejects another create"
	);
	r=window_create_retry_call(&fixture->duplicate,window_method_create,true,0);
	window_create_retry_check(
		r==EEXIST&&!fixture->duplicate.win&&!fixture->duplicate.staging.buffer&&
		window_compositor_count(compositor)==1,
		"a permanent create error returns without changing client state"
	);
	window_create_retry_set_busy(compositor,true);
	r=window_client_create_retry(desktop,&config,&failed,2);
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
	if(fixture->opened.win)(void)window_client_destroy_surface(&fixture->opened,false);
	if(fixture->duplicate.win)(void)window_client_destroy_surface(&fixture->duplicate,false);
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
