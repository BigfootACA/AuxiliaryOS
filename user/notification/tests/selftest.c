/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include"../notification-private.h"
#include<gui/shell-prefs.h>
#include<gui/lvgl-window.h>
#include<lvgl.h>
#include"../../gui/tests/window-fake.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/wait.h>

#define TEST_WINDOW_WIDTH 480U
#define TEST_WINDOW_HEIGHT 320U
#define TEST_BUS_PATH "/test/notifications"
#define TEST_BUS_ROUNDS 200U

typedef struct notification_test_reply notification_test_reply;
typedef struct notification_test_events notification_test_events;

/* What an asynchronous call to the daemon answered. */
struct notification_test_reply{
	notification_summary items[2];
	size_t count;
	int32_t status;
	uint32_t id;
	bool done;
};

/* What a client bus heard on the daemon's channels. */
struct notification_test_events{
	unsigned changed;
	unsigned closed;
	uint32_t closed_id;
	int64_t closed_action;
	char closed_reason[16];
};

static unsigned failures;
static notification_model test_model;
static window_fake test_window;
static notification_daemon test_daemon;
static uint64_t test_daemon_now;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static notification_message test_message(const char*title){
	notification_message message;
	notification_message_init(&message);
	(void)snprintf(message.title,sizeof(message.title),"%s",title);
	(void)snprintf(message.body,sizeof(message.body),"A bounded body");
	(void)snprintf(message.app,sizeof(message.app),"selftest");
	(void)snprintf(message.category,sizeof(message.category),"test.category");
	(void)snprintf(message.hint,sizeof(message.hint),"source=unit");
	return message;
}

/* Writes what fill writes, then reads it back as one message would arrive. */
static ipcbus_view test_value(ipcbus_writer*writer,const void**data,size_t*length){
	if(writer->error||ipcbus_writer_finish(writer,data,length)<0)return (ipcbus_view){0};
	return ipcbus_view_root(*data,*length,NULL);
}

