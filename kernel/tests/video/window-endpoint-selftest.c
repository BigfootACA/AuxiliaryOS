/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task-api.h>
#include<kernel/task/exec.h>
#include<kernel/task/handoff.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-frame.h>
#include"../../video/window/device-private.h"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include"../../drivers/interaction/display/core/display/frame-private.h"
#include"video-selftest/video-selftest-private.h"
#include<stdio.h>

typedef struct window_endpoint_test_output{
	window_device*window;
	display_record record;
	char path[WINDOW_BUS_PATH_MAX];
}window_endpoint_test_output;

static display_test_state endpoint_states[2];
static device endpoint_devices[2];
static uint8_t endpoint_pixels[2][16];
static unsigned endpoint_reserved[4];
static window_endpoint_test_output endpoint_outputs[2];
static display_record endpoint_inventory[16];

static int window_endpoint_property_read_as(
	const char*path,uint64_t bus,uint32_t uid,uint32_t gid,uint64_t*id
);

typedef struct window_endpoint_read_task{
	char path[WINDOW_BUS_PATH_MAX];
	uint64_t bus;
	uint32_t uid,gid;
	uint64_t id;
	int result;
	completion done;
}window_endpoint_read_task;

typedef struct window_endpoint_read_gate{
	completion entered,release;
	bool entered_once;
	bool lock_held,lifetime_lock_held;
}window_endpoint_read_gate;

typedef struct window_endpoint_close_task{
	window_client*client;
	completion started,done;
}window_endpoint_close_task;

static int window_endpoint_read_worker(void*private){
	window_endpoint_read_task*task=private;
	task->result=window_endpoint_property_read_as(
		task->path,task->bus,task->uid,task->gid,&task->id);
	complete_all(&task->done);
	return 0;
}

