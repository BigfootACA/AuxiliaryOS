/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"video-selftest-private.h"
#include"../../../video/window/device-private.h"
#include"../../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/interaction/display/display-present.h>
#include<kernel/video/window-present.h>
#include<stdlib.h>

typedef struct gfx2d_bus_test{
	window_device dev;
	display_test_state display_state;
	uint8_t display_pixels[16];
	device display_device;
	device fence_display;
	ipcbus_kconn*conn;
	ipcbus_writer writer;
	uint8_t reply[2048] __attribute__((aligned(8)));
	size_t length;
	uint32_t client;
}gfx2d_bus_test;

typedef struct gfx2d_bus_gate{
	completion entered,release,checked,release_check;
	bool hold,hold_check;
	unsigned batches;
}gfx2d_bus_gate;

typedef struct gfx2d_bus_call_task{
	gfx2d_bus_test*test;
	struct gfx2d_cmd command;
	uint32_t client,acquire_client;
	uint64_t acquire;
	uint64_t sequence;
	bool wait;
	completion started,done;
	int result;
}gfx2d_bus_call_task;

#ifdef CONFIG_FULL_SELFTEST
typedef struct gfx2d_bus_close_hook{
	window_client*client;
	completion called,release;
	bool armed,closed,defer;
}gfx2d_bus_close_hook;

typedef struct gfx2d_bus_fence_task{
	device*display;
	const char*path;
	uint64_t bus;
	uint32_t client;
	uint64_t sequence;
	display_fence*fence;
	completion started,done;
	int result;
}gfx2d_bus_fence_task;

static void gfx2d_bus_close_hook_fn(window_client*client,gfx2d_queue*queue,void*data){
	gfx2d_bus_close_hook*hook=data;
	(void)queue;
	if(client!=hook->client||!__atomic_exchange_n(&hook->armed,false,__ATOMIC_ACQ_REL))return;
	if(hook->defer){
		complete(&hook->called);
		(void)wait_for_completion(&hook->release);
	}else window_gfx2d_close(client),hook->closed=true,complete(&hook->called);
}

static int gfx2d_bus_fence_thread(void*argument){
	gfx2d_bus_fence_task*fence=argument;
	complete(&fence->started);
	fence->result=window_display_fence(fence->display,fence->bus,fence->path,
		fence->client,fence->sequence,&fence->fence);
	complete(&fence->done);
	return 0;
}
#endif

static void gfx2d_bus_begin(gfx2d_bus_test*t);
static void gfx2d_bus_int(gfx2d_bus_test*t,const char*key,int64_t value);
static int gfx2d_bus_call(gfx2d_bus_test*t,const char*method,file*memfd);
static uint64_t gfx2d_bus_number(gfx2d_bus_test*t,const char*key);
static void gfx2d_bus_layout(gfx2d_bus_test*t);

static int gfx2d_bus_gate_check(gfx2d_engine*engine,const gfx2d_op*op){
	gfx2d_bus_gate*gate=engine->private_data;
	(void)op;
	if(__atomic_exchange_n(&gate->hold_check,false,__ATOMIC_ACQ_REL)){
		complete(&gate->checked);
		(void)wait_for_completion(&gate->release_check);
	}
	return 0;
}

static int gfx2d_bus_gate_batch(gfx2d_engine*engine,const gfx2d_binding*bindings,size_t count){
	gfx2d_bus_gate*gate=engine->private_data;
	gate->batches++;
	if(__atomic_exchange_n(&gate->hold,false,__ATOMIC_ACQ_REL)){
		complete(&gate->entered);
		(void)wait_for_completion(&gate->release);
	}
	for(size_t i=0;i<count;i++){
		int r=gfx2d_cpu_exec(bindings[i].op);
		if(r)return r;
	}
	return 0;
}

