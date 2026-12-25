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
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<unistd.h>
#include<sys/wait.h>

#define TEST_WINDOW_WIDTH 480U
#define TEST_WINDOW_HEIGHT 320U
#define TEST_BUS_PATH "/test/notifications"
#define TEST_BUS_ROUNDS 200U
#define TEST_WAITER_TOTAL 64U
#define TEST_WAITER_PER_APP 4U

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

struct notification_test_policy_events{
	notification_policy policy;
	unsigned changed;
	bool valid;
};

static unsigned failures;
static uint32_t test_auth_foreign_id;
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
		.importance=NOTIFICATION_IMPORTANCE_HIGH,
		.output=49,
		.action_count=1,
		.heads_up=true,
		.title="Newer",
		.body="Second body",
		.app="selftest",
		.icon="settings",
		.app_icon="utilities-terminal",
		.actions={{.name="open",.label="Open"}},
	};
	static ipcbus_writer writer;
	ipcbus_view value;
	const void *data;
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
		decoded_summary.importance==NOTIFICATION_IMPORTANCE_HIGH&&decoded_summary.heads_up&&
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
	{
		static notification_policy policy,decoded_policy;
		static notification_channel channel;
		notification_policy_init(&policy);
		policy.dnd=true,policy.dnd_allow_critical=false;
		notification_channel_init(&channel);
		strlcpy(channel.app,"selftest",sizeof(channel.app));
		strlcpy(channel.category,"messages",sizeof(channel.category));
		channel.importance=NOTIFICATION_IMPORTANCE_HIGH,channel.bypass_dnd=true;
#ifdef NOTIFICATION_CHANNEL_HAS_PRIVILEGED
		channel.privileged=true;
#endif
		check(notification_policy_set_channel(&policy,&channel)==1,
			"a notification channel is added to a policy");
		ipcbus_writer_init(&writer,NULL,0);
		notification_policy_write(&writer,&policy);
		value=test_value(&writer,&data,&length);
		check(value.at&&notification_policy_read(value,&decoded_policy)==0&&
			decoded_policy.dnd&&!decoded_policy.dnd_allow_critical&&
			decoded_policy.count==1&&
			!strcmp(decoded_policy.channels[0].app,"selftest")&&
			!strcmp(decoded_policy.channels[0].category,"messages")&&
			decoded_policy.channels[0].importance==NOTIFICATION_IMPORTANCE_HIGH&&
			decoded_policy.channels[0].bypass_dnd
#ifdef NOTIFICATION_CHANNEL_HAS_PRIVILEGED
			&&decoded_policy.channels[0].privileged
#endif
			,
			"a notification policy round-trips its DND and channel rules");
		ipcbus_writer_fini(&writer);
		check(notification_policy_set_channel(&decoded_policy,&decoded_policy.channels[0])==1&&
			decoded_policy.count==1,
			"setting a known channel replaces it instead of duplicating it");
	}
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

static void test_channels(void){
	static notification_model model;
	static notification_message message;
	static notification_channel channel;
	uint32_t normal=0,high=0,low=0,critical=0,bypass=0;
	message=test_message("Channel normal"),message.timeout_ms=0;
	check(notification_model_init(&model,49)==0,
		"the channel test model initializes");
	check(notification_model_submit(&model,&message,1,&normal)==0&&
		model.count==1&&model.policy.count==0&&
		!model.items[0].heads_up&&model.items[0].popup,
		"a normal notification discovers its channel and still pops up");
	notification_channel_init(&channel);
	strlcpy(channel.app,message.app,sizeof(channel.app));
	strlcpy(channel.category,message.category,sizeof(channel.category));
	channel.importance=NOTIFICATION_IMPORTANCE_HIGH;
	check(notification_policy_set_channel(&model.policy,&channel)==1,
		"a known channel can be raised to high importance");
	message=test_message("Channel high"),message.timeout_ms=0;
	check(notification_model_submit(&model,&message,2000,&high)==0&&
		model.count==2&&model.items[1].heads_up&&model.items[1].popup,
		"a high-importance channel presents a heads-up notification");
	channel.importance=NOTIFICATION_IMPORTANCE_LOW;
	check(notification_policy_set_channel(&model.policy,&channel)==1,
		"a known channel can be silenced");
	message=test_message("Channel low"),message.timeout_ms=0;
	check(notification_model_submit(&model,&message,3000,&low)==0&&
		model.count==3&&!model.items[2].heads_up&&!model.items[2].popup,
		"a low-importance channel keeps its notification out of the popup stack");
	channel.importance=NOTIFICATION_IMPORTANCE_NORMAL;
	check(notification_policy_set_channel(&model.policy,&channel)==1,
		"a known channel can return to normal importance");
	message=test_message("Channel critical"),message.timeout_ms=0;
	message.urgency=NOTIFICATION_URGENCY_CRITICAL;
	check(notification_model_submit(&model,&message,4000,&critical)==0&&
		model.items[3].heads_up&&model.items[3].popup,
		"critical urgency on a normal channel is still a heads-up");
	model.policy.dnd=true,model.policy.dnd_allow_critical=true;
	message=test_message("DND normal"),message.timeout_ms=0;
	check(notification_model_submit(&model,&message,5000,NULL)==0&&
		!model.items[4].popup&&!model.items[4].heads_up,
		"DND suppresses a normal notification without losing it");
	message=test_message("DND critical"),message.timeout_ms=0;
	message.urgency=NOTIFICATION_URGENCY_CRITICAL;
	check(notification_model_submit(&model,&message,6000,NULL)==0&&
		model.items[5].popup&&model.items[5].heads_up,
		"DND lets critical urgency through when it is allowed");
	channel.importance=NOTIFICATION_IMPORTANCE_HIGH,channel.bypass_dnd=true;
	check(notification_policy_set_channel(&model.policy,&channel)==1,
		"a high channel can bypass DND");
	message=test_message("DND bypass"),message.timeout_ms=0;
	check(notification_model_submit(&model,&message,7000,&bypass)==0&&
		model.items[6].popup&&model.items[6].heads_up,
		"a channel that bypasses DND still presents its heads-up");
	{
		static notification_summary summaries[NOTIFICATION_SNAPSHOT_MAX];
		size_t count=notification_model_snapshot(&model,49,summaries,NOTIFICATION_SNAPSHOT_MAX);
		check(count==7&&summaries[0].id==bypass&&summaries[0].heads_up&&
			summaries[0].importance==NOTIFICATION_IMPORTANCE_HIGH,
			"List still carries DND-suppressed and low notifications");
	}
	for (unsigned int index = 0; index < NOTIFICATION_CHANNEL_MAX + 8U; index++) {
		message = test_message("Auto channel");
		message.timeout_ms=0;
		snprintf(message.category, sizeof(message.category), "auto.%u", index);
		check(notification_model_submit(&model, &message, 8000 + index, NULL) == 0,
			"auto-discovered categories do not consume persisted channel slots");
	}
	check(model.policy.count == 1,
		"auto-discovered channels stay out of persisted notification policy");
	{
		static notification_model rate_model;
		static notification_message first,second,other;
		first=test_message("Heads-up first");
		second=test_message("Heads-up second");
		other=test_message("Heads-up other");
		check(notification_model_init(&rate_model,49)==0,
			"the heads-up rate-limit model initializes");
		first.urgency=NOTIFICATION_URGENCY_CRITICAL;
		check(notification_model_submit(&rate_model,&first,1000,NULL)==0&&
			rate_model.items[0].heads_up,
			"the first high-priority notification gets a heads-up");
		second.urgency=NOTIFICATION_URGENCY_CRITICAL;
		strlcpy(second.category,"rate.second",sizeof(second.category));
		check(notification_model_submit(&rate_model,&second,1100,NULL)==0&&
			!rate_model.items[1].heads_up&&rate_model.items[1].popup,
			"one app's rapid heads-ups are rate limited without hiding its card");
		strlcpy(other.app,"other",sizeof(other.app));
		other.urgency=NOTIFICATION_URGENCY_CRITICAL;
		strlcpy(other.category,"rate.other",sizeof(other.category));
		check(notification_model_submit(&rate_model,&other,1100,NULL)==0&&
			rate_model.items[2].heads_up,
			"heads-up rate limiting is isolated per app");
	}
}