static void test_protocol(void){
	static notification_message source,decoded;
	static notification_summary decoded_summary;
	static const notification_summary summary={
		.created_ms=200,
		.id=42,
		.urgency=NOTIFICATION_URGENCY_CRITICAL,
		.output=49,
		.action_count=1,
		.title="Newer",
		.body="Second body",
		.app="selftest",
		.icon="settings",
		.app_icon="utilities-terminal",
		.actions={{.name="open",.label="Open"}},
	};
	static ipcbus_writer writer;
	ipcbus_view value;
	const void*data;
	size_t length;
	uint32_t output;
	source=test_message("Protocol title");
	source.flags=NOTIFICATION_FLAG_TRANSIENT|NOTIFICATION_FLAG_WAIT;
	source.urgency=NOTIFICATION_URGENCY_CRITICAL;
	source.timeout_ms=1234,source.output=49,source.replace_id=9;
	strlcpy(source.icon,"terminal",sizeof(source.icon));
	strlcpy(source.app_icon,"utilities-terminal",sizeof(source.app_icon));
	source.action_count=2;
	strlcpy(source.actions[0].name,NOTIFICATION_ACTION_DEFAULT,sizeof(source.actions[0].name));
	strlcpy(source.actions[0].label,"Open",sizeof(source.actions[0].label));
	strlcpy(source.actions[1].name,"later",sizeof(source.actions[1].name));
	strlcpy(source.actions[1].label,"Later",sizeof(source.actions[1].label));
	ipcbus_writer_init(&writer,NULL,0);
	notification_message_write(&writer,&source);
	value=test_value(&writer,&data,&length);
	check(value.at&&notification_message_read(value,&decoded)==0&&
		!strcmp(decoded.title,source.title)&&!strcmp(decoded.body,source.body)&&
		!strcmp(decoded.icon,"terminal")&&!strcmp(decoded.app_icon,"utilities-terminal")&&
		!strcmp(decoded.category,source.category)&&!strcmp(decoded.hint,source.hint)&&
		decoded.flags==source.flags&&decoded.urgency==NOTIFICATION_URGENCY_CRITICAL&&
		decoded.timeout_ms==1234&&decoded.output==49&&decoded.replace_id==9&&
		decoded.action_count==2&&!strcmp(decoded.actions[0].name,NOTIFICATION_ACTION_DEFAULT)&&
		!strcmp(decoded.actions[1].label,"Later"),
		"a submitted notification round-trips every field as a bus value");
	check(notification_output_read(value,&output)==0&&output==49,
		"the output a request names is read from it");
	ipcbus_writer_fini(&writer);
	check(notification_default_action(decoded.actions,decoded.action_count)==0&&
		notification_default_action(decoded.actions+1,1)==NOTIFICATION_ACTION_NONE,
		"default notification action is found without changing its index");
	source=test_message("Defaults");
	ipcbus_writer_init(&writer,NULL,0);
	notification_message_write(&writer,&source);
	value=test_value(&writer,&data,&length);
	check(value.at&&notification_message_read(value,&decoded)==0&&
		decoded.output==NOTIFICATION_OUTPUT_DEFAULT&&decoded.timeout_ms==NOTIFICATION_TIMEOUT_DEFAULT&&
		decoded.urgency==NOTIFICATION_URGENCY_NORMAL&&!decoded.flags&&!decoded.action_count&&
		notification_output_read(value,&output)==0&&output==NOTIFICATION_OUTPUT_DEFAULT,
		"what a request leaves out takes its default");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"title");
	ipcbus_write_string(&writer,"Loud");
	ipcbus_write_key(&writer,"urgency");
	ipcbus_write_string(&writer,"loud");
	ipcbus_write_map_end(&writer);
	value=test_value(&writer,&data,&length);
	errno=0;
	check(value.at&&notification_message_read(value,&decoded)<0&&errno==EINVAL,
		"an urgency that is not low, normal or critical is refused");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"body");
	ipcbus_write_string(&writer,"No title");
	ipcbus_write_map_end(&writer);
	value=test_value(&writer,&data,&length);
	errno=0;
	check(value.at&&notification_message_read(value,&decoded)<0&&errno==EINVAL,
		"a notification without a title is refused");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"title");
	ipcbus_write_int(&writer,7);
	ipcbus_write_map_end(&writer);
	value=test_value(&writer,&data,&length);
	errno=0;
	check(value.at&&notification_message_read(value,&decoded)<0&&errno==EINVAL,
		"a field of the wrong type is refused");
	ipcbus_writer_fini(&writer);
	source=test_message("Same action twice");
	source.action_count=2;
	strlcpy(source.actions[0].name,"open",sizeof(source.actions[0].name));
	strlcpy(source.actions[0].label,"Open",sizeof(source.actions[0].label));
	source.actions[1]=source.actions[0];
	ipcbus_writer_init(&writer,NULL,0);
	notification_message_write(&writer,&source);
	value=test_value(&writer,&data,&length);
	errno=0;
	check(value.at&&notification_message_read(value,&decoded)<0&&errno==EINVAL,
		"two actions of one name are refused");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	notification_summary_write(&writer,&summary);
	value=test_value(&writer,&data,&length);
	check(value.at&&notification_summary_read(value,&decoded_summary)==0&&
		decoded_summary.id==42&&decoded_summary.created_ms==200&&decoded_summary.output==49&&
		decoded_summary.urgency==NOTIFICATION_URGENCY_CRITICAL&&!strcmp(decoded_summary.title,"Newer")&&
		!strcmp(decoded_summary.icon,"settings")&&!strcmp(decoded_summary.app_icon,"utilities-terminal")&&
		decoded_summary.action_count==1&&!strcmp(decoded_summary.actions[0].label,"Open"),
		"a listed notification round-trips its summary");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"title");
	ipcbus_write_string(&writer,"No id");
	ipcbus_write_key(&writer,"output");
	ipcbus_write_int(&writer,49);
	ipcbus_write_map_end(&writer);
	value=test_value(&writer,&data,&length);
	errno=0;
	check(value.at&&notification_summary_read(value,&decoded_summary)<0&&errno==EPROTO,
		"a listed notification without an id is refused");
	ipcbus_writer_fini(&writer);
}

static bool test_model_has(uint32_t id){
	for(size_t index=0;index<test_model.count;index++)if(test_model.items[index].id==id)return true;
	return false;
}

