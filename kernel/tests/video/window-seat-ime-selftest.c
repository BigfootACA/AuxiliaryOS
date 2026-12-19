/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-seat-ime-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/input/input.h>
#include<kernel/interaction/input/input-stream.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/exec.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<sys/window.h>
#ifdef INPUT_IME_ROLE_BIT
#include"../../video/window/device-private.h"
#endif

/* Keep this fixture source buildable on the review base. */
#define TEST_KEY_OK 0x160U
#define TEST_BTN_SOUTH 0x130U
#define TEST_ABS_HAT0X 0x10U
#define TEST_ABS_HAT0Y 0x11U
#define TEST_WINDOW_FEATURE_INPUT_MODES UINT32_C(0x00100000)

#define TEST_PATH_MAX 64U
#define TEST_REPLY_WORDS 4096U
#define TEST_BOUND_COUNT 61U

static unsigned failures;
static uint64_t property_reply[TEST_REPLY_WORDS];
static uint64_t call_reply[TEST_REPLY_WORDS];
static uint64_t request_data[TEST_REPLY_WORDS];

static void check(bool good,const char*message){
	if(!good)failures++,log_error("FAIL: %s",message);
}

static int test_finish_writer(ipcbus_writer*w,const void**data,size_t*length){
	int r=ipcbus_writer_finish(w,data,length);
	if(!r&&*length>sizeof(request_data))r=EMSGSIZE;
	if(!r)memcpy(request_data,*data,*length),*data=request_data;
	ipcbus_writer_fini(w);
	return r;
}

static int test_call(ipcbus_kconn*connection,const char*path,const char*name,
	const void*data,size_t length,ipcbus_view*reply){
	size_t reply_length=0;
	int status=0,r;
	r=selftest_wait_call(connection,path,name,data,length,call_reply,
		sizeof(call_reply),&reply_length,&status,0);
	if(r)return r;
	if(status<0)return -status;
	if(status)return status;
	if(reply)*reply=ipcbus_view_root(call_reply,reply_length,NULL);
	return 0;
}

static int test_empty_call(ipcbus_kconn*connection,const char*path,
	const char*name,ipcbus_view*reply){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		r=writer.error;
		ipcbus_writer_fini(&writer);
		return r;
	}
	r=test_finish_writer(&writer,&data,&length);
	if(r)return r;
	return test_call(connection,path,name,data,length,reply);
}

static int test_client_call(ipcbus_kconn*connection,const char*path,
	const char*name,uint64_t client,ipcbus_view*reply){
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"client");
	ipcbus_write_int(&writer,client>INT64_MAX?INT64_MAX:(int64_t)client);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		r=writer.error;
		ipcbus_writer_fini(&writer);
		return r;
	}
	r=test_finish_writer(&writer,&data,&length);
	if(r)return r;
	return test_call(connection,path,name,data,length,reply);
}

static bool test_string_is(ipcbus_view value,const char*expected){
	const char*actual=ipcbus_view_string(value,NULL);
	return actual&&expected&&!strcmp(actual,expected);
}

static bool test_array_has_string(ipcbus_view array,const char*expected){
	for(size_t index=0;index<ipcbus_view_count(array);index++)
		if(test_string_is(ipcbus_view_at(array,index),expected))return true;
	return false;
}

static int test_input_path(const char*name,char*path,size_t capacity,
	uint64_t*id){
	input_record*records=NULL;
	size_t written=0,total=0;
	int r;
	if(!name||!path||!capacity||!id)return EINVAL;
	r=input_inventory_snapshot(NULL,0,&written,&total);
	if(r&&r!=ENOSPC)return r;
	if(!total)return ENOENT;
	if(!(records=malloc(total*sizeof(*records))))return ENOMEM;
	r=input_inventory_snapshot(records,total,&written,&total);
	if(r&&r!=ENOSPC)goto out;
	r=ENOENT;
	for(size_t index=0;index<written;index++)
		if(!strcmp(records[index].name,name)){
			if(snprintf(path,capacity,"/kernel/input/%llu",
				(unsigned long long)records[index].id)>=(int)capacity){
				r=ENAMETOOLONG;
				break;
			}
			*id=records[index].id;
			r=0;
			break;
		}
out:
	free(records);
	return r;
}