static int test_daemon_clock(void*opaque,uint64_t*milliseconds){
	(void)opaque;
	*milliseconds=test_daemon_now;
	return 0;
}

static const notification_clock_ops test_daemon_clock_ops={.now_ms=test_daemon_clock};

static int test_identity_app(void*opaque,uid_t uid,char*app,size_t size){
	const char*name;
	char generated[NOTIFICATION_APP_MAX+1];
	(void)opaque;
	if(uid==1234)name="selftest";
	else if(uid==5678)name="other";
	else if(uid>=2000&&uid<2004){
		snprintf(generated,sizeof(generated),"fill%u",(unsigned)(uid-2000));
		name=generated;
	}
	else{errno=EACCES;return -1;}
	if(strlen(name)>=size){errno=ENAMETOOLONG;return -1;}
	strcpy(app,name);
	return 0;
}

static const notification_identity_ops test_identity_ops={
	.app_for_uid=test_identity_app,
};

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
	.identity=&test_identity_ops,
	.path=TEST_BUS_PATH,
	.default_output=49,
};

static notification_policy test_store_policy;
static unsigned test_store_loads,test_store_saves;
static bool test_store_fail_save;

static int test_store_load(void*opaque,notification_policy*policy){
	(void)opaque;
	*policy=test_store_policy;
	test_store_loads++;
	return 0;
}

static int test_store_save(void*opaque,const notification_policy*policy){
	(void)opaque;
	if(test_store_fail_save){errno=EIO;return -1;}
	test_store_policy=*policy;
	test_store_saves++;
	return 0;
}

static const notification_policy_store_ops test_store_ops={
	.load=test_store_load,
	.save=test_store_save,
};

static void test_policy_store(void){
	static notification_daemon daemon;
	notification_daemon_config config=test_daemon_config;
	notification_channel channel;
	notification_policy_init(&test_store_policy);
	test_store_policy.dnd=true,test_store_policy.dnd_allow_critical=false;
	notification_channel_init(&channel);
	strlcpy(channel.app,"selftest",sizeof(channel.app));
	strlcpy(channel.category,"stored",sizeof(channel.category));
	channel.importance=NOTIFICATION_IMPORTANCE_HIGH,channel.bypass_dnd=true;
	check(notification_policy_set_channel(&test_store_policy,&channel)==1,
		"the policy store fixture holds a channel");
	test_store_loads=test_store_saves=0,test_store_fail_save=false;
	config.policy_store=&test_store_ops;
	memset(&daemon,0,sizeof(daemon));
	check(notification_daemon_init(&daemon,&config)==0&&test_store_loads==1&&
		daemon.model.policy.dnd&&!daemon.model.policy.dnd_allow_critical&&
		daemon.model.policy.count==1,
		"the daemon loads its notification policy at startup");
	channel.importance=NOTIFICATION_IMPORTANCE_NORMAL,channel.bypass_dnd=false;
	check(notification_daemon_set_channel(&daemon,0,&channel)==0&&test_store_saves==1&&
		notification_policy_find_channel(
			&test_store_policy,"selftest","stored"
		)->importance==NOTIFICATION_IMPORTANCE_NORMAL,
		"a channel change is saved before it takes effect");
	check(notification_daemon_set_dnd(&daemon,0,false,true)==0&&test_store_saves==2&&
		!test_store_policy.dnd&&test_store_policy.dnd_allow_critical,
		"a DND change is saved with the live policy");
	test_store_fail_save=true;
	errno=0;
	check(notification_daemon_set_dnd(&daemon,0,true,false)<0&&errno==EIO&&
		!daemon.model.policy.dnd&&daemon.model.policy.dnd_allow_critical&&
		test_store_saves==2,
		"a failed policy save rolls the live DND state back");
	test_store_fail_save=false;
	check(notification_daemon_destroy(&daemon)==0,
		"the policy store daemon releases its state");
}