static void gfx2d_bus_thread_int(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static int gfx2d_bus_thread(void*argument){
	gfx2d_bus_call_task*call=argument;
	ipcbus_writer writer;
	const void*data;
	uint8_t reply[2048] __attribute__((aligned(8)));
	size_t length,reply_length=0;
	int status=0,r;
	complete(&call->started);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	gfx2d_bus_thread_int(&writer,"client",call->client?:call->test->client);
	if(call->wait){
		ipcbus_write_key(&writer,"seq");
		ipcbus_write_int(&writer,(int64_t)call->sequence);
		ipcbus_write_key(&writer,"timeout");
		ipcbus_write_int(&writer,2000);
	}else{
		ipcbus_write_key(&writer,"version");
		ipcbus_write_int(&writer,GFX2D_ABI_VERSION);
		if(call->acquire_client){
			gfx2d_bus_thread_int(&writer,"acquire_client",call->acquire_client);
			gfx2d_bus_thread_int(&writer,"acquire",(int64_t)call->acquire);
		}
		ipcbus_write_key(&writer,"ops");
		ipcbus_write_blob(&writer,&call->command,sizeof(call->command));
	}
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kconn_call(call->test->conn,call->test->dev.path,
		call->wait?"Wait":"Submit",data,length,reply,sizeof(reply),&reply_length,&status,0);
	if(!r&&!call->wait){
		int64_t sequence;
		if(ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_length,NULL),"seq"),&sequence))
			call->sequence=(uint64_t)sequence;
	}
	ipcbus_writer_fini(&writer);
	call->result=r?:-status;
	complete(&call->done);
	return 0;
}

static task*gfx2d_bus_start(const char*name,int(*entry)(void*),void*argument){
	task*thread=task_create_kernel_ex(name,entry,argument,TASK_PRIORITY_DEFAULT,false);
	if(!thread||task_start(thread)){
		if(thread)task_free(thread);
		return NULL;
	}
	return thread;
}

static __attribute__((noinline)) void gfx2d_bus_test_wait_lifetime(gfx2d_bus_test*t,
	struct gfx2d_cmd command,uint64_t first_sequence){
	gfx2d_bus_gate gate={0};
	static const gfx2d_ops gate_ops={
		.check_op=gfx2d_bus_gate_check,.batch=gfx2d_bus_gate_batch,
	};
	gfx2d_engine engine={
		.name="gfx2d-bus-gate",.ops=&gate_ops,.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,.private_data=&gate,
	};
	gfx2d_bus_call_task first={.test=t,.command=command,.sequence=first_sequence+1};
	gfx2d_bus_call_task second={.test=t,.command=command,.sequence=first_sequence+2};
	gfx2d_bus_call_task wait={.test=t,.wait=true,.sequence=first_sequence+1};
	task*first_task=NULL,*second_task=NULL,*wait_task=NULL;
	bool second_done=false;
	int r;
	completion_init(&gate.entered,"gfx2d-bus-gate-entered");
	completion_init(&gate.release,"gfx2d-bus-gate-release");
	completion_init(&first.started,"gfx2d-bus-first-started");
	completion_init(&first.done,"gfx2d-bus-first-done");
	completion_init(&second.started,"gfx2d-bus-second-started");
	completion_init(&second.done,"gfx2d-bus-second-done");
	completion_init(&wait.started,"gfx2d-bus-wait-started");
	completion_init(&wait.done,"gfx2d-bus-wait-done");
	r=gfx2d_engine_register(&engine);
	check(!r,"register a gated IPC gfx2d engine");
	if(r)return;
	gate.hold=true;
	first_task=gfx2d_bus_start("gfx2d-bus-first",gfx2d_bus_thread,&first);
	check(first_task&&!selftest_wait_completion(&first.started)&&
		!selftest_wait_completion(&gate.entered),
		"same-bus submit reaches a deterministic producer gate");
	if(!first_task)goto out;
	wait_task=gfx2d_bus_start("gfx2d-bus-wait",gfx2d_bus_thread,&wait);
	second_task=gfx2d_bus_start("gfx2d-bus-second",gfx2d_bus_thread,&second);
	check(wait_task&&second_task&&!selftest_wait_completion(&wait.started)&&
		!selftest_wait_completion(&second.started),
		"same-bus wait and submit calls start while a job is held");
	if(wait_task&&second_task){
		r=wait_for_completion_timeout(&second.done,20);
		second_done=r!=ETIMEDOUT;
		check(second_done&&second.result==0,
			"a submit is not blocked by another client's producer wait lock");
	}
	complete_all(&gate.release);
	if(first_task)check(!selftest_wait_completion(&first.done)&&first.result==0,
		"the gated producer submit completes after its backend opens");
	if(wait_task)check(!selftest_wait_completion(&wait.done)&&wait.result==0,
		"a same-bus wait observes the submitted producer result");
	if(second_task){
		if(!second_done)check(!selftest_wait_completion(&second.done),
			"a queued same-bus submit completes after the producer wait");
		check(second.result==0,"a queued same-bus submit survives the producer wait");
	}
out:
	complete_all(&gate.release);
	if(first_task)task_join(first_task,NULL);
	if(second_task)task_join(second_task,NULL);
	if(wait_task)task_join(wait_task,NULL);
	gfx2d_engine_unregister(&engine);
}