static int test_input_info(const char*path,ipcbus_view*info){
	size_t length=0;
	int r=ipcbus_kproperty_get(path,"Info",property_reply,
		sizeof(property_reply),&length,NULL);
	if(!r&&info)*info=ipcbus_view_root(property_reply,length,NULL);
	return r;
}

static bool test_info_has_role(const char*path,const char*role){
	ipcbus_view info,roles;
	if(test_input_info(path,&info))return false;
	roles=ipcbus_view_get(info,"imeRoles");
	return ipcbus_view_type(roles)==IPCBUS_TYPE_ARRAY&&
		test_array_has_string(roles,role);
}

static bool test_info_roles_empty(const char*path){
	ipcbus_view info,roles;
	if(test_input_info(path,&info))return false;
	roles=ipcbus_view_get(info,"imeRoles");
	return ipcbus_view_type(roles)==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_count(roles)==0;
}

static bool test_wait_info_role_state(
	const char*path,const char*role,bool present
){
	uint64_t start=timer_read_milliseconds();
	uint32_t budget=selftest_wait_budget();
	for(;;){
		ipcbus_view info,roles;
		uint64_t elapsed;
		if(!test_input_info(path,&info)){
			roles=ipcbus_view_get(info,"imeRoles");
			if(ipcbus_view_type(roles)==IPCBUS_TYPE_ARRAY&&
				test_array_has_string(roles,role)==present)return true;
		}
		elapsed=timer_read_milliseconds()-start;
		if(elapsed>=budget)return false;
		task_yield();
	}
}

static bool test_input_modes_value(ipcbus_view value){
	int64_t attach_generation,input_revision,seat;
	return ipcbus_view_type(value)==IPCBUS_TYPE_MAP&&
		ipcbus_view_int(ipcbus_view_get(value,"attachGeneration"),&attach_generation)&&
		ipcbus_view_int(ipcbus_view_get(value,"inputRevision"),&input_revision)&&
		ipcbus_view_int(ipcbus_view_get(value,"seat"),&seat)&&
		ipcbus_view_type(ipcbus_view_get(value,"modes"))==IPCBUS_TYPE_ARRAY&&
		ipcbus_view_type(ipcbus_view_get(value,"sources"))==IPCBUS_TYPE_ARRAY;
}

static int test_window_modes(const char*path,ipcbus_view*modes){
	size_t length=0;
	int r=ipcbus_kproperty_get(path,"InputModes",property_reply,
		sizeof(property_reply),&length,NULL);
	if(!r&&modes)*modes=ipcbus_view_root(property_reply,length,NULL);
	return r;
}

static bool test_modes_has_role(const char*path,const char*role){
	ipcbus_view modes;
	return !test_window_modes(path,&modes)&&
		test_array_has_string(ipcbus_view_get(modes,"modes"),role);
}

static bool test_modes_has_id(const char*path,uint64_t wanted){
	ipcbus_view modes,sources;
	if(test_window_modes(path,&modes))return false;
	sources=ipcbus_view_get(modes,"sources");
	for(size_t index=0;index<ipcbus_view_count(sources);index++){
		int64_t id=0;
		if(ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(sources,index),"id"),&id)&&
			id>=0&&(uint64_t)id==wanted)return true;
	}
	return false;
}

static bool test_modes_id_state(const char*path,uint64_t wanted,bool present){
	ipcbus_view modes,sources;
	bool found=false;
	if(test_window_modes(path,&modes))return false;
	sources=ipcbus_view_get(modes,"sources");
	for(size_t index=0;index<ipcbus_view_count(sources);index++){
		int64_t id=0;
		if(ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(sources,index),"id"),&id)&&
			id>=0&&(uint64_t)id==wanted){
			found=true;
			break;
		}
	}
	return found==present;
}

static bool test_wait_modes_has_id(const char*path,uint64_t wanted){
	uint64_t start=timer_read_milliseconds();
	uint32_t budget=selftest_wait_budget();
	for(;;){
		uint64_t elapsed;
		if(test_modes_has_id(path,wanted))return true;
		elapsed=timer_read_milliseconds()-start;
		if(elapsed>=budget)return false;
		task_yield();
	}
}