static void test_policy_channel_capacity(void){
	static notification_daemon daemon,restored;
	notification_daemon_config config=test_daemon_config;
	notification_channel channel;
	const notification_channel*known;
	bool full=true;
	notification_policy_init(&test_store_policy);
	test_store_loads=test_store_saves=0,test_store_fail_save=false;
	config.policy_store=&test_store_ops;
	memset(&daemon,0,sizeof(daemon));
	check(notification_daemon_init(&daemon,&config)==0,
		"the channel capacity fixture daemon starts");
	for(unsigned app=0;app<4;app++)
		for(unsigned category=0;category<NOTIFICATION_CHANNEL_PER_APP_MAX;category++){
			notification_channel_init(&channel);
			snprintf(channel.app,sizeof(channel.app),"fill%u",app);
			snprintf(channel.category,sizeof(channel.category),"cat.%u",category);
			if(notification_daemon_set_channel(&daemon,2000+app,&channel)<0)full=false;
		}
	check(full&&daemon.model.policy.count==NOTIFICATION_CHANNEL_MAX,
		"four apps can declare eight channels each");
	notification_channel_init(&channel);
	strlcpy(channel.app,"failed-save",sizeof(channel.app));
	strlcpy(channel.category,"preserve",sizeof(channel.category));
	test_store_fail_save=true;
	errno=0;
	check(notification_daemon_set_channel(&daemon,0,&channel)<0&&errno==EIO&&
		daemon.model.policy.count==NOTIFICATION_CHANNEL_MAX&&
		notification_policy_find_channel(&daemon.model.policy,"fill0","cat.0")&&
		!notification_policy_find_channel(&daemon.model.policy,"failed-save","preserve")&&
		notification_policy_find_channel(&test_store_policy,"fill0","cat.0")&&
		!notification_policy_find_channel(&test_store_policy,"failed-save","preserve"),
		"a failed privileged save restores the evicted app channel");
	test_store_fail_save=false;
	notification_channel_init(&channel);
	strlcpy(channel.app,"fifth",sizeof(channel.app));
	strlcpy(channel.category,"muted",sizeof(channel.category));
	channel.importance=NOTIFICATION_IMPORTANCE_LOW;
	check(notification_daemon_set_channel(&daemon,0,&channel)==0&&
		daemon.model.policy.count==NOTIFICATION_CHANNEL_MAX&&
		notification_policy_find_channel(&daemon.model.policy,"fifth","muted"),
		"root can mute a new app after app declarations fill the table");
	notification_channel_init(&channel);
	strlcpy(channel.app,"auto-only",sizeof(channel.app));
	strlcpy(channel.category,"first-use",sizeof(channel.category));
	channel.importance=NOTIFICATION_IMPORTANCE_LOW;
	check(notification_daemon_set_channel(&daemon,0,&channel)==0&&
		notification_policy_find_channel(&daemon.model.policy,"auto-only","first-use"),
		"root can configure an auto-only category after the table is full");
	known=notification_policy_find_channel(&daemon.model.policy,"fill0","cat.0");
	check(known==NULL,
		"a privileged insertion evicts an app-declared default");
#ifdef NOTIFICATION_CHANNEL_HAS_PRIVILEGED
	check(notification_policy_remove_channel(
		&daemon.model.policy,"fill1","cat.0"
	)==1&&daemon.model.policy.count==NOTIFICATION_CHANNEL_MAX-1U,
		"an app-declared channel can be removed from policy storage");
	notification_channel_init(&channel);
	strlcpy(channel.app,"selftest",sizeof(channel.app));
	strlcpy(channel.category,"removable",sizeof(channel.category));
	check(notification_daemon_set_channel(&daemon,1234,&channel)==0&&
		notification_daemon_remove_channel(
			&daemon,1234,"selftest","removable"
		)==0,
		"an app can remove its own channel through the service");
#endif
	check(test_store_policy.count==daemon.model.policy.count&&
		notification_policy_find_channel(
		&test_store_policy,"fifth","muted"
		)&&notification_policy_find_channel(
			&test_store_policy,"auto-only","first-use"
		),
		"privileged channels persist after the table is full");
	check(notification_daemon_destroy(&daemon)==0,
		"the channel capacity daemon closes");
	memset(&restored,0,sizeof(restored));
	check(notification_daemon_init(&restored,&config)==0&&
		notification_policy_find_channel(
			&restored.model.policy,"fifth","muted"
		)&&notification_policy_find_channel(
			&restored.model.policy,"auto-only","first-use"
		),
		"privileged channel writes survive a daemon restart");
	check(notification_daemon_destroy(&restored)==0,
		"the restored channel capacity daemon closes");
}

static bool test_read_policy(int client,notification_policy*policy){
	ipcbus_result result={.timeout_ms=1000};
	bool valid=false;
	if(ipcbus_read_property(client,TEST_BUS_PATH,"Policy",&result)>=0&&
		result.status>=0)valid=notification_policy_read(result.value,policy)==0;
	ipcbus_result_release(client,&result);
	return valid;
}

static void test_policy_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	struct notification_test_policy_events*events=userdata;
	(void)bus;(void)subscription;
	if(!message->value.at||notification_policy_read(message->value,&events->policy)<0)return;
	events->changed++;
	events->valid=true;
}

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