static task*window_endpoint_start_read(window_endpoint_read_task*read){
	task*worker=task_create_kernel_ex("window-endpoint-read",window_endpoint_read_worker,
		read,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	return worker;
}

static void window_endpoint_read_gate_fn(window_device*windowdev,void*private){
	window_endpoint_read_gate*gate=private;
	if(__atomic_exchange_n(&gate->entered_once,true,__ATOMIC_ACQ_REL))return;
	gate->lock_held=mutex_is_locked(&windowdev->lock);
	gate->lifetime_lock_held=mutex_is_locked(&windowdev->endpoint_lifetime_lock);
	complete_all(&gate->entered);
	(void)wait_for_completion_uninterruptible(&gate->release);
}

static int window_endpoint_close_worker(void*private){
	window_endpoint_close_task*task=private;
	complete_all(&task->started);
	window_client_close_held(task->client);
	complete_all(&task->done);
	return 0;
}

static task*window_endpoint_start_close(window_endpoint_close_task*close){
	task*worker=task_create_kernel_ex("window-endpoint-close",window_endpoint_close_worker,
		close,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	return worker;
}

static bool window_endpoint_client_listed(window_device*windowdev,window_client*client){
	uintn_t flags=spinlock_lock_irqsave(&windowdev->clients_lock);
	bool listed=false;
	for(window_client*at=windowdev->clients;at;at=at->next)if(at==client){listed=true;break;}
	spinlock_unlock_irqrestore(&windowdev->clients_lock,flags);
	return listed;
}

static ipcbus_property*window_endpoint_property_ref(const char*path){
	ipcbus_entry*entry=NULL;
	ipcbus_property*property=NULL;
	if(ipcbus_entry_get(IPCBUS_KIND_PROPERTY,path,"DisplayEndpointId",false,&entry)||!entry)return NULL;
	spinlock_lock(&entry->lock);
	if(entry->prop)property=ipcbus_property_get(entry->prop);
	spinlock_unlock(&entry->lock);
	ipcbus_entry_put(entry);
	return property;
}

static void window_endpoint_check(bool valid,const char*message){
	check(valid,message);
}

static void window_endpoint_real_syscall_test(const char*path){
	char*argv[]={"gui-window-client-selftest","--real-endpoint",(char*)path,NULL};
	char*envp[]={"PATH=/bin",NULL};
	task*child=user_task_create_args("window-endpoint-real","/bin/ktests",argv,envp);
	int code=-1,r;
	window_endpoint_check(child!=NULL,"start the real endpoint syscall selftest");
	if(!child)return;
	r=task_start(child);
	if(r){user_task_discard(child);window_endpoint_check(false,"start the real endpoint syscall task");return;}
	r=task_join_handoff(child,&code);
	window_endpoint_check(!r&&!code,
		"the real endpoint syscall owner and foreign reads pass");
}

static bool window_endpoint_property(const char*path,uint64_t*id){
	uint64_t value[8];
	size_t length=0;
	ipcbus_view view;
	int64_t number;
	if(ipcbus_kproperty_get(path,"DisplayEndpointId",value,sizeof(value),&length,NULL))return false;
	view=ipcbus_view_root(value,length,NULL);
	if(!ipcbus_view_int(view,&number)||number<=0)return false;
	*id=(uint64_t)number;
	return true;
}

static int window_endpoint_property_read_as(
	const char*path,uint64_t bus,uint32_t uid,uint32_t gid,uint64_t*id
){
	ipcbus_kread read={.bus=bus,.kernel=false};
	ipcbus_writer writer;
	const void*data;
	size_t length=0;
	perm_cred cred={.uid=uid,.gid=gid,.bus=bus};
	ipcbus_view root;
	ipcbus_view endpoint;
	int64_t number;
	int count=0,r;
	security_subject_capture(NULL,&cred.security);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	r=ipcbus_property_read_path(path,&cred,&read,&writer,&count);
	if(!r)ipcbus_write_map_end(&writer);
	if(!r)r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r){
		root=ipcbus_view_root(data,length,NULL);
		endpoint=ipcbus_view_get(root,"DisplayEndpointId");
		if(!count||!endpoint.at)r=EACCES;
		else if(!ipcbus_view_int(endpoint,&number)||number<=0)r=EPROTO;
		else *id=(uint64_t)number;
	}
	ipcbus_writer_fini(&writer);
	return r;
}

static void window_endpoint_registration_failures(device*display){
	window_device*missing=calloc(1,sizeof(*missing));
	window_device*conflict=calloc(1,sizeof(*conflict));
	ipcbus_kchannel*events=NULL;
	uint64_t value[8];
	size_t length=0;
	if(!missing||!conflict){
		window_endpoint_check(false,"allocate registration failure fixtures");
		free(missing);
		free(conflict);
		return;
	}
	mutex_init(&missing->lock,"window-endpoint-missing");
	strlcpy(missing->path,"/kernel/window/endpoint-missing",sizeof(missing->path));
	window_endpoint_check(
		window_bus_register(missing)==ENODEV&&
		ipcbus_kproperty_get(missing->path,"DisplayEndpointId",value,sizeof(value),&length,NULL)==ENOENT,
		"a window without a display endpoint leaves no property");
	mutex_init(&conflict->lock,"window-endpoint-conflict");
	conflict->display=display;
	strlcpy(conflict->path,"/kernel/window/endpoint-conflict",sizeof(conflict->path));
	window_endpoint_check(
		!ipcbus_kchannel_create(conflict->path,"Events",&events),
		"create a later registration conflict");
	window_endpoint_check(
		window_bus_register(conflict)==EEXIST&&
		ipcbus_kproperty_get(conflict->path,"DisplayEndpointId",value,sizeof(value),&length,NULL)==ENOENT,
		"a later bus registration failure rolls back the endpoint property");
	if(events)ipcbus_kchannel_destroy(events);
	free(missing);
	free(conflict);
}

static int window_endpoint_frame_call(
	ipcbus_kconn*conn,const char*path,const char*method,uint64_t client,
	uint64_t generation,void*reply,size_t capacity,size_t*length,int*status
){
	uint64_t storage[128];
	ipcbus_writer writer;
	const void*data;
	size_t size;
	ipcbus_writer_init(&writer,storage,sizeof(storage));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"client");
	ipcbus_write_int(&writer,(int64_t)client);
	ipcbus_write_key(&writer,"generation");
	ipcbus_write_int(&writer,(int64_t)generation);
	ipcbus_write_key(&writer,"cookie");
	ipcbus_write_int(&writer,77);
	ipcbus_write_key(&writer,"earliest_ns");
	ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&data,&size);
	if(!r)r=selftest_wait_call(conn,path,method,data,size,reply,capacity,length,status,0);
	ipcbus_writer_fini(&writer);
	return r;
}