#ifdef CONFIG_FULL_SELFTEST
static __attribute__((noinline)) void gfx2d_bus_test_close_acquire(gfx2d_bus_test*t,
	struct gfx2d_cmd command,uint32_t source,uint64_t source_sequence){
	static display_record record;
	gfx2d_bus_gate gate={0};
	static const gfx2d_ops gate_ops={
		.check_op=gfx2d_bus_gate_check,.batch=gfx2d_bus_gate_batch,
	};
	gfx2d_engine engine={
		.name="gfx2d-bus-close-gate",.ops=&gate_ops,.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,.private_data=&gate,
	};
	gfx2d_bus_call_task call={
		.test=t,.client=0,.command=command,
		.acquire_client=source,.acquire=source_sequence,
	};
	gfx2d_bus_close_hook hook={0};
	window_client*source_client=NULL,*target_client=NULL;
	task*call_task=NULL;
	task*fence_task=NULL;
	gfx2d_bus_fence_task fence_call={0};
	display_fence*fence=NULL;
	device*display=&t->fence_display;
	unsigned registry_index=0;
	bool registry_reserved=false;
	bool registry_published=false;
	window_seat*saved_seat=t->dev.seat;
	device*saved_display=t->dev.display;
	unsigned saved_index=t->dev.index;
	uint32_t saved=t->client,target=0,target_bo=0;
	uint32_t source_bo=0,replacement_bo=0;
	uint64_t target_sequence=0,replacement_sequence=0;
	bool source_reopened=false,target_reopened=false;
	int r;
	bool close_only=cmdline_lookup("gfx2d_close_only")>=0;
	bool fence_only=cmdline_lookup("gfx2d_fence_only")>=0;
	completion_init(&gate.entered,"gfx2d-bus-close-entered");
	completion_init(&gate.release,"gfx2d-bus-close-release");
	completion_init(&gate.checked,"gfx2d-bus-close-checked");
	completion_init(&gate.release_check,"gfx2d-bus-close-release");
	completion_init(&call.started,"gfx2d-bus-close-started");
	completion_init(&call.done,"gfx2d-bus-close-done");
	t->client=0;
	gfx2d_bus_begin(t);
	r=gfx2d_bus_call(t,"Open",NULL);
	target=gfx2d_bus_number(t,"client");
	check(!r&&target,"same-bus acquire fixture opens a second producer client");
	if(r||!target)goto out;
	t->client=target;
	gfx2d_bus_layout(t);
	r=gfx2d_bus_call(t,"BoCreate",NULL);
	target_bo=gfx2d_bus_number(t,"bo");
	check(!r&&target_bo,"same-bus acquire fixture creates the dependent BO");
	if(r||!target_bo)goto out;
	call.command.dst=target_bo;
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&call.command,sizeof(call.command));
	r=gfx2d_bus_call(t,"Submit",NULL);
	target_sequence=gfx2d_bus_number(t,"seq");
	check(!r&&target_sequence,"same-bus fence fixture submits a target operation");
	if(r||!target_sequence)goto out;
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"seq",target_sequence);
	gfx2d_bus_int(t,"timeout",2000);
	check(!gfx2d_bus_call(t,"Wait",NULL),
		"same-bus fence fixture completes its target operation");
	if(fence_only)goto fence_setup;
	source_client=window_client_find(&t->dev,source,t->conn->id);
	check(source_client!=NULL,"source client remains addressable during acquire lookup");
	if(!source_client)goto out;
	hook.client=source_client;
	completion_init(&hook.called,"gfx2d-bus-close-hook");
	completion_init(&hook.release,"gfx2d-bus-close-release");
	window_gfx2d_set_queue_ref_test_hook(gfx2d_bus_close_hook_fn,&hook);
	r=gfx2d_engine_register(&engine);
	check(!r,"register a close/acquire lookup gate");
	if(r)goto out;
	hook.armed=true,hook.defer=true;
	gate.hold_check=true;
	call.command.dst=target_bo;
	call_task=gfx2d_bus_start("gfx2d-bus-close-acquire",gfx2d_bus_thread,&call);
	check(call_task&&!selftest_wait_completion(&call.started),
		"acquire lookup starts before source detach");
	if(!call_task)goto unregister;
	r=wait_for_completion_timeout(&hook.called,1000);
	check(!r,"an acquire lookup reaches the source queue accessor");
	if(!r)window_gfx2d_close(source_client),hook.closed=true;
	gate.hold_check=false;
	if(!close_only){
		t->client=source;
		gfx2d_bus_layout(t);
		r=gfx2d_bus_call(t,"BoCreate",NULL);
		source_bo=gfx2d_bus_number(t,"bo");
		check(!r&&source_bo,"source close leaves a client able to create a replacement BO");
	}
	if(!close_only&&!r&&source_bo){
		struct gfx2d_cmd replacement=command;
		replacement.dst=source_bo;
		gfx2d_bus_begin(t);
		gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION);
		ipcbus_write_key(&t->writer,"ops");
		ipcbus_write_blob(&t->writer,&replacement,sizeof(replacement));
		r=gfx2d_bus_call(t,"Submit",NULL);
		replacement_sequence=gfx2d_bus_number(t,"seq");
		source_reopened=!r&&replacement_sequence;
		check(source_reopened,
			"source close allocates a replacement producer queue");
	}
	t->client=target;
	complete(&hook.release);
	check(hook.closed,"the source queue closes during acquire lookup");
	complete_all(&gate.release_check);
	r=wait_for_completion_timeout(&call.done,3000);
	check(!r&&call.result==0,
		"an acquired dependency remains on the original source queue");
	if(call.sequence){
		t->client=target;
		gfx2d_bus_begin(t);
		gfx2d_bus_int(t,"seq",call.sequence);
		gfx2d_bus_int(t,"timeout",2000);
		check(!gfx2d_bus_call(t,"Wait",NULL),
			"the acquired target submission completes after source close");
	}