static void test_submit_public_from_other_uid(void){
	static const char*const methods[]={
		"Submit","List","Dismiss","Activate","SetDnd","SetChannel","RemoveChannel",
	};
	struct result{int error[7],status[7];}result={0};
	struct pollfd ready;
	int pipefd[2],status;
	pid_t child;
	if(pipe(pipefd)<0){check(false,"create notification peer pipe");return;}
	if((child=fork())<0){
		close(pipefd[0]);close(pipefd[1]);
		check(false,"fork notification peer");
		return;
	}
	if(!child){
		int client=-1;
		close(pipefd[0]);
		if(setgroups(0,NULL)<0||setgid(1001)<0||setuid(1001)<0){
			result.error[0]=errno;
			(void)write(pipefd[1],&result,sizeof(result));_exit(1);
		}
		client=ipcbus_create();
		if(client<0){
			result.error[0]=errno;
			(void)write(pipefd[1],&result,sizeof(result));_exit(2);
		}
		ipcbus_set_timeout(client,1000);
		for(size_t i=0;i<7;i++){
			ipcbus_writer writer;
			ipcbus_result reply={0};
			ipcbus_writer_init(&writer,NULL,0);
			ipcbus_write_int(&writer,1);
			if(writer.error||ipcbus_call_method_writer(client,TEST_BUS_PATH,methods[i],&writer,&reply)<0)
				result.error[i]=writer.error?:errno;
			else result.status[i]=reply.status;
			ipcbus_writer_fini(&writer);
			ipcbus_result_release(client,&reply);
		}
		ipcbus_destroy(client);
		(void)write(pipefd[1],&result,sizeof(result));
		_exit(0);
	}
	close(pipefd[1]);
	ready=(struct pollfd){.fd=pipefd[0],.events=POLLIN};
	for(unsigned attempt=0;attempt<600&&!ready.revents;attempt++){
		(void)notification_daemon_step(&test_daemon,5);
		if(poll(&ready,1,0)<0)break;
	}
	bool ok=ready.revents&&read(pipefd[0],&result,sizeof(result))==(ssize_t)sizeof(result)&&
		!result.error[0]&&result.status[0]==-EINVAL&&!test_daemon.model.count;
	for(size_t i=1;ok&&i<7;i++)
		if(result.error[i])ok=false;
	check(ok,"another user reaches all exposed notification methods without bus EACCES");
	close(pipefd[0]);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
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
	static struct notification_test_policy_events policy_events;
	static notification_message message;
	static notification_test_reply reply;
	static notification_policy policy;
	static ipcbus_writer writer;
	uint32_t id;
	int client,policy_subscription;
	message=test_message("Bus wait");
	memset(&test_daemon,0,sizeof(test_daemon)),memset(&events,0,sizeof(events));
	memset(&policy_events,0,sizeof(policy_events));
	test_window_reset(),test_daemon_now=100;
	check(notification_daemon_init(&test_daemon,&test_daemon_config)==0&&
		notification_daemon_open(&test_daemon)==0&&test_daemon.bus>=0,
		"the daemon serves its methods and channels on the bus");
	test_submit_public_from_other_uid();
	client=ipcbus_create();
	check(client>=0&&ipcbus_subscribe(client,TEST_BUS_PATH,"Changed",test_event,&events)>=0&&
		ipcbus_subscribe(client,TEST_BUS_PATH,"Closed",test_event,&events)>=0,
		"a client subscribes to the daemon's channels");
	policy_subscription=ipcbus_watch_property(
		client,TEST_BUS_PATH,"Policy",test_policy_event,&policy_events
	);
	check(policy_subscription>=0,
		"a client watches the read-only notification policy property");
	message.flags|=NOTIFICATION_FLAG_WAIT,message.timeout_ms=0,message.action_count=1;
	strlcpy(message.actions[0].name,"open",sizeof(message.actions[0].name));
	strlcpy(message.actions[0].label,"Open",sizeof(message.actions[0].label));
	ipcbus_writer_init(&writer,NULL,0);
	notification_message_write(&writer,&message);
	check(test_call(client,"Submit",&writer,&reply),
		"Submit is answered");
	check(!reply.status,
		"Submit succeeds");
	check(reply.id&&test_daemon.model.count==1&&
		!(test_daemon.model.items[0].message.flags&NOTIFICATION_FLAG_WAIT)&&
		test_daemon.waiter_count==1&&test_daemon.waiters[0].bus==ipcbus_bus_id(client)&&
		test_daemon.waiters[0].id==reply.id,
		"Submit answers the id and keeps who waits for it, without storing the wait");
	id=reply.id;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"enabled");
	ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"allowCritical");
	ipcbus_write_bool(&writer,true);
	ipcbus_write_map_end(&writer);
	check(test_call(client,"SetDnd",&writer,&reply)&&!reply.status&&
		test_daemon.model.policy.dnd&&test_daemon.model.policy.dnd_allow_critical&&
		!test_daemon.model.items[0].popup&&!test_daemon.model.items[0].heads_up,
		"SetDnd changes the live DND policy");
	test_pump(client);
	check(test_read_policy(client,&policy)&&policy.dnd&&policy.dnd_allow_critical&&
		policy_events.valid&&policy_events.changed>=1&&policy_events.policy.dnd,
		"SetDnd publishes the policy property and its change event");
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"app");
	ipcbus_write_string(&writer,"selftest");
	ipcbus_write_key(&writer,"category");
	ipcbus_write_string(&writer,"test.category");
	ipcbus_write_key(&writer,"importance");
	ipcbus_write_string(&writer,"high");
	ipcbus_write_key(&writer,"bypassDnd");
	ipcbus_write_bool(&writer,true);
	ipcbus_write_map_end(&writer);
	check(test_call(client,"SetChannel",&writer,&reply)&&!reply.status&&
		test_daemon.model.policy.count==1&&
		test_daemon.model.policy.channels[0].importance==NOTIFICATION_IMPORTANCE_HIGH&&
		test_daemon.model.policy.channels[0].bypass_dnd&&
		test_daemon.model.items[0].popup&&test_daemon.model.items[0].heads_up,
		"SetChannel changes one channel without disturbing DND");
	test_pump(client);
	check(test_read_policy(client,&policy)&&policy.count==1&&
		policy.channels[0].importance==NOTIFICATION_IMPORTANCE_HIGH,
		"SetChannel publishes the updated policy");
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
	if(policy_subscription>=0)(void)ipcbus_close(policy_subscription);
	check(ipcbus_destroy(client)==0,"the client bus closes");
	check(notification_daemon_destroy(&test_daemon)==0&&test_daemon.bus<0&&!test_daemon.waiters&&
		!test_daemon.poll_fds&&!test_daemon.poll_map&&!test_daemon.poll_capacity,
		"the daemon releases its bus and storage");
	memset(&test_daemon,0,sizeof(test_daemon));
	check(notification_daemon_init(&test_daemon,&test_daemon_config)==0&&
		notification_daemon_open(&test_daemon)==0&&notification_daemon_destroy(&test_daemon)==0,
		"a daemon closed leaves its path free for the next");
}