static void test_queue(void){
	notification_message message=test_message("First");
	uint32_t first=0,replacement=0,transient=0;
	int timeout;
	check(notification_model_init(&test_model,49)==0&&
		notification_model_submit(&test_model,&message,100,&first)==0&&
		test_model.count==1&&test_model.items[0].message.output==49&&
		notification_model_timeout(&test_model,100,&timeout)==0&&timeout==5000,
		"queue resolves a high default output and default timeout");
	message=test_message("Replacement"),message.replace_id=first,message.timeout_ms=100;
	check(notification_model_submit(&test_model,&message,200,&replacement)==0&&
		replacement==first&&test_model.count==1&&!strcmp(test_model.items[0].message.title,"Replacement"),
		"replace-id updates an active item in place");
	check(notification_model_expire(&test_model,299)==0&&
		notification_model_expire(&test_model,300)==1&&test_model.count==0,
		"queue expiration occurs at the exact monotonic deadline");
	message=test_message("Transport flag"),message.flags=NOTIFICATION_FLAG_WAIT;
	errno=0;
	check(notification_model_submit(&test_model,&message,300,NULL)<0&&errno==EINVAL,
		"queue rejects the client wait transport flag");
	errno=0;
	check(notification_model_init(&test_model,UINT32_MAX)<0&&errno==EINVAL,
		"queue rejects the reserved all-ones default output index");
	check(notification_model_init(&test_model,0)==0,"queue resets for eviction test");
	message=test_message("Transient"),message.flags=NOTIFICATION_FLAG_TRANSIENT,message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,1,&transient)==0,
		"transient eviction candidate is queued");
	for(size_t index=1;index<NOTIFICATION_QUEUE_MAX;index++){
		message=test_message("Critical"),message.urgency=NOTIFICATION_URGENCY_CRITICAL;
		message.timeout_ms=0;
		check(notification_model_submit(&test_model,&message,index+1,NULL)==0,
			"persistent critical item fills the bounded queue");
	}
	message=test_message("Newest"),message.urgency=NOTIFICATION_URGENCY_CRITICAL,message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,100,NULL)==0&&
		test_model.count==NOTIFICATION_QUEUE_MAX&&!test_model_has(transient),
		"full queue deterministically evicts the oldest transient item first");
}

static void test_snapshot(void){
	notification_message message=test_message("Older");
	static notification_summary summaries[NOTIFICATION_SNAPSHOT_MAX];
	uint32_t older=0,transient=0,other=0,newer=0;
	size_t count;
	message.timeout_ms=0;
	strlcpy(message.icon,"terminal",sizeof(message.icon));
	strlcpy(message.app_icon,"utilities-terminal",sizeof(message.app_icon));
	message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	check(notification_model_init(&test_model,49)==0&&
		notification_model_submit(&test_model,&message,1,&older)==0,
		"snapshot model queues its older persistent item");
	message=test_message("Transient"),message.flags=NOTIFICATION_FLAG_TRANSIENT;
	message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,2,&transient)==0,
		"snapshot model queues a transient item");
	message=test_message("Other output"),message.output=3,message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,3,&other)==0,
		"snapshot model queues another output");
	message=test_message("Newer"),message.timeout_ms=0;
	check(notification_model_submit(&test_model,&message,4,&newer)==0,
		"snapshot model queues its newer persistent item");
	memset(summaries,0,sizeof(summaries));
	count=notification_model_snapshot(&test_model,49,summaries,1);
	check(count==2&&summaries[0].id==newer&&!strcmp(summaries[0].title,"Newer"),
		"snapshot returns total matches and copies the newest item first");
	count=notification_model_snapshot(
		&test_model,49,summaries,NOTIFICATION_SNAPSHOT_MAX
	);
	check(count==2&&summaries[0].id==newer&&summaries[1].id==older&&
		summaries[0].id!=transient&&summaries[1].id!=other&&
		summaries[1].action_count==1&&!strcmp(summaries[1].actions[0].name,"open")&&
		!strcmp(summaries[1].icon,"terminal")&&
		!strcmp(summaries[1].app_icon,"utilities-terminal"),
		"snapshot excludes transient items and notifications from other outputs");
	errno=0;
	check(notification_model_dismiss_output(&test_model,3,older)<0&&errno==ENOENT&&
		notification_model_dismiss_output(&test_model,49,older)==1,
		"output-scoped dismissal cannot remove another output's notification");
}

static int test_daemon_clock(void*opaque,uint64_t*milliseconds){
	(void)opaque;
	*milliseconds=test_daemon_now;
	return 0;
}

static const notification_clock_ops test_daemon_clock_ops={.now_ms=test_daemon_clock};

static void test_window_reset(void){
	window_fake_fini(&test_window);
	window_fake_init(&test_window,TEST_WINDOW_WIDTH,TEST_WINDOW_HEIGHT);
	test_window.caps.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE|WINDOW_FEATURE_RESTACK|WINDOW_FEATURE_ACCESSIBILITY;
	test_window.caps.output_index=49;
	test_window.caps.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888);
	test_window.create_id=31;
}