fence_setup:
	target_client=window_client_find(&t->dev,target,t->conn->id);
	check(target_client!=NULL,"target client remains addressable for fence lookup");
	registry_reserved=target_client&&!window_device_registry_reserve(&registry_index);
	check(registry_reserved,"fence fixture publishes a routable window output");
	if(registry_reserved){
		memzero(&record,sizeof(record));
		if(!display_endpoint_record_get(t->display_state.display.endpoint,&record)){
			t->dev.endpoint_id=record.id;
			t->dev.attachment_id=record.attachment;
		}
		t->fence_display.data=&t->display_state;
		t->dev.display=display,t->dev.seat=(window_seat*)(uintptr_t)1;
		t->dev.index=registry_index;
		if(!window_device_registry_publish(&t->dev))registry_published=true;
	}
	if(target_client&&registry_published){
		hook.client=target_client,hook.closed=false,hook.armed=true,hook.defer=false;
		completion_reinit(&hook.called),completion_reinit(&hook.release);
		window_gfx2d_set_queue_ref_test_hook(NULL,NULL);
		window_gfx2d_set_queue_fence_test_hook(gfx2d_bus_close_hook_fn,&hook);
		completion_init(&fence_call.started,"gfx2d-bus-fence-started");
		completion_init(&fence_call.done,"gfx2d-bus-fence-done");
		fence_call.display=display,fence_call.path=t->dev.path,
			fence_call.bus=t->conn->id,fence_call.client=target,
			fence_call.sequence=fence_only?target_sequence:call.sequence;
		fence_task=gfx2d_bus_start("gfx2d-bus-fence",gfx2d_bus_fence_thread,&fence_call);
		check(fence_task&&!selftest_wait_completion(&fence_call.started),
			"a fence lookup starts before target queue teardown");
		if(!fence_task)goto unregister;
		r=wait_for_completion_timeout(&hook.called,1000);
		check(!r,
			"a fence lookup registers before target queue teardown");
		r=wait_for_completion_timeout(&fence_call.done,3000);
		check(!r&&!fence_call.result,
			"a fence lookup survives target queue teardown");
		fence=fence_call.fence;
		window_gfx2d_set_queue_fence_test_hook(NULL,NULL);
		gate.hold=true;
		completion_reinit(&gate.entered),completion_reinit(&gate.release);
		t->client=target;
		gfx2d_bus_layout(t);
		r=gfx2d_bus_call(t,"BoCreate",NULL);
		replacement_bo=gfx2d_bus_number(t,"bo");
		check(!r&&replacement_bo,
			"target close leaves a client able to create a replacement BO");
		if(!r&&replacement_bo){
			struct gfx2d_cmd replacement=command;
			replacement.dst=replacement_bo;
			gfx2d_bus_begin(t);
			gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION);
			ipcbus_write_key(&t->writer,"ops");
			ipcbus_write_blob(&t->writer,&replacement,sizeof(replacement));
			r=gfx2d_bus_call(t,"Submit",NULL);
			replacement_sequence=gfx2d_bus_number(t,"seq");
			target_reopened=!r&&replacement_sequence;
			check(target_reopened,
				"target close allocates a replacement producer queue");
			if(target_reopened)check(!selftest_wait_completion(&gate.entered),
				"replacement target work reaches its backend gate");
		}
	}
	if(fence)check(!display_fence_wait(fence,20),
		"a producer fence completes after its target queue closes");