static int test_auth_child(void){
	static notification_channel channel;
	static notification_message message;
	static notification_policy policy;
	static notification_summary items[4];
	uint32_t waits[TEST_WAITER_PER_APP];
	const notification_channel*known;
	uint32_t id=0;
	size_t before=0,after=0,index;
	int bus,failed=0;
	if(geteuid()!=0)return 0;
	if(setgid(1234)<0||setuid(1234)<0)return 1;
	if((bus=ipcbus_create())<0)return 2;
	{
		ipcbus_value*value=ipcbus_value_bool(true);
		int property=value?ipcbus_create_property(
			bus,TEST_BUS_PATH,"Hijack",IPCBUS_PROP_READONLY,
			value,NULL,NULL
		):-1;
		int saved=errno;
		if(value)ipcbus_value_free(value);
		if(property>=0){
			failed|=524288;
			(void)ipcbus_close(property);
		}else if(saved!=EACCES)failed|=524288;
	}
	errno=0;
	if(notification_client_set_dnd(bus,TEST_BUS_PATH,true,true)==0||errno!=EACCES)failed|=1;
	notification_channel_init(&channel);
	strlcpy(channel.app,"other",sizeof(channel.app));
	strlcpy(channel.category,"auth",sizeof(channel.category));
	errno=0;
	if(notification_client_set_channel(bus,TEST_BUS_PATH,&channel)==0||errno!=EACCES)failed|=2;
	strlcpy(channel.app,"selftest",sizeof(channel.app));
	if(notification_client_set_channel(bus,TEST_BUS_PATH,&channel)<0)failed|=4;
	{
		bool limited=false;
		for(size_t index=0;index<NOTIFICATION_CHANNEL_PER_APP_MAX+2U;index++){
			snprintf(channel.category,sizeof(channel.category),"auth.%zu",index);
			errno=0;
			if(notification_client_set_channel(bus,TEST_BUS_PATH,&channel)<0){
				if(errno==ENOSPC){limited=true;break;}
				failed|=4;
			}
		}
		if(!limited)failed|=4;
	}
	errno=0;
	if(notification_client_remove_channel(
		bus,TEST_BUS_PATH,"other","auth"
	)==0||errno!=EACCES)failed|=4194304;
	if(notification_client_remove_channel(
		bus,TEST_BUS_PATH,"selftest","auth.0"
	)<0)failed|=4194304;
	errno=0;
	if(notification_client_remove_channel(
		bus,TEST_BUS_PATH,"selftest","auth.0"
	)==0||errno!=ENOENT)failed|=4194304;
	strlcpy(channel.category,"auth",sizeof(channel.category));
	channel.bypass_dnd=true;
	errno=0;
	if(notification_client_set_channel(bus,TEST_BUS_PATH,&channel)==0||errno!=EACCES)failed|=8;
	channel.bypass_dnd=false,channel.importance=NOTIFICATION_IMPORTANCE_HIGH;
	errno=0;
	if(notification_client_set_channel(bus,TEST_BUS_PATH,&channel)==0||errno!=EACCES)failed|=16;
	channel.importance=NOTIFICATION_IMPORTANCE_NORMAL;
	strlcpy(channel.category,"auth.locked",sizeof(channel.category));
	errno=0;
	if(notification_client_set_channel(bus,TEST_BUS_PATH,&channel)==0||errno!=EACCES)
		failed|=8388608;
	errno=0;
	if(notification_client_remove_channel(
		bus,TEST_BUS_PATH,"selftest","auth.locked"
	)==0||errno!=EACCES)failed|=8388608;
	strlcpy(channel.category,"auth",sizeof(channel.category));
	if(notification_client_read_policy(bus,TEST_BUS_PATH,&policy)<0||
		!(known=notification_policy_find_channel(&policy,"selftest","auth"))||
		known->bypass_dnd||known->importance!=NOTIFICATION_IMPORTANCE_NORMAL)failed|=32;
	message=test_message("Forged submit");
	strlcpy(message.app,"other",sizeof(message.app));
	strlcpy(message.category,"auth.forged",sizeof(message.category));
	if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&before)<0||before!=0)failed|=262144;
	else for(index=0;index<before;index++)
		if(items[index].id==test_auth_foreign_id||
			!strcmp(items[index].title,"Foreign notification"))failed|=262144;
	errno=0;
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,&id)==0||errno!=EACCES)failed|=128;
	if(notification_client_read_policy(bus,TEST_BUS_PATH,&policy)<0||
		notification_policy_find_channel(&policy,"other","auth.forged"))failed|=256;
	if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&after)<0||after!=before)failed|=512;
	message=test_message("Own submit");
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,&id)<0||!id)failed|=1024;
	else{
		uint32_t replaced=0;
		message=test_message("Own replacement"),message.replace_id=id;
		if(notification_client_submit(bus,TEST_BUS_PATH,&message,&replaced)<0||
			replaced!=id)failed|=16384;
		else if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&after)<0)failed|=32768;
		else{
			size_t index;
			for(index=0;index<after;index++)if(items[index].id==id)break;
			if(index==after||strcmp(items[index].title,"Own replacement"))failed|=32768;
		}
		if(notification_client_dismiss(bus,TEST_BUS_PATH,49,id)<0)failed|=2048;
	}
	message=test_message("Forged replacement");
	message.replace_id=test_auth_foreign_id;
	errno=0;
	if(test_auth_foreign_id&&(notification_client_submit(
		bus,TEST_BUS_PATH,&message,&id
	)==0||errno!=EACCES))failed|=65536;
	errno=0;
	if(test_auth_foreign_id&&(notification_client_dismiss(
		bus,TEST_BUS_PATH,49,test_auth_foreign_id
	)==0||errno!=EACCES))failed|=4096;
	errno=0;
	if(test_auth_foreign_id&&(notification_client_activate(
		bus,TEST_BUS_PATH,49,test_auth_foreign_id,0
	)==0||errno!=EACCES))failed|=8192;
	message=test_message("Critical downgrade");
	message.urgency=NOTIFICATION_URGENCY_CRITICAL;
	strlcpy(message.category,"auth.critical",sizeof(message.category));
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,&id)<0||!id)failed|=1048576;
	else{
		if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&after)<0)failed|=1048576;
		else{
			for(index=0;index<after;index++)if(items[index].id==id)break;
			if(index==after||items[index].urgency!=NOTIFICATION_URGENCY_NORMAL||
				items[index].importance!=NOTIFICATION_IMPORTANCE_NORMAL||
				items[index].heads_up)failed|=1048576;
		}
		if(notification_client_read_policy(bus,TEST_BUS_PATH,&policy)<0||
			notification_policy_find_channel(&policy,"selftest","auth.critical"))
			failed|=1048576;
		if(notification_client_dismiss(bus,TEST_BUS_PATH,49,id)<0)failed|=1048576;
	}
	for(index=0;index<TEST_WAITER_PER_APP;index++){
		message=test_message("Bounded waiter");
		message.flags|=NOTIFICATION_FLAG_WAIT;
		message.timeout_ms=60000;
		if(notification_client_submit(bus,TEST_BUS_PATH,&message,&waits[index])<0)
			failed|=2097152;
	}
	message=test_message("Bounded waiter over");
	message.flags|=NOTIFICATION_FLAG_WAIT,message.timeout_ms=60000;
	errno=0;
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,&id)==0||errno!=ENOSPC)
		failed|=2097152;
	for(index=0;index<TEST_WAITER_PER_APP;index++)
		if(waits[index]&&notification_client_dismiss(
			bus,TEST_BUS_PATH,49,waits[index]
		)<0)failed|=2097152;
	(void)ipcbus_destroy(bus);
	if(failed)printf("notification auth child: failed checks %#x\n",failed);
	return failed?1:0;
}