static const notification_daemon_config test_daemon_config={
	.clock=&test_daemon_clock_ops,
	.window_ops=&window_fake_ops,
	.window_opaque=&test_window,
	.path=TEST_BUS_PATH,
	.default_output=49,
};

static void test_done(int bus,int async,const ipcbus_message*message,void*userdata){
	notification_test_reply*reply=userdata;
	int64_t id;
	(void)bus,(void)async;
	reply->done=true;
	reply->status=message->error?-message->error:message->status;
	if(ipcbus_view_int(ipcbus_view_get(message->value,"id"),&id))reply->id=(uint32_t)id;
	if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_ARRAY)return;
	reply->count=ipcbus_view_count(message->value);
	for(size_t index=0;index<reply->count&&index<2;index++)
		if(notification_summary_read(ipcbus_view_at(message->value,index),&reply->items[index])<0)
			reply->status=-EPROTO;
}

/* Calls the daemon from client and runs both until it answers; the writer is finished with. */
static bool test_call(int client,const char*name,ipcbus_writer*writer,notification_test_reply*reply){
	int call;
	memset(reply,0,sizeof(*reply));
	call=writer->error?-1:ipcbus_call_method_async_writer(client,TEST_BUS_PATH,name,writer,0,test_done,reply);
	ipcbus_writer_fini(writer);
	test_wait_while(call>=0&&!reply->done){
		(void)notification_daemon_step(&test_daemon,5);
		(void)ipcbus_poll(client,5);
	}
	return reply->done;
}

/* Runs both a few times, for what the daemon sends of its own. */
static void test_pump(int client){
	for(unsigned round=0;round<4;round++){
		(void)notification_daemon_step(&test_daemon,5);
		(void)ipcbus_poll(client,5);
	}
}

static void test_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	notification_test_events*events=userdata;
	const char*reason;
	int64_t id;
	(void)bus,(void)subscription;
	if(message->type!=IPCBUS_MSG_EVENT)return;
	/* Changed carries nothing, Closed the id it is about. */
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"id"),&id)){events->changed++;return;}
	events->closed++,events->closed_id=(uint32_t)id,events->closed_action=-2;
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"action"),&events->closed_action);
	reason=ipcbus_view_string(ipcbus_view_get(message->value,"reason"),NULL);
	strlcpy(events->closed_reason,reason?reason:"",sizeof(events->closed_reason));
}

static void test_write_target(ipcbus_writer*writer,uint32_t output,uint32_t id,int64_t action){
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"output");
	ipcbus_write_int(writer,output);
	if(id){
		ipcbus_write_key(writer,"id");
		ipcbus_write_int(writer,id);
	}
	if(action>=0){
		ipcbus_write_key(writer,"action");
		ipcbus_write_int(writer,action);
	}
	ipcbus_write_map_end(writer);
}