unregister:
	gate.hold=false;
	complete_all(&gate.release);
	complete_all(&gate.release_check);
	if(call_task)task_join(call_task,NULL);
	if(fence_task)task_join(fence_task,NULL);
	window_gfx2d_set_queue_ref_test_hook(NULL,NULL);
	if(target_client)window_gfx2d_close(target_client);
	if(source_client)window_gfx2d_close(source_client);
	if(source_client)window_client_put(source_client);
	if(target_client)window_client_put(target_client);
	display_fence_put(fence);
	if(registry_published)window_device_registry_remove(&t->dev);
	else if(registry_reserved)window_device_registry_release(registry_index);
	t->dev.display=saved_display,t->dev.seat=saved_seat,t->dev.index=saved_index;
	gfx2d_engine_unregister(&engine);
out:
	t->client=saved;
}
#else
static void gfx2d_bus_test_close_acquire(gfx2d_bus_test*t,
	struct gfx2d_cmd command,uint32_t source,uint64_t source_sequence){
	(void)t,(void)command,(void)source,(void)source_sequence;
}
#endif

static void gfx2d_bus_int(gfx2d_bus_test*t,const char*key,int64_t value){
	ipcbus_write_key(&t->writer,key);
	ipcbus_write_int(&t->writer,value);
}

static void gfx2d_bus_begin(gfx2d_bus_test*t){
	ipcbus_writer_init(&t->writer,NULL,0);
	ipcbus_write_map_begin(&t->writer);
	if(t->client)gfx2d_bus_int(t,"client",t->client);
}

static int gfx2d_bus_call(gfx2d_bus_test*t,const char*method,file*memfd){
	const void*data;
	size_t length;
	int status=0,r;
	ipcbus_write_map_end(&t->writer);
	r=ipcbus_writer_finish(&t->writer,&data,&length);
	if(!r)r=ipcbus_kconn_call_files(t->conn,t->dev.path,method,data,length,
		memfd?&memfd:NULL,memfd?1:0,t->reply,sizeof(t->reply),&t->length,&status,0);
	ipcbus_writer_fini(&t->writer);
	return r?:-status;
}

static uint64_t gfx2d_bus_number(gfx2d_bus_test*t,const char*key){
	int64_t value=0;
	(void)ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),key),&value);
	return (uint64_t)value;
}

static void gfx2d_bus_layout(gfx2d_bus_test*t){
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"width",4);
	gfx2d_bus_int(t,"height",4);
	gfx2d_bus_int(t,"stride",16);
	gfx2d_bus_int(t,"format",FORMAT_ARGB8888);
}

static void gfx2d_bus_profile(gfx2d_engine*engine,ipcbus_writer*writer){
	unsigned*calls=engine->private_data;
	(*calls)++;
	ipcbus_write_key(writer,"probe");
	ipcbus_write_int(writer,engine->registered&&engine->callbacks?777:0);
}