static __attribute__((noinline)) void window_endpoint_frame_path_test(
	window_endpoint_test_output*output,device*display,
	ipcbus_kconn*owner,ipcbus_kconn*foreign
){
	display_test_state*state=display?display->data:NULL;
	ipcbus_ksub*subscription=NULL;
	uint64_t reply[256];
	char path[96];
	size_t length=0,count=0;
	int status=0,r;
	int64_t client=0,generation=0;
	uint64_t endpoint_id=0;
	struct ipcbus_recv_ent event;
	ipcbus_view value;
	if(!output||!display||!state||!owner||!foreign)return;
	window_endpoint_check(window_endpoint_property(output->path,&endpoint_id),
		"read endpoint identity before composing its display path");
	snprintf(path,sizeof(path),"/kernel/display/output%llu",
		(unsigned long long)endpoint_id);
	window_endpoint_check(endpoint_id==output->record.id,
		"endpoint identity selects the display output path");
	/* The real IPC path is tied to D, while the window owner remains bus-scoped. */
	r=ipcbus_kconn_subscribe(owner,path,"events",1,&subscription);
	window_endpoint_check(!r,"create real display IPC peers for the endpoint");
	if(r)goto out;
	r=window_endpoint_frame_call(owner,path,"Open",0,0,reply,sizeof(reply),&length,&status);
	value=ipcbus_view_root(reply,length,NULL);
	window_endpoint_check(!r&&!status&&
		ipcbus_view_int(ipcbus_view_get(value,"client"),&client)&&client>0&&
		ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation)&&generation>0,
		"the endpoint path opens a real display frame client");
	if(r||status)goto out;
	r=window_endpoint_frame_call(foreign,path,"GetState",(uint64_t)client,
		(uint64_t)generation,reply,sizeof(reply),&length,&status);
	window_endpoint_check(!r&&status==-ENOENT,
		"a foreign bus cannot read another app's display timing handle");
	r=window_endpoint_frame_call(owner,path,"RequestFrame",(uint64_t)client,
		(uint64_t)generation,reply,sizeof(reply),&length,&status);
	window_endpoint_check(!r&&!status,"the owner requests a frame through the endpoint path");
	if(!r&&!status){
		display_frame_tick(display,DISPLAY_FRAME_TE,display_frame_now_ns());
		flush_work(&state->display.frame_clock->work);
		for(;;){
			r=selftest_wait_recv(owner,NULL,0,&event,1,&count);
			if(r||!count||event.type==IPCBUS_MSG_EVENT)break;
			uint32_t release=event.handle;
			(void)ipcbus_kconn_recv(owner,&release,1,NULL,0,0,&count);
		}
		value=count?ipcbus_kconn_value(owner,&event):(ipcbus_view){0};
		int64_t output_id=0,cookie=0;
		const char*type=ipcbus_view_string(ipcbus_view_get(value,"type"),NULL);
		window_endpoint_check(!r&&count&&event.type==IPCBUS_MSG_EVENT&&
			type&&!strcmp(type,"Frame")&&
			ipcbus_view_int(ipcbus_view_get(value,"output_id"),&output_id)&&
			(uint64_t)output_id==output->record.id&&
			ipcbus_view_int(ipcbus_view_get(value,"cookie"),&cookie)&&cookie==77,
			"only the display selected by D returns the tick grant");
		if(count){
			uint32_t release=event.handle;
			(void)ipcbus_kconn_recv(owner,&release,1,NULL,0,0,&count);
		}
	}
	if(owner&&client>0)(void)window_endpoint_frame_call(owner,path,"Close",
		(uint64_t)client,(uint64_t)generation,reply,sizeof(reply),&length,&status);
out:
	ipcbus_ksub_destroy(subscription);
}

typedef struct window_endpoint_bus_task{
	ipcbus_kconn*bus;
	completion done;
}window_endpoint_bus_task;

static int window_endpoint_bus_worker(void*private){
	window_endpoint_bus_task*task=private;
	ipcbus_kconn_destroy(task->bus);
	complete_all(&task->done);
	return 0;
}

/*
 * A client's owner ends: its bus going tells the client, while a worker
 * closes the same client. Both are at the lifetime lock, the worker first,
 * so it may not wait for the bus to finish telling with the lock held.
 */
static void window_endpoint_owner_exit_test(window_device*windowdev){
	static window_endpoint_bus_task gone;
	static window_endpoint_close_task close;
	static ipcbus_kcall call;
	mutex*lifetime=&windowdev->endpoint_lifetime_lock;
	ipcbus_conn*conn;
	task*closer=NULL,*bus=NULL;
	size_t waiters=0;
	memzero(&gone,sizeof(gone));
	memzero(&close,sizeof(close));
	memzero(&call,sizeof(call));
	completion_init(&gone.done,"window-endpoint-bus-gone");
	completion_init(&close.started,"window-endpoint-exit-started");
	completion_init(&close.done,"window-endpoint-exit-done");
	if(ipcbus_kconn_create(IPCBUS_POOL_MIN,&gone.bus)){
		window_endpoint_check(false,"create the bus of an owner that ends");
		return;
	}
	conn=(ipcbus_conn*)gone.bus;
	call.caller=conn;
	if(window_client_create(windowdev,conn->id,33,33,0,0,AUX_ROLE_NONE,NULL,&close.client)||
		window_client_watch(close.client,&call)){
		window_endpoint_check(false,"create a client that watches its owner's bus");
		if(close.client)window_client_close_held(close.client);
		ipcbus_kconn_destroy(gone.bus);
		return;
	}
	(void)mutex_lock_uninterruptible(lifetime);
	closer=window_endpoint_start_close(&close);
	window_endpoint_check(closer!=NULL,"start closing the client of an owner that ends");
	if(closer)selftest_wait_loop("the closing worker waits for the lifetime lock"){
		waiters=__atomic_load_n(&lifetime->wait.waiters.count,__ATOMIC_ACQUIRE);
		if(waiters)break;
		task_yield();
	}
	bus=task_create_kernel_ex("window-endpoint-bus",window_endpoint_bus_worker,
		&gone,TASK_PRIORITY_DEFAULT,false);
	if(bus&&task_start(bus)){task_free(bus);bus=NULL;}
	window_endpoint_check(bus!=NULL,"start closing the bus of an owner that ends");
	if(bus)selftest_wait_loop("the bus going waits for the lifetime lock too"){
		if(__atomic_load_n(&lifetime->wait.waiters.count,__ATOMIC_ACQUIRE)>waiters)break;
		task_yield();
	}
	mutex_unlock(lifetime);
	if(closer)window_endpoint_check(!selftest_wait_completion(&close.done)&&!selftest_task_join(closer,NULL),
		"closing a client does not wait for its bus with the lifetime lock held");
	if(bus)window_endpoint_check(!selftest_wait_completion(&gone.done)&&!selftest_task_join(bus,NULL),
		"the bus of an owner that ends finishes going");
	else ipcbus_kconn_destroy(gone.bus);
}