static void test_daemon_bus(void){
	static notification_test_events events;
	static notification_message message;
	static notification_test_reply reply;
	static ipcbus_writer writer;
	uint32_t id;
	int client;
	message=test_message("Bus wait");
	memset(&test_daemon,0,sizeof(test_daemon)),memset(&events,0,sizeof(events));
	test_window_reset(),test_daemon_now=100;
	check(notification_daemon_init(&test_daemon,&test_daemon_config)==0&&
		notification_daemon_open(&test_daemon)==0&&test_daemon.bus>=0,
		"the daemon serves its methods and channels on the bus");
	client=ipcbus_create();
	check(client>=0&&ipcbus_subscribe(client,TEST_BUS_PATH,"Changed",test_event,&events)>=0&&
		ipcbus_subscribe(client,TEST_BUS_PATH,"Closed",test_event,&events)>=0,
		"a client subscribes to the daemon's channels");
	message.flags|=NOTIFICATION_FLAG_WAIT,message.timeout_ms=0,message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	ipcbus_writer_init(&writer,NULL,0);
	notification_message_write(&writer,&message);
	check(test_call(client,"Submit",&writer,&reply)&&!reply.status&&reply.id&&
		test_daemon.model.count==1&&!(test_daemon.model.items[0].message.flags&NOTIFICATION_FLAG_WAIT)&&
		test_daemon.waiter_count==1&&test_daemon.waiters[0].bus==ipcbus_bus_id(client)&&
		test_daemon.waiters[0].id==reply.id,
		"Submit answers the id and keeps who waits for it, without storing the wait");
	id=reply.id;
	test_pump(client);
	check(events.changed>=1&&test_window.presents>=1,
		"a submitted notification is shown and announced on Changed");
	test_write_target(&writer,49,0,-1);
	check(test_call(client,"List",&writer,&reply)&&!reply.status&&reply.count==1&&
		reply.items[0].id==id&&!strcmp(reply.items[0].title,"Bus wait")&&reply.items[0].output==49&&
		reply.items[0].action_count==1&&!strcmp(reply.items[0].actions[0].name,"open"),
		"List answers what the output shows");
	test_write_target(&writer,50,0,-1);
	check(test_call(client,"List",&writer,&reply)&&!reply.status&&!reply.count,
		"List of another output is empty");
	test_write_target(&writer,49,id+100U,-1);
	check(test_call(client,"Dismiss",&writer,&reply)&&reply.status==-ENOENT,
		"Dismiss of an id nobody shows fails with ENOENT");
	test_write_target(&writer,50,id,0);
	check(test_call(client,"Activate",&writer,&reply)&&reply.status==-ENOENT&&test_daemon.model.count==1,
		"Activate of a notification shown on another output fails with ENOENT");
	test_write_target(&writer,49,id,0);
	check(test_call(client,"Activate",&writer,&reply)&&!reply.status&&reply.id==id&&!test_daemon.model.count,
		"Activate picks the action and closes the notification");
	test_pump(client);
	check(events.closed==1&&events.closed_id==id&&!strcmp(events.closed_reason,"action")&&
		events.closed_action==0&&!test_daemon.waiter_count,
		"the submitter hears its notification closed by the action it picked");
	message=test_message("Bus expiry"),message.flags=NOTIFICATION_FLAG_WAIT,message.timeout_ms=10;
	ipcbus_writer_init(&writer,NULL,0);
	notification_message_write(&writer,&message);
	check(test_call(client,"Submit",&writer,&reply)&&!reply.status&&reply.id,
		"a notification that runs out is submitted");
	id=reply.id,test_daemon_now+=10;
	test_pump(client);
	check(events.closed==2&&events.closed_id==id&&!strcmp(events.closed_reason,"closed")&&
		events.closed_action==-1&&!test_daemon.model.count&&!test_daemon.waiter_count,
		"a notification that ran out closes for its submitter with no action");
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"body");
	ipcbus_write_string(&writer,"No title");
	ipcbus_write_map_end(&writer);
	check(test_call(client,"Submit",&writer,&reply)&&reply.status==-EINVAL&&!test_daemon.model.count,
		"Submit refuses a notification without a title");
	check(ipcbus_destroy(client)==0,"the client bus closes");
	check(notification_daemon_destroy(&test_daemon)==0&&test_daemon.bus<0&&!test_daemon.waiters&&
		!test_daemon.poll_fds&&!test_daemon.poll_map&&!test_daemon.poll_capacity,
		"the daemon releases its bus and storage");
	memset(&test_daemon,0,sizeof(test_daemon));
	check(notification_daemon_init(&test_daemon,&test_daemon_config)==0&&
		notification_daemon_open(&test_daemon)==0&&notification_daemon_destroy(&test_daemon)==0,
		"a daemon closed leaves its path free for the next");
}

/* The client calls, from a process of their own: they wait for answers the daemon here gives. */
static int test_client_child(void){
	static notification_summary items[4];
	static notification_message message;
	uint32_t id=0,second=0,action=NOTIFICATION_ACTION_NONE;
	size_t count=0;
	int bus=ipcbus_create(),failed=0;
	if(bus<0)return 64;
	message=test_message("Child submit");
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,&id)<0||!id)failed|=1;
	if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&count)<0||count!=1||items[0].id!=id)failed|=2;
	if(notification_client_dismiss(bus,TEST_BUS_PATH,49,id)<0)failed|=4;
	errno=0;
	if(notification_client_dismiss(bus,TEST_BUS_PATH,49,id)==0||errno!=ENOENT)failed|=8;
	message=test_message("Child wait"),message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	if(notification_client_submit_wait(bus,TEST_BUS_PATH,&message,&second,&action)<0||
		!second||second==id||action!=0)failed|=16;
	if(failed)printf("notification client child: failed checks %#x (%s)\n",failed,strerror(errno));
	return failed;
}