/* LOW stays out of the popup stack; only the app's own urgency may lower it. */
static int test_urgency_child(void){
	static notification_message message;
	static notification_policy policy;
	static notification_summary items[4];
	const notification_channel*channel;
	size_t count=0,index;
	bool low=false,normal=false,critical=false;
	int bus,failed=0;
	if(geteuid()!=0)return 0;
	if(setgid(1234)<0||setuid(1234)<0)return 1;
	if((bus=ipcbus_create())<0)return 2;
	message=test_message("Low urgency");
	message.urgency=NOTIFICATION_URGENCY_LOW;
	strlcpy(message.category,"urgency.low",sizeof(message.category));
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,NULL)<0)failed|=1;
	message=test_message("Normal urgency");
	message.urgency=NOTIFICATION_URGENCY_NORMAL;
	strlcpy(message.category,"urgency.normal",sizeof(message.category));
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,NULL)<0)failed|=2;
	message=test_message("Critical urgency");
	message.urgency=NOTIFICATION_URGENCY_CRITICAL;
	strlcpy(message.category,"urgency.critical",sizeof(message.category));
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,NULL)<0)failed|=4;
	if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&count)<0)failed|=8;
	else{
		for(index=0;index<count;index++){
			if(!strcmp(items[index].title,"Low urgency")){
				low=true;
				if(items[index].importance!=NOTIFICATION_IMPORTANCE_LOW||
					items[index].heads_up)failed|=16;
			}else if(!strcmp(items[index].title,"Normal urgency")){
				normal=true;
				if(items[index].importance!=NOTIFICATION_IMPORTANCE_NORMAL||
					items[index].heads_up)failed|=32;
			}else if(!strcmp(items[index].title,"Critical urgency")){
				critical=true;
				if(items[index].urgency!=NOTIFICATION_URGENCY_NORMAL||
					items[index].importance!=NOTIFICATION_IMPORTANCE_NORMAL||
					items[index].heads_up)failed|=64;
			}
		}
		if(!low||!normal||!critical)failed|=8;
	}
	if(notification_client_read_policy(bus,TEST_BUS_PATH,&policy)<0)failed|=128;
	else{
		channel=notification_policy_find_channel(&policy,"selftest","urgency.low");
		if(channel)failed|=128;
		channel=notification_policy_find_channel(&policy,"selftest","urgency.normal");
		if(channel)failed|=256;
		channel=notification_policy_find_channel(&policy,"selftest","urgency.critical");
		if(channel)failed|=512;
	}
	(void)ipcbus_destroy(bus);
	if(failed)printf("notification urgency child: failed checks %#x\n",failed);
	return failed?1:0;
}