void test_window_endpoint_property(void){
	display_test_state*states=endpoint_states;
	device*devices=endpoint_devices;
	uint8_t(*pixels)[16]=endpoint_pixels;
	unsigned*reserved=endpoint_reserved;
	window_endpoint_test_output*outputs=endpoint_outputs;
	static window_client*owner_a,*owner_b;
	static ipcbus_kconn*app_a_bus,*app_b_bus;
	static size_t output_count,cursor;
	static size_t inventory_written,inventory_total,fixture_inventory_count;
	static bool registered[2];
	static int result;
	owner_a=NULL,owner_b=NULL,app_a_bus=NULL,app_b_bus=NULL;
	output_count=0,cursor=0;
	inventory_written=0,inventory_total=0,fixture_inventory_count=0;
	memzero(registered,sizeof(registered));
	result=0;
	memzero(states,sizeof(endpoint_states));
	memzero(devices,sizeof(endpoint_devices));
	memzero(pixels,sizeof(endpoint_pixels));
	memzero(outputs,sizeof(endpoint_outputs));
	for(size_t index=0;index<ARRAY_SIZE(endpoint_reserved);index++){
		if((result=window_device_registry_reserve(&reserved[index]))!=0){
			check(false,"reserve slots for a deliberately nonmatching window index");
			goto out;
		}
	}
	for(size_t index=0;index<ARRAY_SIZE(endpoint_states);index++){
		states[index].modes[0]=(display_mode){
			.id=0,.width=2,.height=2,.stride=8,
			.buffer_length=sizeof(pixels[index]),.format=FORMAT_RGBA8888,
			.refresh_millihz=60000,
		};
		devices[index]=(device){
			.driver=&display_test_driver.driver,.data=&states[index],.status=DEVICE_STARTED,
		};
		strlcpy(devices[index].id,index?"window-endpoint-1":"window-endpoint-0",
			sizeof(devices[index].id));
		result=display_device_init(&states[index].display,&devices[index],pixels[index],
			sizeof(pixels[index]),states[index].modes,1,0);
		window_endpoint_check(!result,"two displays publish window outputs");
		if(result)goto out;
		registered[index]=true;
	}
	for(unsigned attempt=0;attempt<100&&output_count<ARRAY_SIZE(endpoint_outputs);attempt++){
		cursor=0;
		while(output_count<ARRAY_SIZE(endpoint_outputs)){
			window_device*window=window_device_acquire_next_output(&cursor);
			if(!window)break;
			bool seen=false;
			for(size_t previous=0;previous<output_count;previous++)
				if(endpoint_outputs[previous].window==window)seen=true;
			if(seen){
				window_device_release_output(window);
				continue;
			}
		bool ours=false;
		for(size_t index=0;index<ARRAY_SIZE(endpoint_devices);index++)if(window->display==&devices[index]){
			outputs[output_count].window=window;
			ours=true;
			window_endpoint_check(
				!display_endpoint_record_get(states[index].display.endpoint,&outputs[output_count].record),
				"window output keeps the display endpoint record"
			);
			output_count++;
			break;
		}
		if(!ours)window_device_release_output(window);
		}
		if(output_count<ARRAY_SIZE(endpoint_outputs))task_msleep(1);
	}
	window_endpoint_check(output_count==ARRAY_SIZE(endpoint_outputs),"both fixture windows are enumerable");
	window_endpoint_registration_failures(&devices[0]);
	window_endpoint_check(
		!display_inventory_snapshot(endpoint_inventory,ARRAY_SIZE(endpoint_inventory),
			&inventory_written,&inventory_total),
		"display inventory snapshot includes the fixture endpoints"
	);
	for(size_t index=0;index<inventory_written;index++)
		if(!strncmp(endpoint_inventory[index].device_id,"window-endpoint-",sizeof("window-endpoint-")-1))
			fixture_inventory_count++;
	window_endpoint_check(
		fixture_inventory_count==ARRAY_SIZE(endpoint_outputs)&&inventory_total>=ARRAY_SIZE(endpoint_outputs),
		"display inventory finds both fixture endpoints"
	);
	for(size_t index=0;index<output_count;index++){
		uint64_t id=0;
		int32_t status=0;
		ipcbus_writer*writer=malloc(sizeof(*writer));
		const void*data=NULL;
		size_t length=0;
		window_endpoint_check(writer!=NULL,"allocate an endpoint property writer");
		if(!writer)continue;
		strlcpy(outputs[index].path,outputs[index].window->path,sizeof(outputs[index].path));
		window_endpoint_check(
			window_endpoint_property(outputs[index].path,&id)&&id==outputs[index].record.id,
			"DisplayEndpointId names the window's actual display endpoint"
		);
		ipcbus_writer_init(writer,NULL,0);
		ipcbus_write_int(writer,(int64_t)id);
		if(!ipcbus_writer_finish(writer,&data,&length))
			window_endpoint_check(
				ipcbus_kproperty_write(outputs[index].path,"DisplayEndpointId",data,
					length,0,&status)==EACCES,
				"DisplayEndpointId rejects writes"
			);
		else window_endpoint_check(false,"encode a DisplayEndpointId write");
		ipcbus_writer_fini(writer);
		free(writer);
		window_endpoint_check(
			outputs[index].window->index!=(unsigned)outputs[index].record.id,
			"window slot is not used as a display endpoint id"
		);
	}
	if(output_count==ARRAY_SIZE(endpoint_outputs)){
		uint64_t owner_id=0;
		uint64_t app_a_id,app_b_id;
		uint64_t*output_reply=malloc(256*sizeof(*output_reply));
		size_t output_reply_length=0;
		int output_status=0;
		ipcbus_view output_list;
		ipcbus_entry*entry=NULL;
		uint32_t mode=0;
		uint32_t uid=UINT32_MAX,gid=UINT32_MAX;
		if(!ipcbus_entry_get(IPCBUS_KIND_PROPERTY,outputs[0].path,
			"DisplayEndpointId",false,&entry)&&entry&&entry->prop){
			spinlock_lock(&entry->lock);
			mode=entry->prop->perm.mode;
			uid=entry->prop->perm.uid;
			gid=entry->prop->perm.gid;
			spinlock_unlock(&entry->lock);
		}
		window_endpoint_check(entry&&mode==0440&&uid==0&&gid==0,
			"DisplayEndpointId is root-owned with mode 0440");
		if(entry)ipcbus_entry_put(entry);
		window_endpoint_check(!ipcbus_kconn_create(IPCBUS_POOL_MIN,&app_a_bus)&&
			!ipcbus_kconn_create(IPCBUS_POOL_MIN,&app_b_bus),
			"create two application buses with distinct kernel-stamped identities");
		app_a_id=app_a_bus?((ipcbus_conn*)app_a_bus)->id:0;
		app_b_id=app_b_bus?((ipcbus_conn*)app_b_bus)->id:0;
		window_endpoint_check(app_a_id&&app_b_id&&app_a_id!=app_b_id,
			"application buses have different identities");
		window_endpoint_check(!window_client_create(outputs[0].window,app_a_id,11,11,0,0,AUX_ROLE_NONE,NULL,&owner_a),
			"create the first app window owner");
		window_endpoint_check(!window_client_create(outputs[1].window,app_b_id,22,22,0,0,AUX_ROLE_NONE,NULL,&owner_b),
			"create the second app window owner");
		window_endpoint_real_syscall_test(outputs[0].path);
		window_endpoint_check(output_reply&&
			!ipcbus_kconn_call(app_a_bus,"/kernel/window","Outputs",NULL,0,
			output_reply,256*sizeof(*output_reply),&output_reply_length,&output_status,0)&&!output_status,
			"an app may use Outputs for discovery without gaining endpoint identity access");
		output_list=output_reply?ipcbus_view_root(output_reply,output_reply_length,NULL):(ipcbus_view){0};
		if(ipcbus_view_type(output_list)==IPCBUS_TYPE_MAP)
			output_list=ipcbus_view_get(output_list,"outputs");
		bool listed_b=false;
		if(ipcbus_view_type(output_list)==IPCBUS_TYPE_ARRAY)
			for(size_t index=0;index<ipcbus_view_count(output_list);index++){
				const char*path=ipcbus_view_string(
					ipcbus_view_get(ipcbus_view_at(output_list,index),"path"),NULL);
				if(path&&!strcmp(path,outputs[1].path))listed_b=true;
			}
		window_endpoint_check(listed_b,
			"Outputs discovery exposes paths without exposing another app's identity");
		window_endpoint_check(
			!window_endpoint_property_read_as(outputs[0].path,app_a_id,0,0,&owner_id)&&owner_id==outputs[0].record.id,
			"an owner bus reads its own endpoint identity");
		window_endpoint_check(
			window_endpoint_property_read_as(outputs[0].path,app_b_id,0,0,&owner_id)==EACCES,
			"another app cannot read the first window endpoint identity");
		window_endpoint_check(
			!window_endpoint_property_read_as(outputs[1].path,app_b_id,0,0,&owner_id)&&owner_id==outputs[1].record.id,
			"the second owner reads only its own endpoint identity");
		window_endpoint_check(
			window_endpoint_property_read_as(outputs[1].path,app_a_id,0,0,&owner_id)==EACCES,
			"the first app cannot read the second window endpoint identity");
		window_endpoint_check(
			window_endpoint_property_read_as(outputs[0].path,app_a_id,1000,1000,&owner_id)==EACCES,
			"a non-root caller is denied by the root-owned 0440 property");
		/* Two buses must never share a caller-sensitive getter result. */
		{
			window_endpoint_read_gate gate={0};
			window_endpoint_read_task first={.bus=app_a_id,.uid=0,.gid=0};
			window_endpoint_read_task second={.bus=app_b_id,.uid=0,.gid=0};
			ipcbus_property*property;
			task*first_worker=NULL,*second_worker=NULL;
			strlcpy(first.path,outputs[0].path,sizeof(first.path));
			strlcpy(second.path,outputs[0].path,sizeof(second.path));
			completion_init(&gate.entered,"window-endpoint-read-entered");
			completion_init(&gate.release,"window-endpoint-read-release");
			completion_init(&first.done,"window-endpoint-first-done");
			completion_init(&second.done,"window-endpoint-second-done");
			property=window_endpoint_property_ref(outputs[0].path);
			outputs[0].window->endpoint_read_hook=window_endpoint_read_gate_fn;
			outputs[0].window->endpoint_read_hook_data=&gate;
			first_worker=window_endpoint_start_read(&first);
			window_endpoint_check(first_worker&&!selftest_wait_completion(&gate.entered),
				"first endpoint reader enters the caller-sensitive getter");
			second_worker=window_endpoint_start_read(&second);
			window_endpoint_check(second_worker!=NULL,
				"foreign endpoint reader starts while the owner getter is in flight");
			if(property){
				unsigned waiters=0;
				selftest_wait_loop_state("endpoint getter has two caller waiters",
					"read_waiters=%u",waiters){
					spinlock_lock(&property->read_state);
					waiters=property->read_waiters;
					spinlock_unlock(&property->read_state);
					if(waiters>=2)break;
					task_yield();
				}
			}
			complete_all(&gate.release);
			if(first_worker)window_endpoint_check(!selftest_wait_completion(&first.done),
				"owner endpoint reader completes after the getter release");
			if(second_worker)window_endpoint_check(!selftest_wait_completion(&second.done),
				"foreign endpoint reader completes after the getter release");
			if(first_worker)window_endpoint_check(!selftest_task_join(first_worker,NULL)&&
				!first.result&&first.id==outputs[0].record.id,
				"owner keeps its endpoint identity during an overlapping read");
			if(second_worker)window_endpoint_check(!selftest_task_join(second_worker,NULL)&&
				second.result==EACCES,
				"foreign bus cannot reuse the owner's in-flight endpoint identity");
			outputs[0].window->endpoint_read_hook=NULL;
			outputs[0].window->endpoint_read_hook_data=NULL;
			if(property)ipcbus_property_put(property);
		}
	/* A foreign getter must not make its EACCES result the owner's result. */
	{
		window_endpoint_read_gate gate={0};
		window_endpoint_read_task foreign={.bus=app_b_id,.uid=0,.gid=0};
		window_endpoint_read_task owner={.bus=app_a_id,.uid=0,.gid=0};
		ipcbus_property*property;
		task*foreign_worker=NULL,*owner_worker=NULL;
		strlcpy(foreign.path,outputs[0].path,sizeof(foreign.path));
		strlcpy(owner.path,outputs[0].path,sizeof(owner.path));
		completion_init(&gate.entered,"window-endpoint-b-first-entered");
		completion_init(&gate.release,"window-endpoint-b-first-release");
		completion_init(&foreign.done,"window-endpoint-b-first-foreign-done");
		completion_init(&owner.done,"window-endpoint-b-first-owner-done");
		property=window_endpoint_property_ref(outputs[0].path);
		outputs[0].window->endpoint_read_hook=window_endpoint_read_gate_fn;
		outputs[0].window->endpoint_read_hook_data=&gate;
		foreign_worker=window_endpoint_start_read(&foreign);
		window_endpoint_check(foreign_worker&&!selftest_wait_completion(&gate.entered),
			"foreign endpoint getter enters before the owner joins");
		owner_worker=window_endpoint_start_read(&owner);
		window_endpoint_check(owner_worker!=NULL,
			"owner endpoint reader joins a foreign getter in flight");
		if(property){
			unsigned waiters=0;
			selftest_wait_loop_state("B-first getter has two caller waiters",
				"read_waiters=%u",waiters){
				spinlock_lock(&property->read_state);
				waiters=property->read_waiters;
				spinlock_unlock(&property->read_state);
				if(waiters>=2)break;
				task_yield();
			}
		}
		complete_all(&gate.release);
		if(foreign_worker)window_endpoint_check(!selftest_wait_completion(&foreign.done),
			"foreign B-first endpoint reader completes after release");
		if(owner_worker)window_endpoint_check(!selftest_wait_completion(&owner.done),
			"owner B-first endpoint reader completes after release");
		if(foreign_worker)window_endpoint_check(!selftest_task_join(foreign_worker,NULL)&&
			foreign.result==EACCES,
			"foreign B-first getter is denied by endpoint ownership");
		if(owner_worker)window_endpoint_check(!selftest_task_join(owner_worker,NULL)&&
			!owner.result&&owner.id==outputs[0].record.id,
			"owner retries in its own context after foreign EACCES");
		outputs[0].window->endpoint_read_hook=NULL;
		outputs[0].window->endpoint_read_hook_data=NULL;
		if(property)ipcbus_property_put(property);
	}
	/* Caller-scoped refreshes do not give up when several foreign buses join. */
	{
		enum{CHURN=5};
		static ipcbus_kconn*foreign_bus[CHURN];
		static uint64_t foreign_id[CHURN];
		static window_endpoint_read_task foreign[CHURN],owner;
		static task*foreign_worker[CHURN],*owner_worker;
		static window_endpoint_read_gate gate;
		static ipcbus_property*property;
		unsigned started=0;
		memzero(foreign_bus,sizeof(foreign_bus));
		memzero(foreign_id,sizeof(foreign_id));
		memzero(foreign,sizeof(foreign));
		memzero(foreign_worker,sizeof(foreign_worker));
		memzero(&owner,sizeof(owner));
		memzero(&gate,sizeof(gate));
		property=NULL,owner_worker=NULL;
		owner.bus=app_a_id,owner.uid=0,owner.gid=0;
		strlcpy(owner.path,outputs[0].path,sizeof(owner.path));
		completion_init(&gate.entered,"window-endpoint-churn-entered");
		completion_init(&gate.release,"window-endpoint-churn-release");
		completion_init(&owner.done,"window-endpoint-churn-owner-done");
		for(unsigned index=0;index<CHURN;index++){
			completion_init(&foreign[index].done,"window-endpoint-churn-done");
			window_endpoint_check(
				!ipcbus_kconn_create(IPCBUS_POOL_MIN,&foreign_bus[index]),
				"create a caller for the endpoint refresh churn");
			if(!foreign_bus[index])continue;
			foreign_id[index]=((ipcbus_conn*)foreign_bus[index])->id;
			foreign[index].bus=foreign_id[index],foreign[index].uid=0,foreign[index].gid=0;
			strlcpy(foreign[index].path,outputs[0].path,sizeof(foreign[index].path));
		}
		property=window_endpoint_property_ref(outputs[0].path);
		outputs[0].window->endpoint_read_hook=window_endpoint_read_gate_fn;
		outputs[0].window->endpoint_read_hook_data=&gate;
		for(unsigned index=0;index<CHURN;index++){
			if(!foreign_bus[index])continue;
			foreign_worker[index]=window_endpoint_start_read(&foreign[index]);
			if(foreign_worker[index])started++;
			if(index==0)window_endpoint_check(
				foreign_worker[index]&&!selftest_wait_completion(&gate.entered),
				"caller churn starts with a gated foreign getter");
		}
		owner_worker=window_endpoint_start_read(&owner);
		if(property){
			unsigned waiters=0;
			selftest_wait_loop_state("caller churn has all refresh waiters",
				"read_waiters=%u",waiters){
				spinlock_lock(&property->read_state);
				waiters=property->read_waiters;
				spinlock_unlock(&property->read_state);
				if(waiters>=started+(owner_worker?1U:0U))break;
				task_yield();
			}
		}
		complete_all(&gate.release);
		for(unsigned index=0;index<CHURN;index++)if(foreign_worker[index])
			window_endpoint_check(!selftest_wait_completion(&foreign[index].done),
				"foreign caller churn reader completes");
		if(owner_worker)window_endpoint_check(!selftest_wait_completion(&owner.done),
			"owner caller churn reader completes");
		for(unsigned index=0;index<CHURN;index++)if(foreign_worker[index])
			window_endpoint_check(!selftest_task_join(foreign_worker[index],NULL)&&
				foreign[index].result==EACCES,
				"foreign caller churn reader gets its own EACCES");
		if(owner_worker)window_endpoint_check(!selftest_task_join(owner_worker,NULL)&&
			!owner.result&&owner.id==outputs[0].record.id,
			"owner caller churn reader never gives up with EAGAIN");
		outputs[0].window->endpoint_read_hook=NULL;
		outputs[0].window->endpoint_read_hook_data=NULL;
		if(property)ipcbus_property_put(property);
		for(unsigned index=0;index<CHURN;index++)
			if(foreign_bus[index])ipcbus_kconn_destroy(foreign_bus[index]);
	}
		/* A teardown started during a read must wait for the endpoint lifetime lock. */
		{
			window_endpoint_read_gate gate={0};
			window_endpoint_read_task read={.bus=app_a_id,.uid=0,.gid=0};
			window_endpoint_close_task close={.client=owner_a};
			task*reader=NULL,*closer=NULL;
			strlcpy(read.path,outputs[0].path,sizeof(read.path));
			completion_init(&gate.entered,"window-endpoint-teardown-entered");
			completion_init(&gate.release,"window-endpoint-teardown-release");
			completion_init(&read.done,"window-endpoint-teardown-read-done");
			completion_init(&close.started,"window-endpoint-close-started");
			completion_init(&close.done,"window-endpoint-close-done");
			outputs[0].window->endpoint_read_hook=window_endpoint_read_gate_fn;
			outputs[0].window->endpoint_read_hook_data=&gate;
			reader=window_endpoint_start_read(&read);
			window_endpoint_check(reader&&!selftest_wait_completion(&gate.entered),
				"endpoint read enters before client teardown");
			closer=window_endpoint_start_close(&close);
			window_endpoint_check(closer&&!selftest_wait_completion(&close.started),
				"client teardown starts while endpoint read is held");
			window_endpoint_check(window_endpoint_client_listed(outputs[0].window,owner_a)&&
				gate.lock_held&&gate.lifetime_lock_held&&close.done.done==0,
				"endpoint read holds the lifetime lock against client teardown");
			complete_all(&gate.release);
			if(reader)window_endpoint_check(!selftest_wait_completion(&read.done),
				"endpoint read completes after teardown is released");
			selftest_wait_loop("client teardown reaches the ownership unlink"){
				if(!window_endpoint_client_listed(outputs[0].window,owner_a))break;
				task_yield();
			}
			if(closer)window_endpoint_check(!selftest_wait_completion(&close.done),
				"client teardown completes after endpoint read");
			if(reader)window_endpoint_check(!selftest_task_join(reader,NULL)&&!read.result,
				"owner read remains a complete endpoint transaction");
			if(closer)window_endpoint_check(!selftest_task_join(closer,NULL),
				"teardown worker joins after the endpoint read");
			outputs[0].window->endpoint_read_hook=NULL;
			outputs[0].window->endpoint_read_hook_data=NULL;
			owner_a=NULL;
		}
		window_endpoint_owner_exit_test(outputs[0].window);
		window_endpoint_frame_path_test(&outputs[1],&devices[1],app_b_bus,app_a_bus);
		free(output_reply);
	}
	if(output_count==ARRAY_SIZE(endpoint_outputs)){
		window_endpoint_check(
			outputs[0].record.id!=outputs[1].record.id,
			"two windows retain distinct endpoint identities"
		);
		for(size_t index=0;index<inventory_written;index++)
			if(!strcmp(endpoint_inventory[index].device_id,"window-endpoint-1"))
				window_endpoint_check(
					index==0&&endpoint_inventory[index].id==outputs[1].record.id,
					"display inventory order is independent of window slot order"
				);
	}
	out:
	if(owner_a)window_client_close_held(owner_a);
	if(owner_b)window_client_close_held(owner_b);
	ipcbus_kconn_destroy(app_a_bus);
	ipcbus_kconn_destroy(app_b_bus);
	for(size_t index=0;index<ARRAY_SIZE(endpoint_outputs);index++)
		if(outputs[index].window)window_device_release_output(outputs[index].window);
	for(size_t index=0;index<ARRAY_SIZE(endpoint_states);index++)
		if(registered[index]){
			int r=display_device_unregister(&states[index].display);
			registered[index]=false;
			if(!result)result=r;
		}
	for(size_t index=0;index<output_count;index++)
		window_endpoint_check(
			ipcbus_kproperty_get(outputs[index].path,"DisplayEndpointId",NULL,0,&cursor,NULL)==ENOENT,
			"window endpoint property is removed with its output"
		);
	if(!result){
		uint64_t old_id=outputs[0].record.id,new_id=0;
		display_record replacement_record={0};
		window_device*replacement=NULL;
		result=display_device_init(&states[0].display,&devices[0],pixels[0],sizeof(pixels[0]),
			states[0].modes,1,0);
		registered[0]=!result;
		window_endpoint_check(!result,"re-add a display after removing its window output");
		for(unsigned attempt=0;attempt<100&&!replacement;attempt++){
			cursor=0;
			while((replacement=window_device_acquire_next_output(&cursor)))
				if(replacement->display==&devices[0])break;
			else window_device_release_output(replacement),replacement=NULL;
			if(!replacement)task_msleep(1);
		}
		window_endpoint_check(
			replacement&&window_endpoint_property(replacement->path,&new_id)&&
			!display_endpoint_record_get(states[0].display.endpoint,&replacement_record)&&
			!strcmp(replacement->path,outputs[0].path)&&new_id==replacement_record.id&&new_id!=old_id,
			"reusing a window slot publishes the new endpoint identity"
		);
		if(replacement)window_device_release_output(replacement);
		if(registered[0]){
			int r=display_device_unregister(&states[0].display);
			registered[0]=false;
			if(!result)result=r;
		}
		window_endpoint_check(
			ipcbus_kproperty_get(outputs[0].path,"DisplayEndpointId",NULL,0,&cursor,NULL)==ENOENT,
			"re-added endpoint property is removed on final unplug"
		);
	}
	for(size_t index=0;index<ARRAY_SIZE(endpoint_reserved);index++)window_device_registry_release(reserved[index]);
	check(!result,"window endpoint fixture unregisters both displays");
}