void test_gfx2d_bus(void){
	static const gfx2d_ops profile_ops={.profile=gfx2d_bus_profile};
	unsigned profile_calls=0;
	gfx2d_engine engine={.name="profile-test",.ops=&profile_ops,.private_data=&profile_calls};
	gfx2d_bus_test*t=zalloc(sizeof(*t));
	ipcbus_kconn*other=NULL;
	gfx_bo*bo=NULL;
	file*commands=NULL;
	shmem_kmapping*mapping=NULL;
	void*data=NULL;
	uint32_t id=0;
	uint64_t seq=0;
	bool registered=false;
	bool display_registered=false;
	bool profile_registered=false;
	bool registry_reserved=false;
	bool registry_published=false;
	unsigned registry_index=0;
	int r;
	if(!t){check(false,"gfx2d allocates bus test state");return;}
	t->display_state.modes[0]=(display_mode){
		.id=0,.width=2,.height=2,.stride=8,.buffer_length=16,
		.format=FORMAT_RGBA8888,
	};
	t->display_device=(device){
		.driver=&display_test_driver.driver,.data=&t->display_state,
	};
	mutex_init(&t->dev.lock,"gfx2d-bus-test");
	mutex_init(&t->dev.endpoint_lifetime_lock,"gfx2d-bus-test-endpoint");
	spinlock_init(&t->dev.clients_lock);
	window_device_clipboard_init(&t->dev);
	r=display_device_init_private(&t->display_state.display,&t->display_device,
		t->display_pixels,sizeof(t->display_pixels),t->display_state.modes,1,0);
	if(!r)display_registered=true,t->dev.display=&t->display_device;
	strlcpy(t->dev.path,"/kernel/window/gfx2d-test",sizeof(t->dev.path));
	if(!r)r=window_device_registry_reserve(&registry_index);
	if(!r){
		registry_reserved=true;
		t->dev.index=registry_index;
		r=window_device_registry_publish(&t->dev);
		if(!r)registry_published=true;
	}
	if(!r)r=window_bus_register(&t->dev);
	if(!r)registered=true;
	if (!r)
		r = ipcbus_kconn_create_window(0, &t->conn);
	if (!r)
		r = ipcbus_kconn_create_window(0, &other);
	if(!r)r=gfx_bo_create(4,4,16,FORMAT_ARGB8888,&bo);
	check(!r,"gfx2d publishes window bus methods and creates two bus owners");
	if(r)goto out;
	gfx2d_bus_begin(t);
	r=gfx2d_bus_call(t,"Open",NULL);
	t->client=gfx2d_bus_number(t,"client");
	check(!r&&t->client,"gfx2d uses an open window client without creating a surface");
	if(r||!t->client)goto out;
	r=gfx2d_engine_register(&engine);
	if(!r)profile_registered=true;
	if(r)goto out;
	gfx2d_bus_begin(t);
	r=gfx2d_bus_call(t,"Gfx2dInfo",NULL);
	check(!r&&!profile_calls,"engine discovery does not invoke optional diagnostics");
	gfx2d_bus_begin(t);
	ipcbus_write_key(&t->writer,"profile");
	ipcbus_write_bool(&t->writer,true);
	r=gfx2d_bus_call(t,"Gfx2dInfo",NULL);
	ipcbus_view profiles=ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),"profiles");
	int64_t probe=0;
	bool found=false;
	for(size_t i=0;i<ipcbus_view_count(profiles);i++)
		if(ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(profiles,i),"probe"),&probe)&&probe==777)found=true;
	check(!r&&found&&profile_calls==1&&!engine.callbacks,
		"on-demand engine diagnostics run once under a live callback reference");
	r=ipcbus_kproperty_get(t->dev.path,"Engines",t->reply,sizeof(t->reply),&t->length,NULL);
	check(!r&&ipcbus_view_count(ipcbus_view_root(t->reply,t->length,NULL))>=3,
		"gfx2d Engines property includes the adapted backends and CPU");
	gfx2d_bus_layout(t);
	r=gfx2d_bus_call(t,"BoCreate",NULL);
	id=gfx2d_bus_number(t,"bo");
	check(!r&&id,"gfx2d BoCreate returns a client-owned buffer handle");
	if(r||!id)goto out;
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"bo",id);
	check(!gfx2d_bus_call(t,"BoRelease",NULL),"gfx2d BoRelease drops a created buffer");
	gfx2d_bus_layout(t);
	ipcbus_write_key(&t->writer,"shm");
	ipcbus_write_shm(&t->writer,0,0,64,true);
	r=gfx2d_bus_call(t,"BoImport",bo->memfd);
	id=gfx2d_bus_number(t,"bo");
	check(!r&&id,"gfx2d BoImport receives a sealed memfd through IPCBUS");
	if(r||!id)goto out;
	ipcbus_kconn*owner=t->conn;
	t->conn=other;
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"bo",id);
	check(gfx2d_bus_call(t,"BoRelease",NULL)==ENOENT,"gfx2d rejects handles used from another bus");
	t->conn=owner;
	struct gfx2d_cmd cmd={.op=GFX2D_FILL,.dst=id,.to={0,0,4,4},.argb=0xff123456};
	gfx2d_bus_begin(t);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&cmd,GFX2D_V1_SIZE-1);
	check(gfx2d_bus_call(t,"Submit",NULL)==EINVAL,"gfx2d IPC rejects truncated command records");
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION+1);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&cmd,sizeof(cmd));
	check(gfx2d_bus_call(t,"Submit",NULL)==ENOTSUP,"gfx2d IPC rejects unknown ABI versions");
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION);
	ipcbus_write_key(&t->writer,"ops");
	cmd.op=GFX2D_OP_COUNT;
	ipcbus_write_blob(&t->writer,&cmd,sizeof(cmd));
	check(gfx2d_bus_call(t,"Submit",NULL)==EINVAL,"gfx2d v2 rejects unknown operations without advancing the queue");
	cmd.op=GFX2D_FILL;
	gfx2d_bus_begin(t);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&cmd,GFX2D_V1_SIZE);
	r=gfx2d_bus_call(t,"Submit",NULL);
	seq=gfx2d_bus_number(t,"seq");
	check(!r&&seq==1,"gfx2d Submit returns the first release sequence");
	if(r)goto out;
	bool close_only=cmdline_lookup("gfx2d_close_only")>=0;
	if(!close_only)gfx2d_bus_test_wait_lifetime(t,cmd,seq);
	size_t bytes=GFX2D_MAX_OPS*sizeof(cmd);
	r=shmem_file_create("gfx2d-commands",bytes,FILE_READ|FILE_WRITE,&commands);
	if(!r)shmem_allow_sealing(commands);
	if(!r)r=shmem_add_seals(commands,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW);
	if(!r)r=shmem_kmap(commands,0,bytes,true,&mapping,&data);
	if(!r){
		for(unsigned i=0;i<GFX2D_MAX_OPS;i++)memcpy((uint8_t*)data+i*sizeof(cmd),&cmd,sizeof(cmd));
		gfx2d_bus_begin(t);
		gfx2d_bus_int(t,"version",GFX2D_ABI_VERSION);
		ipcbus_write_key(&t->writer,"ops_shm");
		ipcbus_write_shm(&t->writer,0,0,bytes,false);
		r=gfx2d_bus_call(t,"Submit",commands);
		seq=gfx2d_bus_number(t,"seq");
		memset(data,0xff,bytes);
	}
	check(!r&&seq==(close_only?2:4),
		"gfx2d snapshots a shared command list larger than an IPC payload");
	if(r)goto out;
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"bo",id);
	check(!gfx2d_bus_call(t,"BoRelease",NULL),"gfx2d releases a handle while its submission retains the BO");
	gfx2d_bus_begin(t);
	gfx2d_bus_int(t,"seq",seq);
	gfx2d_bus_int(t,"timeout",2000);
	r=gfx2d_bus_call(t,"Wait",NULL);
	bool same=!r;
	for(unsigned i=0;i<16;i++){
		uint8_t*p=(uint8_t*)bo->cpu+i*4;
		same&=p[0]==255&&p[1]==0x12&&p[2]==0x34&&p[3]==0x56;
	}
	check(same,"gfx2d Wait observes writes through the original shared mapping");
	gfx2d_bus_begin(t);
	ipcbus_write_key(&t->writer,"ops");
	ipcbus_write_blob(&t->writer,&cmd,GFX2D_V1_SIZE);
	check(gfx2d_bus_call(t,"Submit",NULL)==ENOENT,"gfx2d rejects a released BO handle");
	gfx2d_bus_test_close_acquire(t,cmd,t->client,seq);
out:
	if(profile_registered)gfx2d_engine_unregister(&engine);
	if(mapping)shmem_kunmap(mapping);
	if(commands)file_unref(commands);
	if(t->conn)ipcbus_kconn_destroy(t->conn);
	if(other)ipcbus_kconn_destroy(other);
	check(!t->dev.client_count&&!t->dev.clients,"gfx2d disconnect drains queues and releases client state");
	if(registered)window_bus_unregister(&t->dev);
	if(registry_published)window_device_registry_remove(&t->dev);
	else if(registry_reserved)window_device_registry_release(registry_index);
	if(display_registered)check(!display_device_unregister(&t->display_state.display),
		"gfx2d bus display fixture unregisters");
	gfx_bo_put(bo);
	free(t);
}