static void test_urgency_model(void){
	bool low=false,normal=false,critical=false;
	for(size_t index=0;index<test_daemon.model.count;index++){
		notification_item*item=&test_daemon.model.items[index];
		if(!strcmp(item->message.title,"Low urgency")){
			low=true;
			check(item->importance==NOTIFICATION_IMPORTANCE_LOW&&
				!item->heads_up&&!item->popup,
				"low urgency stays in List without a card");
		}else if(!strcmp(item->message.title,"Normal urgency")){
			normal=true;
			check(item->importance==NOTIFICATION_IMPORTANCE_NORMAL&&
				!item->heads_up&&item->popup,
				"normal urgency still presents its card");
		}else if(!strcmp(item->message.title,"Critical urgency")){
			critical=true;
			check(item->message.urgency==NOTIFICATION_URGENCY_NORMAL&&
				item->importance==NOTIFICATION_IMPORTANCE_NORMAL&&
				!item->heads_up,
				"critical does not raise its channel or heads-up by itself");
		}
	}
	check(low&&normal&&critical,"the urgency checks find their notifications");
}

/* Root may replace a notification another app submitted. */
static int test_root_replace_child(void){
	static notification_message message;
	static notification_summary items[4];
	uint32_t id=0;
	size_t count=0,index;
	int bus=ipcbus_create(),failed=0;
	if(bus<0)return 1;
	if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&count)<0)failed|=8;
	else{
		for(index=0;index<count;index++)if(items[index].id==test_auth_foreign_id)break;
		if(index==count)failed|=8;
	}
	message=test_message("Root replacement");
	message.replace_id=test_auth_foreign_id;
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,&id)<0||
		id!=test_auth_foreign_id)failed|=1;
	if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&count)<0)failed|=2;
	else{
		for(index=0;index<count;index++)if(items[index].id==test_auth_foreign_id)break;
		if(index==count||strcmp(items[index].app,"selftest")||
			strcmp(items[index].title,"Root replacement"))failed|=4;
	}
	message=test_message("Root critical");
	message.urgency=NOTIFICATION_URGENCY_CRITICAL;
	strlcpy(message.category,"root.critical",sizeof(message.category));
	if(notification_client_submit(bus,TEST_BUS_PATH,&message,&id)<0||!id)failed|=16;
	else if(notification_client_list(bus,TEST_BUS_PATH,49,items,4,&count)<0)failed|=32;
	else{
		for(index=0;index<count;index++)if(items[index].id==id)break;
		if(index==count||items[index].urgency!=NOTIFICATION_URGENCY_CRITICAL||
			items[index].importance!=NOTIFICATION_IMPORTANCE_NORMAL||
			!items[index].heads_up)failed|=32;
	}
	(void)ipcbus_destroy(bus);
	if(failed)printf("notification root replace child: failed checks %#x\n",failed);
	return failed;
}

static void test_waiter_limits(void){
	static notification_daemon daemon;
	memset(&daemon,0,sizeof(daemon));
	for(size_t index=0;index<TEST_WAITER_TOTAL;index++)
		check(notification_waiter_add(&daemon)!=NULL,
			"the waiter list accepts waiters within its total limit");
	errno=0;
	check(notification_waiter_add(&daemon)==NULL&&errno==ENOSPC,
		"the waiter list refuses one past its total limit");
	free(daemon.waiters);
}

/* The client calls, from a process of their own: they wait for answers the daemon here gives. */
static int test_client_child(void){
	static notification_summary items[4];
	static notification_message message;
	static notification_policy policy;
	notification_channel channel;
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
	if(notification_client_read_policy(bus,TEST_BUS_PATH,&policy)<0||policy.dnd)failed|=32;
	notification_channel_init(&channel);
	strlcpy(channel.app,"selftest",sizeof(channel.app));
	strlcpy(channel.category,"child.channel",sizeof(channel.category));
	channel.importance=NOTIFICATION_IMPORTANCE_HIGH,channel.bypass_dnd=true;
	if(notification_client_set_channel(bus,TEST_BUS_PATH,&channel)<0||
		notification_client_set_dnd(bus,TEST_BUS_PATH,true,false)<0||
		notification_client_read_policy(bus,TEST_BUS_PATH,&policy)<0||
		!policy.dnd||policy.dnd_allow_critical||
		notification_policy_find_channel(&policy,"selftest","child.channel")==NULL)
		failed|=64;
	if(failed)printf("notification client child: failed checks %#x (%s)\n",failed,strerror(errno));
	return failed;
}