static bool test_wait_modes_id_state(
	const char*path,uint64_t wanted,bool present
){
	uint64_t start=timer_read_milliseconds();
	uint32_t budget=selftest_wait_budget();
	for(;;){
		uint64_t elapsed;
		if(test_modes_id_state(path,wanted,present))return true;
		elapsed=timer_read_milliseconds()-start;
		if(elapsed>=budget)return false;
		task_yield();
	}
}

static bool test_window_key(ipcbus_kconn*connection,unsigned code,int value){
	struct ipcbus_recv_ent entry;
	size_t count=0;
	uint64_t start=timer_read_milliseconds();
	uint32_t budget=selftest_wait_budget();
	int r;
	for(;;){
		uint64_t elapsed=timer_read_milliseconds()-start;
		if(elapsed>=budget)return false;
		count=0;
		r=ipcbus_kconn_recv(connection,NULL,0,&entry,1,
			(int)(budget-elapsed),&count);
		if(r==ETIMEDOUT||r==EAGAIN)return false;
		if(r||!count)continue;
		if(entry.type==IPCBUS_MSG_EVENT){
			ipcbus_view message=ipcbus_kconn_value(connection,&entry);
			size_t length=0;
			const uint8_t*blob=ipcbus_view_blob(
				ipcbus_view_get(message,"events"),&length);
			if(blob&&length%sizeof(struct window_event)==0)
				for(size_t offset=0;offset<length;offset+=sizeof(struct window_event)){
					const struct window_event*event=(const struct window_event*)(blob+offset);
					if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&
						event->input.input_code==code&&event->input.input_value==value){
						if(entry.off!=IPCBUS_OFF_NONE){
							uint32_t handle=entry.handle;
							(void)ipcbus_kconn_recv(connection,&handle,1,NULL,0,0,&count);
						}
						return true;
					}
				}
		}
		if(entry.off!=IPCBUS_OFF_NONE){
			uint32_t handle=entry.handle;
			(void)ipcbus_kconn_recv(connection,&handle,1,NULL,0,0,&count);
		}
	}
	return false;
}

static void test_drain(ipcbus_kconn*connection){
	struct ipcbus_recv_ent entry;
	size_t count;
	while(!ipcbus_kconn_recv(connection,NULL,0,&entry,1,0,&count)&&count)
		if(entry.off!=IPCBUS_OFF_NONE){
			uint32_t handle=entry.handle;
			(void)ipcbus_kconn_recv(connection,&handle,1,NULL,0,0,&count);
		}
}

static int test_userspace_acl(const char*path,const char*operation){
	char *argv[] = { "/usr/bin/ktest", "--imeswitch-acl", (char *)path,
		(char *)operation, NULL };
	char*envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	task*child;
	int code=-1,r;
	child = user_task_create_args("ime-acl-probe", "/usr/bin/ktest", argv, envp);
	if(!child)return errno?:ENOMEM;
	child->uid=child->euid=child->suid=1003;
	child->gid=child->egid=child->sgid=1003;
	if((r=task_start(child))!=0){
		user_task_discard(child);
		return r;
	}
	if((r=task_join(child,&code))!=0)return r;
	return code==0?0:EACCES;
}

typedef struct test_display_fixture{
	display_device display;
	display_mode mode;
	device device;
	uint8_t pixels[64*64*4];
}test_display_fixture;

static int test_display_flush(device*device,const area*dirty){
	(void)device;
	(void)dirty;
	return 0;
}

static const display_ops test_display_ops={.flush=test_display_flush};
static display_driver test_display_driver={
	.driver={.id="window-seat-ime-selftest",.type=DRIVER_DISPLAY},
	.ops=&test_display_ops,
};

static test_display_fixture test_fixture;
static test_display_fixture test_fixture_second;
static input_dev test_keyboard,test_remote,test_controller;
static input_dev test_mouse,test_lifetime;
static input_dev test_bound[TEST_BOUND_COUNT];
static bool test_bound_registered[TEST_BOUND_COUNT];
static uint64_t test_bound_ids[TEST_BOUND_COUNT];
static char test_bound_names[TEST_BOUND_COUNT][32];