static void test_client_process(void){
	bool finished=false;
	int status=0;
	pid_t child;
	memset(&test_daemon,0,sizeof(test_daemon));
	test_window_reset(),test_daemon_now=100;
	check(notification_daemon_init(&test_daemon,&test_daemon_config)==0&&
		notification_daemon_open(&test_daemon)==0,"the daemon for the client calls opens");
	fflush(stdout);
	if((child=fork())==0)_exit(test_client_child());
	check(child>0,"the client process starts");
	test_wait_while(child>0&&!finished){
		(void)notification_daemon_step(&test_daemon,5);
		/* Whoever looks at the notification it waits on picks its action. */
		for(size_t index=0;index<test_daemon.model.count;index++)
			if(!strcmp(test_daemon.model.items[index].message.title,"Child wait"))
				(void)notification_daemon_activate(&test_daemon,test_daemon.model.items[index].id,0);
		finished=waitpid(child,&status,WNOHANG)==child;
	}
	if(child>0&&!finished){
		(void)kill(child,SIGKILL);
		(void)waitpid(child,&status,0);
	}
	check(finished&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"submit, list, dismiss and a submit that waits for its action work against a running daemon");
	check(notification_daemon_destroy(&test_daemon)==0,"the daemon for the client calls closes");
}

/* The node of role the window last published whose name starts with prefix, and how many there are. */
static const struct window_accessibility_node*test_node(const char*prefix,uint32_t role,size_t*count){
	const struct window_accessibility_node*found=NULL;
	size_t length=strlen(prefix),matched=0;
	for(size_t index=0;index<test_window.accessibility_count;index++){
		const struct window_accessibility_node*node=&test_window.accessibility_nodes[index];
		if(node->role!=role||node->name_length<length||
			memcmp(test_window.accessibility_text+node->name_offset,prefix,length))continue;
		if(!found)found=node;
		matched++;
	}
	if(count)*count=matched;
	return found;
}

/* Reads what the window was sent and lets the tree it publishes come due. */
static void test_settle(void){
	for(size_t index=0;index<test_daemon.output_count;index++)
		if(test_daemon.outputs[index]->active)
			(void)aux_lv_window_poll(test_daemon.outputs[index]->window,300);
}

/* What a daemon step does past its bus: the windows' events, then the refresh they asked for. */
static bool test_dispatch(void){
	for(size_t index=0;index<test_daemon.output_count;index++)
		if(notification_output_poll(&test_daemon,test_daemon.outputs[index])<0)return false;
	return !test_daemon.dirty||notification_outputs_refresh(&test_daemon)==0;
}

static void test_activate(const struct window_accessibility_node*node){
	if(!node)return;
	window_fake_accessibility_action(&test_window,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
}

/* A press and a release in the middle of node, as LVGL reads a pointer between them. */
static void test_click(const struct window_accessibility_node*node){
	struct window_event event;
	if(!node)return;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_MOTION,
		.input={
			.local_x=node->x+(int64_t)node->width/2,
			.local_y=node->y+(int64_t)node->height/2,
			.input_type=EV_REL,
		},
	};
	window_fake_events(&test_window,&event,1);
	event.type=WINDOW_EVENT_POINTER_BUTTON;
	event.input.input_type=EV_KEY,event.input.input_code=BTN_LEFT,event.input.input_value=1;
	window_fake_events(&test_window,&event,1);
	test_settle();
	event.input.input_value=0;
	window_fake_events(&test_window,&event,1);
	test_settle();
}

static void test_output_registry(void){
	static notification_daemon daemon;
	notification_output*first;
	memset(&daemon,0,sizeof(daemon));
	first=notification_output_get(&daemon,100);
	check(first&&first->index==100,"output registry allocates its initial sparse entry");
	for(unsigned index=1;index<64;index++)
		check(notification_output_get(&daemon,100U+index)!=NULL,
			"output registry grows beyond its initial pointer capacity");
	check(daemon.output_count==64&&daemon.output_capacity>=daemon.output_count&&
		notification_output_find(&daemon,100)==first&&first->index==100,
		"output registry growth preserves stable output objects");
	check(notification_output_get(&daemon,WINDOW_OUTPUT_INDEX_MAX)!=NULL&&
		daemon.output_count==65,
		"output registry accepts the highest usable output index");
	check(notification_output_remove(
		&daemon,notification_output_find(&daemon,132)
	)==0&&daemon.output_count==64&&!notification_output_find(&daemon,132),
		"output registry removes an inactive sparse entry");
	notification_output_registry_clear(&daemon);
	check(!daemon.outputs&&!daemon.output_count&&!daemon.output_capacity,
		"output registry cleanup releases every pointer slot");
}