static void test_client_process(void){
	notification_message foreign;
	const notification_channel*root;
	notification_channel root_channel;
	bool finished=false;
	int status=0;
	pid_t child,auth_child,replace_child,urgency_child;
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
	test_daemon.model.policy.dnd=false;
	test_daemon.model.policy.dnd_allow_critical=true;
	finished=false,status=0;
	fflush(stdout);
	if((urgency_child=fork())==0)_exit(test_urgency_child());
	check(urgency_child>0,"the unprivileged urgency client starts");
	test_wait_while(urgency_child>0&&!finished){
		(void)notification_daemon_step(&test_daemon,5);
		finished=waitpid(urgency_child,&status,WNOHANG)==urgency_child;
	}
	if(urgency_child>0&&!finished){
		(void)kill(urgency_child,SIGKILL);
		(void)waitpid(urgency_child,&status,0);
	}
	check(finished&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"low, normal and critical follow the sender's downward urgency");
	test_urgency_model();
	for(size_t index=0;index<test_daemon.model.count;){
		notification_item*item=&test_daemon.model.items[index];
		if(!strcmp(item->message.title,"Low urgency")||
			!strcmp(item->message.title,"Normal urgency")||
			!strcmp(item->message.title,"Critical urgency")){
			(void)notification_model_dismiss(&test_daemon.model,item->id);
			continue;
		}
		index++;
	}
	foreign=test_message("Foreign notification");
	strlcpy(foreign.app,"other",sizeof(foreign.app));
	strlcpy(foreign.category,"auth.foreign",sizeof(foreign.category));
	foreign.action_count=1;
	strlcpy(foreign.actions[0].name,"open",sizeof(foreign.actions[0].name));
	strlcpy(foreign.actions[0].label,"Open",sizeof(foreign.actions[0].label));
	test_daemon.model.policy.dnd=true;
	test_daemon.model.policy.dnd_allow_critical=true;
	check(notification_model_submit(
		&test_daemon.model,&foreign,test_daemon_now,&test_auth_foreign_id
	)==0,"another app's notification exists for the ownership checks");
	{
		notification_channel locked;
		const notification_channel*known;
		notification_channel_init(&locked);
		strlcpy(locked.app,"selftest",sizeof(locked.app));
		strlcpy(locked.category,"auth.locked",sizeof(locked.category));
		locked.importance=NOTIFICATION_IMPORTANCE_LOW;
		check(notification_daemon_set_channel(&test_daemon,0,&locked)==0&&
			(known=notification_policy_find_channel(
				&test_daemon.model.policy,"selftest","auth.locked"))&&
			known->privileged&&known->importance==NOTIFICATION_IMPORTANCE_LOW,
			"root can mute an app channel before its ownership checks");
	}
	finished=false,status=0;
	fflush(stdout);
	if((auth_child=fork())==0)_exit(test_auth_child());
	check(auth_child>0,"the unprivileged policy client starts");
	test_wait_while(auth_child>0&&!finished){
		(void)notification_daemon_step(&test_daemon,5);
		finished=waitpid(auth_child,&status,WNOHANG)==auth_child;
	}
	if(auth_child>0&&!finished){
		(void)kill(auth_child,SIGKILL);
		(void)waitpid(auth_child,&status,0);
	}
	check(finished&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"an app can only touch its own channels and notifications");
	{
		notification_channel other_channel;
		notification_channel_init(&other_channel);
		strlcpy(other_channel.app,"other",sizeof(other_channel.app));
		strlcpy(other_channel.category,"after-cap",sizeof(other_channel.category));
		check(notification_daemon_set_channel(&test_daemon,0,&other_channel)==0,
			"one app's channel quota leaves policy capacity for another app");
	}
	{
		bool found=false;
		for(size_t index=0;index<test_daemon.model.count;index++){
			const notification_item*item=&test_daemon.model.items[index];
			if(item->id!=test_auth_foreign_id)continue;
			found=true;
			check(!strcmp(item->message.app,"other")&&
				!strcmp(item->message.title,"Foreign notification"),
				"an unprivileged app cannot replace another app's notification");
		}
		check(found,"the other app's notification is still there");
	}
	finished=false,status=0;
	fflush(stdout);
	if((replace_child=fork())==0)_exit(test_root_replace_child());
	check(replace_child>0,"the root replacement client starts");
	test_wait_while(replace_child>0&&!finished){
		(void)notification_daemon_step(&test_daemon,5);
		finished=waitpid(replace_child,&status,WNOHANG)==replace_child;
	}
	if(replace_child>0&&!finished){
		(void)kill(replace_child,SIGKILL);
		(void)waitpid(replace_child,&status,0);
	}
	check(finished&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"root can replace another app's notification");
	notification_channel_init(&root_channel);
	strlcpy(root_channel.app,"selftest",sizeof(root_channel.app));
	strlcpy(root_channel.category,"root.bypass",sizeof(root_channel.category));
	root_channel.importance=NOTIFICATION_IMPORTANCE_HIGH,root_channel.bypass_dnd=true;
	check(notification_daemon_set_channel(&test_daemon,0,&root_channel)==0&&
		(root=notification_policy_find_channel(
			&test_daemon.model.policy,"selftest","root.bypass"
		))&&root->bypass_dnd&&root->importance==NOTIFICATION_IMPORTANCE_HIGH,
		"root can grant a channel the DND bypass");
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

/* Any application can name an output that is not there, and an output can go. */
static void test_window_missing_output(void){
	notification_message missing=test_message("Missing output"),shown=test_message("Shown");
	bool ok;
	memset(&test_daemon,0,sizeof(test_daemon)),test_window_reset();
	test_daemon.window_ops=&window_fake_ops,test_daemon.window_opaque=&test_window;
	missing.output=9999;
	missing.urgency=NOTIFICATION_URGENCY_LOW;
	ok=notification_model_init(&test_daemon.model,49)==0&&
		notification_model_submit(&test_daemon.model,&missing,0,NULL)==0&&
		notification_model_submit(&test_daemon.model,&shown,1,NULL)==0;
	check(ok&&!test_daemon.model.items[0].popup&&test_daemon.model.items[1].popup,
		"a low notification for a missing output is only listed");
	/* As SetChannel or the end of do not disturb would have it. */
	test_daemon.model.items[0].popup=true;
	test_window.fail_method="Open",test_window.fail_errno=ENOENT;
	check(notification_outputs_refresh(&test_daemon)==0&&!test_daemon.dirty,
		"a notification for a missing output does not stop the service");
	check(test_daemon.model.count==2&&!test_daemon.model.items[0].popup&&test_daemon.output_count==1&&
		test_daemon.outputs[0]->index==49&&test_daemon.outputs[0]->active,
		"it stays listed and the other output shows its own");
	test_window.fail_method="Present",test_window.fail_errno=EIO;
	test_daemon.dirty=true;
	check(notification_outputs_refresh(&test_daemon)==0&&test_daemon.model.count==2&&!test_daemon.output_count,
		"an output that cannot be drawn on is given up and its notification stays listed");
	notification_outputs_destroy(&test_daemon);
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
	test_channels();
	test_waiter_limits();
	test_policy_store();
	test_policy_channel_capacity();
	test_daemon_bus();
	test_client_process();
	test_output_registry();
	test_window_stack();
	test_window_density();
	test_window_two_densities();
	test_window_missing_output();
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