static int window_seat_ime_selftest(void){
	ipcbus_kconn*connection=NULL;
	ipcbus_ksub*subscription=NULL;
	char keyboard_path[TEST_PATH_MAX]={0},remote_path[TEST_PATH_MAX]={0};
	char lifetime_path[TEST_PATH_MAX]={0},lifetime_new_path[TEST_PATH_MAX]={0};
	char controller_path[TEST_PATH_MAX]={0},mouse_path[TEST_PATH_MAX]={0};
	char window_path[TEST_PATH_MAX]={0},second_window_path[TEST_PATH_MAX]={0};
	uint64_t keyboard_id=0,remote_id=0,controller_id=0,client=0;
	uint64_t mouse_id=0,lifetime_id=0,lifetime_new_id=0;
	bool keyboard_registered=false,remote_registered=false,controller_registered=false;
	bool display_registered=false,second_display_registered=false;
	bool mouse_registered=false,lifetime_registered=false;
	bool bound_full=false;
	bool input_modes_capability=false,input_modes_status=false;
	int assignment_error=ENOTSUP;
	unsigned bound_registered_count=0;
	int r;

	failures=0;
	r=ipcbus_kconn_create_window(IPCBUS_POOL_MIN,&connection);
	check(!r,"production IPCBus connection opens for IME role test");
	if(r)return EIO;
	memzero(&test_fixture,sizeof(test_fixture));
	memzero(&test_fixture_second,sizeof(test_fixture_second));
	memzero(&test_keyboard,sizeof(test_keyboard));
	memzero(&test_remote,sizeof(test_remote));
	memzero(&test_controller,sizeof(test_controller));
	memzero(&test_mouse,sizeof(test_mouse));
	memzero(&test_lifetime,sizeof(test_lifetime));
	memzero(test_bound,sizeof(test_bound));
	memzero(test_bound_registered,sizeof(test_bound_registered));
	memzero(test_bound_ids,sizeof(test_bound_ids));
	memzero(test_bound_names,sizeof(test_bound_names));
	test_fixture.device=(device){
		.driver=&test_display_driver.driver,
		.data=&test_fixture.display,
		.status=DEVICE_STARTED,
	};
	test_fixture.mode=(display_mode){
		.width=64,.height=64,.stride=64*4,
		.buffer_length=sizeof(test_fixture.pixels),.format=FORMAT_BGRA8888,
	};
	r=display_device_init(&test_fixture.display,&test_fixture.device,test_fixture.pixels,
		sizeof(test_fixture.pixels),&test_fixture.mode,1,0);
	check(!r,"public display fixture publishes a production window output");
	if(r)goto out;
	display_registered=true;
	test_fixture_second.device=(device){
		.driver=&test_display_driver.driver,
		.data=&test_fixture_second.display,
		.status=DEVICE_STARTED,
	};
	test_fixture_second.mode=test_fixture.mode;
	r=display_device_init(&test_fixture_second.display,
		&test_fixture_second.device,test_fixture_second.pixels,
		sizeof(test_fixture_second.pixels),&test_fixture_second.mode,1,0);
	check(!r,"second production display fixture publishes a second output");
	if(r)goto out;
	second_display_registered=true;
	/* This isolated fixture is the first production output in the guest. */
	strlcpy(window_path,"/kernel/window/0",sizeof(window_path));
	strlcpy(second_window_path,"/kernel/window/1",sizeof(second_window_path));
	r=ipcbus_kconn_subscribe(connection,window_path,"Events",1,&subscription);
	check(!r,"window event stream uses the production IPCBus channel");
	if(r)goto out;
	ipcbus_view reply;
	r=test_empty_call(connection,window_path,"Open",&reply);
	if(!r){
		int64_t value=0;
		if(!ipcbus_view_int(ipcbus_view_get(reply,"client"),&value)||value<=0)r=EBADMSG;
		else client=(uint64_t)value;
	}
	check(!r&&client,"production window Open returns a scoped client");
	if(r)goto out;
	r=test_empty_call(connection,window_path,"Caps",&reply);
	if(!r){
		int64_t features=0;
		input_modes_capability=ipcbus_view_int(
			ipcbus_view_get(reply,"features"),&features)&&
			(features&TEST_WINDOW_FEATURE_INPUT_MODES)!=0;
	}
	check(!r&&input_modes_capability,
		"Caps advertises the InputModes state capability");
	r=test_client_call(connection,window_path,"ManagerClaim",client,&reply);
	check(!r,"production window ManagerClaim authorizes the event observer");
	if(r)goto out;
	r=test_client_call(connection,window_path,"ManagerStatus",client,&reply);
	input_modes_status=!r&&test_input_modes_value(
		ipcbus_view_get(reply,"inputModes"));
	check(input_modes_status,
		"ManagerStatus exposes the output-local InputModes state");
	check(input_modes_capability&&input_modes_status&&
		!test_window_modes(window_path,&reply)&&test_input_modes_value(reply),
		"a manager discovers and reads InputModes through Caps and ManagerStatus");
	check(!test_userspace_acl(window_path,"read"),
		"an unprivileged userspace reader is denied the InputModes property");
	check(!test_userspace_acl(window_path,"claim"),
		"an unprivileged userspace claimant is denied ManagerClaim");
	test_drain(connection);

	test_keyboard.name = "ime-ipc-keyboard";
	test_keyboard.kind = INPUT_DEVICE_KEYBOARD;
	r=input_set_capability(&test_keyboard,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(&test_keyboard,EV_KEY,KEY_SPACE);
	if(!r)r=input_set_capability(&test_keyboard,EV_KEY,KEY_ENTER);
	if(!r)r=input_register_device(&test_keyboard);
	if(!r)keyboard_registered=true;
	check(!r,"typing keyboard publishes after capability setup");
	if(!r)r=test_input_path(test_keyboard.name,keyboard_path,sizeof(keyboard_path),&keyboard_id);
	check(!r,"typing keyboard gets a stable input object path");
	check(!r&&!test_input_info(keyboard_path,&reply),
		"input Info is readable through the production IPCBus property");
	check(!r&&test_info_has_role(keyboard_path,"physical"),
		"Info marshals the physical IME role");

	test_remote.name = "ime-ipc-remote";
	test_remote.kind = INPUT_DEVICE_REMOTE_CONTROL;
	r=input_set_capability(&test_remote,EV_KEY,KEY_LEFT);
	if(!r)r=input_set_capability(&test_remote,EV_KEY,KEY_RIGHT);
	if(!r)r=input_set_capability(&test_remote,EV_KEY,KEY_UP);
	if(!r)r=input_set_capability(&test_remote,EV_KEY,KEY_DOWN);
	if(!r)r=input_set_capability(&test_remote,EV_KEY,TEST_KEY_OK);
	if(!r)r=input_register_device(&test_remote);
	if(!r)remote_registered=true;
	check(!r,"remote with the common OK selector registers");
	if(!r)r=test_input_path(test_remote.name,remote_path,sizeof(remote_path),&remote_id);
	check(!r&&test_info_has_role(remote_path,"remote"),
		"Info classifies a remote with OK as a remote IME role");

	test_controller.name = "ime-ipc-hat-controller";
	test_controller.kind = INPUT_DEVICE_GENERIC;
	r=input_set_capability(&test_controller,EV_KEY,TEST_BTN_SOUTH);
	if(!r)r=input_set_abs_params(&test_controller,TEST_ABS_HAT0X,-1,1,0,0,0);
	if(!r)r=input_set_abs_params(&test_controller,TEST_ABS_HAT0Y,-1,1,0,0,0);
	if(!r)r=input_register_device(&test_controller);
	if(!r)controller_registered=true;
	check(!r,"controller with Linux hat axes registers");
	if(!r)r=test_input_path(test_controller.name,controller_path,sizeof(controller_path),&controller_id);
	check(!r&&test_info_has_role(controller_path,"controller"),
		"Info classifies hat axes with confirm as a controller IME role");
	check(!r&&keyboard_id<remote_id&&remote_id<controller_id,
		"input object IDs are monotonic across role sources");

	test_mouse.name = "ime-ipc-pointer";
	test_mouse.kind = INPUT_DEVICE_MOUSE;
	test_mouse.properties = INPUT_PROP_POINTER;
	r=input_set_capability(&test_mouse,EV_REL,REL_X);
	if(!r)r=input_set_capability(&test_mouse,EV_REL,REL_Y);
	if(!r)r=input_register_device(&test_mouse);
	if(!r)mouse_registered=true;
	check(!r,"pointer input registers before the assignment bound test");
	if(!r)r=test_input_path(test_mouse.name,mouse_path,sizeof(mouse_path),&mouse_id);
	check(!r&&test_info_has_role(mouse_path,"pointer"),
		"pointer source publishes its pointer role");
	input_report_rel(&test_mouse,REL_X,1);
	input_sync(&test_mouse);
	for(unsigned attempt=0;attempt<32&&!test_modes_has_id(window_path,mouse_id);attempt++)task_yield();
	uint64_t first_revision=0,first_after_revision=0,second_revision=0;
	check(test_modes_has_id(window_path,mouse_id),
		"pointer source starts on the first output");
	if(!test_window_modes(window_path,&reply))
		(void)ipcbus_view_int(ipcbus_view_get(reply,"inputRevision"),
			(int64_t*)&first_revision);
	/* A relative frame crossing the output boundary is the production handoff. */
	input_report_rel(&test_mouse,REL_X,64);
	input_sync(&test_mouse);
	for(unsigned attempt=0;attempt<32&&!test_modes_has_id(second_window_path,mouse_id);attempt++)task_yield();
	check(!test_modes_has_id(window_path,mouse_id)&&
		test_modes_has_id(second_window_path,mouse_id),
		"pointer handoff revokes the old seat role and assigns the new seat");
	if(!test_window_modes(window_path,&reply))
		(void)ipcbus_view_int(ipcbus_view_get(reply,"inputRevision"),
			(int64_t*)&first_after_revision);
	if(!test_window_modes(second_window_path,&reply))
		(void)ipcbus_view_int(ipcbus_view_get(reply,"inputRevision"),
			(int64_t*)&second_revision);
	check(first_after_revision>first_revision&&second_revision>0,
		"pointer handoff increments the output-local input revision");
	input_set_attached(&test_mouse,false);
	check(!test_modes_has_id(second_window_path,mouse_id),
		"pointer departure and unbind revoke the output role");

	test_lifetime.name = "ime-ipc-lifetime";
	test_lifetime.kind = INPUT_DEVICE_KEYBOARD;
	test_lifetime.detached = true;
	r=input_set_capability(&test_lifetime,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(&test_lifetime,EV_KEY,KEY_SPACE);
	if(!r)r=input_set_capability(&test_lifetime,EV_KEY,KEY_ENTER);
	if(!r)r=input_register_device(&test_lifetime);
	if(!r)lifetime_registered=true;
	if(!r)r=test_input_path(test_lifetime.name,lifetime_path,sizeof(lifetime_path),&lifetime_id);
	check(!r,"first lifetime input registration publishes an ID");
	check(!r&&test_info_roles_empty(lifetime_path),
		"a source detached before registration publishes no IME role");
	input_set_attached(&test_lifetime,true);
	check(!r&&test_info_has_role(lifetime_path,"physical"),
		"attaching a pre-detached source publishes its role facts");
	if(lifetime_registered){
		(void)input_unregister_device(&test_lifetime);
		lifetime_registered=false;
	}
	memzero(&test_lifetime, sizeof(test_lifetime));
	test_lifetime.name = "ime-ipc-lifetime";
	test_lifetime.kind = INPUT_DEVICE_KEYBOARD;
	r=input_set_capability(&test_lifetime,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(&test_lifetime,EV_KEY,KEY_SPACE);
	if(!r)r=input_set_capability(&test_lifetime,EV_KEY,KEY_ENTER);
	if(!r)r=input_register_device(&test_lifetime);
	if(!r)lifetime_registered=true;
	if(!r)r=test_input_path(test_lifetime.name,lifetime_new_path,
		sizeof(lifetime_new_path),&lifetime_new_id);
	check(!r&&lifetime_new_id>lifetime_id,
		"unregister and register never reuse an input object ID");
	input_report_key(&test_lifetime,KEY_A,true);
	input_sync(&test_lifetime);
	for(unsigned attempt=0;attempt<64&&!test_modes_has_id(window_path,lifetime_new_id);attempt++)
		task_yield();
	check(test_modes_has_id(window_path,lifetime_new_id),
		"reused-name input is assigned through the production route");
	check(test_window_key(connection,KEY_A,1),
		"the reused-name keyboard event reaches the window event stream");
	input_report_key(&test_lifetime,KEY_A,false);
	input_sync(&test_lifetime);
	check(test_window_key(connection,KEY_A,0),
		"the reused-name keyboard release reaches the window event stream");

	input_report_key(&test_keyboard,KEY_A,true);
	input_sync(&test_keyboard);
	input_report_key(&test_remote,KEY_LEFT,true);
	input_sync(&test_remote);
	input_report_key(&test_controller,TEST_BTN_SOUTH,true);
	input_sync(&test_controller);
	for(unsigned attempt=0;attempt<64&&(
		!test_modes_has_id(window_path,keyboard_id)||
		!test_modes_has_id(window_path,remote_id)||
		!test_modes_has_id(window_path,controller_id));attempt++)
		task_yield();
	check(test_modes_has_id(window_path,keyboard_id)&&
		test_modes_has_id(window_path,remote_id)&&
		test_modes_has_id(window_path,controller_id),
		"three production role sources are assigned before the bound test");
	test_drain(connection);
	input_report_key(&test_keyboard,KEY_A,true);
	input_sync(&test_keyboard);
	check(test_window_key(connection,KEY_A,1),
		"a production input event reaches the window IPCBus event stream");
	input_report_key(&test_keyboard,KEY_A,false);
	input_sync(&test_keyboard);
	check(test_window_key(connection,KEY_A,0),
		"the keyboard release reaches the window IPCBus event stream");
	input_report_key(&test_remote,KEY_LEFT,true);
	input_sync(&test_remote);
	check(test_window_key(connection,KEY_LEFT,1),
		"a routed remote event reaches the same production event stream");
	input_report_key(&test_remote,KEY_LEFT,false);
	input_sync(&test_remote);
	check(test_window_key(connection,KEY_LEFT,0),
		"the remote release reaches the production event stream");
	input_report_key(&test_controller,TEST_BTN_SOUTH,true);
	input_sync(&test_controller);
	check(test_window_key(connection,TEST_BTN_SOUTH,1),
		"a generic controller event reaches the production event stream");
	input_report_key(&test_controller,TEST_BTN_SOUTH,false);
	input_sync(&test_controller);
	check(test_window_key(connection,TEST_BTN_SOUTH,0),
		"the controller release reaches the production event stream");

	for(unsigned index=0;index<TEST_BOUND_COUNT;index++){
		snprintf(test_bound_names[index],sizeof(test_bound_names[index]),
			"ime-ipc-bound-%u",index);
		test_bound[index].name = test_bound_names[index];
		test_bound[index].kind = INPUT_DEVICE_KEYBOARD;
		(void)input_set_capability(&test_bound[index],EV_KEY,KEY_A);
		(void)input_set_capability(&test_bound[index],EV_KEY,KEY_SPACE);
		(void)input_set_capability(&test_bound[index],EV_KEY,KEY_ENTER);
		if(input_register_device(&test_bound[index]))continue;
		test_bound_registered[index]=true;
		bound_registered_count++;
		if(index+1U<TEST_BOUND_COUNT&&
			!test_input_path(test_bound[index].name,keyboard_path,
				sizeof(keyboard_path),&test_bound_ids[index])){
			input_report_key(&test_bound[index],KEY_A,true);
			input_sync(&test_bound[index]);
			check(test_wait_modes_has_id(window_path,test_bound_ids[index]),
				"a bounded keyboard source publishes before the next fixture");
			check(test_window_key(connection,KEY_A,1),
				"a bounded keyboard event is drained before the next fixture");
			input_report_key(&test_bound[index],KEY_A,false);
			input_sync(&test_bound[index]);
			check(test_window_key(connection,KEY_A,0),
				"a bounded keyboard release is drained before the next fixture");
		}
	}
	(void)test_wait_modes_has_id(window_path,test_bound_ids[0]);
	bound_full=bound_registered_count==TEST_BOUND_COUNT&&
		test_modes_has_id(window_path,test_bound_ids[0])&&
		test_window_modes(window_path,&reply)==0&&
		ipcbus_view_count(ipcbus_view_get(reply,"sources"))==64U&&
		!test_modes_has_id(window_path,test_bound_ids[TEST_BOUND_COUNT-1U]);
	check(bound_full,"the 65th role assignment hits the ENOSPC bound");
	#ifdef INPUT_IME_ROLE_BIT
	{
		window_device*windowdev=window_device_acquire_display(&test_fixture.device);
		if(windowdev){
			assignment_error=window_seat_assign_input(
				windowdev->seat,&test_bound[TEST_BOUND_COUNT-1U]);
			window_device_release_output(windowdev);
		}
	}
	#endif
	check(assignment_error==ENOSPC,
		"the production seat assignment returns ENOSPC for the 65th source");
	test_drain(connection);
	input_report_key(&test_bound[TEST_BOUND_COUNT-1U],KEY_A,true);
	input_sync(&test_bound[TEST_BOUND_COUNT-1U]);
	check(test_window_key(connection,KEY_A,1),
		"the 65th source keeps its ordinary production input route");
	input_report_key(&test_bound[TEST_BOUND_COUNT-1U],KEY_A,false);
	input_sync(&test_bound[TEST_BOUND_COUNT-1U]);
	check(test_window_key(connection,KEY_A,0),
		"the 65th source releases its ordinary production input route");
	test_drain(connection);

	check(test_modes_has_role(window_path,"physical")&&
		test_modes_has_role(window_path,"remote")&&
		test_modes_has_id(window_path,keyboard_id)&&
		test_modes_has_id(window_path,remote_id),
		"InputModes exposes assigned roles and source IDs through IPCBus");

	input_set_attached(&test_remote,false);
	check(test_wait_info_role_state(remote_path,"remote",false),
		"detached input Info withdraws its published IME role");
	check(test_wait_modes_id_state(window_path,remote_id,false)&&
		!test_modes_has_role(window_path,"remote"),
		"detached input is removed from the production InputModes snapshot");
	test_drain(connection);
	input_set_attached(&test_remote,true);
	check(test_wait_info_role_state(remote_path,"remote",true),
		"reattach publishes the input role before its next key report");
	input_report_key(&test_remote,KEY_LEFT,true);
	input_sync(&test_remote);
	check(test_window_key(connection,KEY_LEFT,1)&&
		test_wait_modes_id_state(window_path,remote_id,true)&&
		test_modes_has_role(window_path,"remote"),
		"reattached input restores its role after a fresh routed event");

out:
	if(client&&connection)(void)test_client_call(connection,window_path,"Close",client,NULL);
	ipcbus_ksub_destroy(subscription);
	if(controller_registered)(void)input_unregister_device(&test_controller);
	if(remote_registered)(void)input_unregister_device(&test_remote);
	if(keyboard_registered)(void)input_unregister_device(&test_keyboard);
	if(mouse_registered)(void)input_unregister_device(&test_mouse);
	if(lifetime_registered)(void)input_unregister_device(&test_lifetime);
	for(unsigned index=0;index<TEST_BOUND_COUNT;index++)
		if(test_bound_registered[index])
			(void)input_unregister_device(&test_bound[index]);
	if(second_display_registered)(void)display_device_unregister(&test_fixture_second.display);
	if(display_registered)(void)display_device_unregister(&test_fixture.display);
	ipcbus_kconn_destroy(connection);
	return failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_seat_ime,"window-seat-ime",
	"window seat IME IPCBus role assignment self test",
	window_seat_ime_selftest,SELFTEST_DEFAULT
);