static void test_window_stack(void){
	notification_message message=test_message("Window one");
	size_t count=0;
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	check(notification_model_init(&test_daemon.model,49)==0,"window test model initializes");
	test_daemon.window_ops=&window_fake_ops,test_daemon.window_opaque=&test_window;
	check(notification_model_submit(&test_daemon.model,&message,0,NULL)==0,
		"first window notification queues");
	message=test_message("Window two");
	check(notification_model_submit(&test_daemon.model,&message,1,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0&&test_window.creates==1&&test_window.presents>=1&&
		test_daemon.output_count==1&&test_daemon.outputs[0]->index==49&&test_daemon.outputs[0]->item_count==2,
		"one stacked output window presents two notifications");
	test_settle();
	check(test_node("Window one",WINDOW_ACCESSIBILITY_ROLE_LABEL,NULL)&&
		test_node("Window two",WINDOW_ACCESSIBILITY_ROLE_LABEL,NULL)&&
		test_node("Dismiss",WINDOW_ACCESSIBILITY_ROLE_BUTTON,&count)&&count==2&&
		!test_node("selftest",WINDOW_ACCESSIBILITY_ROLE_BUTTON,NULL),
		"each card reads its text, and only its dismiss button is a control");
	test_activate(test_node("Dismiss",WINDOW_ACCESSIBILITY_ROLE_BUTTON,NULL));
	check(test_dispatch()&&test_daemon.model.count==1&&test_daemon.outputs[0]->item_count==1,
		"an accessible dismiss closes its card and the stack shrinks");
	test_settle();
	test_click(test_node("Dismiss",WINDOW_ACCESSIBILITY_ROLE_BUTTON,NULL));
	check(test_dispatch()&&!test_daemon.model.count&&test_window.closes==test_window.opens&&!test_daemon.output_count,
		"a click on dismiss closes the last card and its window");
	notification_outputs_destroy(&test_daemon);
	check(!test_daemon.outputs&&!test_daemon.output_capacity,
		"window stack cleanup releases the sparse output registry");
}

/* Opens one card on an output of dpi (0: none reported) and returns the window's size. */
static bool test_card_window(uint32_t dpi,uint32_t*width,uint32_t*height){
	notification_message message=test_message("Density");
	bool ok;
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	if(dpi){
		test_window.caps.features|=WINDOW_FEATURE_PHYSICAL_SIZE;
		test_window.caps.dpi_x=test_window.caps.dpi_y=dpi;
	}
	test_daemon.window_ops=&window_fake_ops,test_daemon.window_opaque=&test_window;
	ok=notification_model_init(&test_daemon.model,49)==0&&
		notification_model_submit(&test_daemon.model,&message,0,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0&&test_window.creates==1;
	*width=test_window.info.width;
	*height=test_window.info.height;
	notification_outputs_destroy(&test_daemon);
	return ok;
}

/* Cards are sized at the base density and scaled like other windows. */
static void test_window_density(void){
	uint32_t width=0,height=0;
	check(test_card_window(0,&width,&height)&&width==NOTIFICATION_WINDOW_WIDTH&&
		height==NOTIFICATION_CARD_HEIGHT,"a card at the base density keeps its base size");
	check(test_card_window(2U*SHELL_PREFS_DPI_DEFAULT,&width,&height)&&
		height==2U*NOTIFICATION_CARD_HEIGHT&&
		width==TEST_WINDOW_WIDTH-4U*NOTIFICATION_WINDOW_MARGIN,
		"a card on a dense output doubles, its margins too, within the output");
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
}

/* Two outputs of different density stay at their own when either renders again. */
static void test_window_two_densities(void){
	notification_message dense=test_message("Dense output"),plain=test_message("Plain output");
	notification_output*first=NULL;
	bool ok;
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	test_window.caps.features|=WINDOW_FEATURE_PHYSICAL_SIZE;
	test_window.caps.dpi_x=test_window.caps.dpi_y=2U*SHELL_PREFS_DPI_DEFAULT;
	test_daemon.window_ops=&window_fake_ops,test_daemon.window_opaque=&test_window;
	dense.output=49;
	plain.output=50;
	ok=notification_model_init(&test_daemon.model,49)==0&&
		notification_model_submit(&test_daemon.model,&dense,0,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0&&test_daemon.output_count==1;
	if(ok)first=test_daemon.outputs[0];
	/* The second output reports no physical size: the base density. */
	test_window.caps.features&=~WINDOW_FEATURE_PHYSICAL_SIZE;
	ok=ok&&notification_model_submit(&test_daemon.model,&plain,1,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0&&test_daemon.output_count==2;
	check(ok&&test_window.info.height==NOTIFICATION_CARD_HEIGHT,"the plain output opens at the base size");
	lv_obj_t*list=NULL;
	int rendered=ok&&first?notification_output_render(&test_daemon,first):-2;
	if(rendered>=0){
		lv_obj_t*screen=(lv_obj_t*)aux_lv_window_screen(first->window);
		list=screen?lv_obj_get_child(screen,0):NULL;
		if(list)lv_obj_update_layout(list);
	}
	check(list&&lv_obj_get_child(list,0)&&
		lv_obj_get_height(lv_obj_get_child(list,0))==(int32_t)(2U*NOTIFICATION_CARD_HEIGHT),
		"the dense output renders its card at its own density after the plain one opened");
	notification_outputs_destroy(&test_daemon);
	shell_prefs_set_ui_dpi(SHELL_PREFS_DPI_DEFAULT);
}

static notification_message test_action_message(const char*title){
	notification_message message=test_message(title);
	message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	return message;
}

static void test_window_actions(void){
	notification_message message=test_action_message("Pointer action");
	notification_output*output;
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	check(notification_model_init(&test_daemon.model,49)==0,"action window model initializes");
	test_daemon.window_ops=&window_fake_ops,test_daemon.window_opaque=&test_window;
	check(notification_model_submit(&test_daemon.model,&message,0,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0,
		"action notification shows its card");
	output=test_daemon.outputs[0];
	check(output->action_targets[0][0].id==test_daemon.model.items[0].id&&
		output->default_actions[0]==NOTIFICATION_ACTION_NONE,
		"the action's button acts for its own notification");
	test_settle();
	test_click(test_node("Open",WINDOW_ACCESSIBILITY_ROLE_BUTTON,NULL));
	check(test_dispatch()&&!test_daemon.model.count,
		"a click on the action activates and removes the notification");
	message=test_action_message("Accessible action");
	check(notification_model_submit(&test_daemon.model,&message,1,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0,
		"accessible action notification shows its card");
	test_settle();
	test_activate(test_node("Open",WINDOW_ACCESSIBILITY_ROLE_BUTTON,NULL));
	check(test_dispatch()&&!test_daemon.model.count,
		"an accessible activation of the named action removes the notification");
	notification_outputs_destroy(&test_daemon);
	check(!test_daemon.outputs&&!test_daemon.output_capacity,
		"action window cleanup releases its output registry");
}

static void test_window_default_action(void){
	notification_message message=test_action_message("Default action");
	const struct window_accessibility_node*card;
	strlcpy(
		message.actions[0].name,NOTIFICATION_ACTION_DEFAULT,
		sizeof(message.actions[0].name)
	);
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	check(notification_model_init(&test_daemon.model,49)==0,
		"default-action window model initializes");
	test_daemon.window_ops=&window_fake_ops,test_daemon.window_opaque=&test_window;
	check(notification_model_submit(&test_daemon.model,&message,0,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0,
		"default-action notification shows its card");
	test_settle();
	card=test_node("selftest Default action",WINDOW_ACCESSIBILITY_ROLE_BUTTON,NULL);
	check(test_daemon.outputs[0]->default_actions[0]==0&&card&&
		!test_node("Open",WINDOW_ACCESSIBILITY_ROLE_BUTTON,NULL),
		"the default action makes the card a button instead of adding one");
	test_click(card);
	check(test_dispatch()&&!test_daemon.model.count,
		"a click on the card activates and removes the default-action notification");
	message=test_action_message("Accessible default action");
	strlcpy(
		message.actions[0].name,NOTIFICATION_ACTION_DEFAULT,
		sizeof(message.actions[0].name)
	);
	check(notification_model_submit(&test_daemon.model,&message,1,NULL)==0&&
		notification_outputs_refresh(&test_daemon)==0,
		"accessible default-action notification shows its card");
	test_settle();
	test_activate(test_node("selftest Accessible default action",WINDOW_ACCESSIBILITY_ROLE_BUTTON,NULL));
	check(test_dispatch()&&!test_daemon.model.count,
		"an accessible activation of the card selects the default action");
	notification_outputs_destroy(&test_daemon);
}

int main(void){
	static notification_daemon empty;
	test_protocol();
	test_queue();
	test_snapshot();
	test_daemon_bus();
	test_client_process();
	test_output_registry();
	test_window_stack();
	test_window_density();
	test_window_two_densities();
	test_window_actions();
	test_window_default_action();
	check(notification_daemon_destroy(&empty)==0,
		"destroying an uninitialized daemon is a no-op");
	if(failures){
		printf("notification selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("notification selftest: all checks passed\n");
	return 0;
}
