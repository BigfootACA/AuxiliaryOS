/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../assistive.h"
#include"../../gui/tests/window-fake.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

typedef struct assistive_mock assistive_mock;
typedef struct assistive_mock_action assistive_mock_action;

/* An accessibility action as the output received it. */
struct assistive_mock_action{
	uint32_t id;
	uint32_t action;
	uint64_t generation;
	uint64_t node_id;
	int64_t value;
	uint64_t cookie;
};

struct assistive_mock{
	window_fake output;
	bool owner;
	uint64_t scene_generation;
	uint64_t snapshot_generation;
	uint32_t window_id;
	bool advance_scene_on_window;
	bool drop_window_event;
	unsigned churn_scene_reads;
	struct window_accessibility_node nodes[2];
	char*text;
	size_t text_length;
	assistive_mock_action last_action;
	struct window_event event;
};

static assistive_mock mock;
static unsigned failures;
static char*announcements[16];
static unsigned announcement_count;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void mock_announce(void*opaque,const char*line){
	char*copy;
	(void)opaque;
	if(announcement_count>=16)return;
	copy=strdup(line);
	check(copy!=NULL,"mock announcement storage allocates");
	if(!copy)return;
	announcements[announcement_count]=copy;
	announcement_count++;
}

static void mock_announcements_clear(void){
	for(unsigned index=0;index<announcement_count;index++){
		free(announcements[index]);
		announcements[index]=NULL;
	}
	announcement_count=0;
}

static const char*mock_announcement_find(const char*needle){
	for(unsigned index=0;index<announcement_count;index++)
		if(strstr(announcements[index],needle))return announcements[index];
	return NULL;
}

static bool mock_text_set(const void*text,size_t length){
	char*copy=malloc(length?:1U);
	check(copy!=NULL,"mock semantic text allocates");
	if(!copy)return false;
	if(length)memcpy(copy,text,length);
	free(mock.text);
	mock.text=copy,mock.text_length=length;
	return true;
}

static void mock_put(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static int mock_owner_answer(assistive_mock*state,gui_window_answer*answer){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	ipcbus_write_key(writer,"claimed");
	ipcbus_write_bool(writer,state->owner);
	mock_put(writer,"generation",(int64_t)state->scene_generation);
	mock_put(writer,"windows",1);
	return gui_window_answer_finish(answer);
}

/* What the output answers its accessibility owner, with one window of one node. */
static int mock_read_answer(assistive_mock*state,ipcbus_view args,gui_window_answer*answer){
	struct window_accessibility_node*nodes=NULL;
	ipcbus_shm_ref node_ref,text_ref;
	ipcbus_writer*writer;
	char*text=NULL;
	int64_t window_generation=0,generation=0;
	int error=0;
	if(state->churn_scene_reads)state->scene_generation++,state->churn_scene_reads--;
	(void)window_fake_arg_int(args,"windowGeneration",&window_generation);
	(void)window_fake_arg_int(args,"generation",&generation);
	if(!window_fake_arg_shm(args,"nodes",&node_ref,(void**)&nodes))node_ref.size=0,nodes=NULL;
	if(!window_fake_arg_shm(args,"text",&text_ref,(void**)&text))text_ref.size=0,text=NULL;
	if((uint64_t)window_generation!=state->scene_generation||
		(uint64_t)generation!=state->snapshot_generation)error=EAGAIN;
	else if(node_ref.size<sizeof(*nodes)||text_ref.size<state->text_length)error=ENOSPC;
	else{
		nodes[0]=state->nodes[0];
		memcpy(text,state->text,state->text_length);
	}
	if(nodes)(void)ipcbus_shm_unmap(&node_ref,nodes);
	if(text)(void)ipcbus_shm_unmap(&text_ref,text);
	writer=gui_window_answer_begin(answer);
	mock_put(writer,"id",state->window_id);
	mock_put(writer,"windowGeneration",(int64_t)state->scene_generation);
	mock_put(writer,"generation",(int64_t)state->snapshot_generation);
	mock_put(writer,"nodeCount",1);
	mock_put(writer,"textLength",(int64_t)state->text_length);
	if(gui_window_answer_finish(answer)<0)return -1;
	if(error){errno=error;return -1;}
	return 0;
}

static int mock_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	assistive_mock*state=fake->hook_opaque;
	int64_t value;
	if(!strcmp(method,"AccessibilityClaim")){
		state->owner=true;
		return mock_owner_answer(state,answer);
	}
	if(!strcmp(method,"AccessibilityRelease")){state->owner=false;return 0;}
	if(!strcmp(method,"AccessibilityStatus"))return mock_owner_answer(state,answer);
	if(!strcmp(method,"AccessibilityWindow")){
		int64_t generation;
		if(state->drop_window_event){
			state->drop_window_event=false;
			errno=ENOENT;
			return -1;
		}
		if(window_fake_arg_int(args,"generation",&generation)&&
			(uint64_t)generation!=state->scene_generation){
			errno=EAGAIN;
			return -1;
		}
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		mock_put(writer,"index",0);
		mock_put(writer,"id",state->window_id);
		mock_put(writer,"pid",42);
		mock_put(writer,"generation",(int64_t)state->scene_generation);
		mock_put(writer,"snapshotGeneration",(int64_t)state->snapshot_generation);
		mock_put(writer,"nodes",1);
		mock_put(writer,"textLength",(int64_t)state->text_length);
		if(gui_window_answer_finish(answer)<0)return -1;
		if(state->advance_scene_on_window){
			state->scene_generation++;
			state->advance_scene_on_window=false;
		}
		return 0;
	}
	if(!strcmp(method,"AccessibilityRead"))return mock_read_answer(state,args,answer);
	if(!strcmp(method,"AccessibilityAction")){
		state->last_action=(assistive_mock_action){0};
		if(window_fake_arg_int(args,"id",&value))state->last_action.id=(uint32_t)value;
		if(window_fake_arg_int(args,"action",&value))state->last_action.action=(uint32_t)value;
		if(window_fake_arg_int(args,"generation",&value))state->last_action.generation=(uint64_t)value;
		if(window_fake_arg_int(args,"node",&value))state->last_action.node_id=(uint64_t)value;
		if(window_fake_arg_int(args,"value",&value))state->last_action.value=value;
		if(window_fake_arg_int(args,"cookie",&value))state->last_action.cookie=(uint64_t)value;
		return 0;
	}
	return WINDOW_FAKE_UNHANDLED;
}

/* The event the output sends its accessibility owner. */
static void mock_send_event(void){
	window_fake_events(&mock.output,&mock.event,1);
}

static void mock_reset(void){
	free(mock.text);
	mock_announcements_clear();
	window_fake_fini(&mock.output);
	memset(&mock,0,sizeof(mock));
	window_fake_init(&mock.output,800,600);
	mock.output.caps.features=WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_ACCESSIBILITY;
	mock.output.hook=mock_hook;
	mock.output.hook_opaque=&mock;
	mock.scene_generation=5;
	mock.snapshot_generation=9;
	mock.window_id=17;
	mock.nodes[0]=(struct window_accessibility_node){
		.id=7,
		.role=WINDOW_ACCESSIBILITY_ROLE_BUTTON,
		.state=WINDOW_ACCESSIBILITY_STATE_FOCUSED,
		.actions=WINDOW_ACCESSIBILITY_ACTION_BIT(WINDOW_ACCESSIBILITY_ACTION_ACTIVATE),
		.width=80,
		.height=32,
		.name_offset=0,
		.name_length=6,
	};
	(void)mock_text_set("Launch",6);
}

static void test_complete_semantic_text(assistive_consumer*consumer){
	const size_t name_length=512,value_length=768;
	const size_t separator_length=sizeof("\" value \"")-1U;
	const char*line,*name,*value;
	size_t expected_length;
	bool complete;
	char*text=malloc(name_length+value_length);
	check(text!=NULL,"long semantic text allocates");
	if(!text)return;
	memset(text,'N',name_length),memset(text+name_length,'V',value_length);
	free(mock.text),mock.text=text,mock.text_length=name_length+value_length;
	mock.nodes[0].name_offset=0,mock.nodes[0].name_length=(uint32_t)name_length;
	mock.nodes[0].value_offset=(uint32_t)name_length;
	mock.nodes[0].value_length=(uint32_t)value_length;
	mock_announcements_clear();
	check(assistive_consumer_dump(consumer)==0&&
		mock_announcement_find("button focused")!=NULL,
		"assistive dump announces a long semantic node");
	line=mock_announcement_find("button focused");
	name=line?strchr(line,'\"'):NULL;
	expected_length=1U+name_length+separator_length+value_length+1U;
	complete=name&&strlen(name)==expected_length;
	if(complete){
		value=name+1U+name_length+separator_length;
		complete=!memcmp(name+1,text,name_length)&&
			name[1U+name_length]=='\"'&&
			!memcmp(value,text+name_length,value_length)&&
			value[value_length]=='\"'&&!value[value_length+1U];
	}
	check(complete&&consumer->announcement_capacity>384U,
		"assistive announcement preserves the complete long name and value");
	mock.nodes[0].name_offset=(uint32_t)mock.text_length+1U;
	mock_announcements_clear(),errno=0;
	check(assistive_consumer_dump(consumer)<0&&errno==EPROTO&&
		mock_announcement_find("button focused")==NULL,
		"assistive consumer rejects malformed semantic text slices without a placeholder");
}

static void test_claim_dump_activate(void){
	assistive_consumer consumer;
	gui_accessibility_action action;
	int64_t value;

	mock_reset();
	assistive_consumer_init(&consumer);
	check(gui_window_client_set_ops(&consumer.client,&window_fake_ops,&mock.output)==0,
		"assistive consumer accepts injectable window ops");
	check(assistive_consumer_set_announce(&consumer,mock_announce,NULL)==0,
		"assistive consumer installs an announcement sink");
	check(assistive_consumer_open(&consumer,0)==0&&mock.output.opens==1,
		"assistive consumer opens the window device without creating a window");
	check(assistive_consumer_claim(&consumer)==0&&consumer.claimed&&mock.owner,
		"assistive consumer claims the independent accessibility owner");
	check(assistive_consumer_dump(&consumer)==0&&
		mock_announcement_find("claimed")&&
		mock_announcement_find("window 17")&&
		mock_announcement_find("button focused \"Launch\""),
		"assistive dump enumerates windows and announces focused controls");
	mock.scene_generation=5;
	mock.advance_scene_on_window=true;
	mock_announcements_clear();
	check(assistive_consumer_dump(&consumer)==0&&announcement_count>=2,
		"assistive dump refreshes a stale window generation");
	check(assistive_consumer_activate(&consumer,17,5,9,7,99)==0&&
		mock.last_action.node_id==7&&
		mock.last_action.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE&&
		mock.last_action.cookie==99,
		"assistive activate forwards a directed accessibility action");
	for(action=GUI_ACCESSIBILITY_ACTION_FOCUS;
		action<GUI_ACCESSIBILITY_ACTION_COUNT;action++){
		value=action==GUI_ACCESSIBILITY_ACTION_SET_VALUE?-17:0;
		check(assistive_consumer_action(
			&consumer,17,5,9,7,action,value,100U+(uint64_t)action
		)==0&&mock.last_action.id==17&&
			mock.last_action.generation==9&&mock.last_action.node_id==7&&
			mock.last_action.action==(uint32_t)action&&
			mock.last_action.value==value&&
			mock.last_action.cookie==100U+(uint64_t)action,
			"assistive generic action forwards every accessibility operation");
	}
	check(assistive_consumer_action(
		&consumer,17,5,9,7,GUI_ACCESSIBILITY_ACTION_COUNT,0,0
	)<0&&errno==EINVAL,
		"assistive generic action rejects operations outside the ABI");
	test_complete_semantic_text(&consumer);
	if(mock_text_set("Launch",6)){
		mock.nodes[0].name_offset=0,mock.nodes[0].name_length=6;
		mock.nodes[0].value_offset=0,mock.nodes[0].value_length=0;
	}
	mock.event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_CHANGED,
		.window_id=17,
		.accessibility={
			.generation=5,
			.snapshot_generation=9,
			.node_id=7,
			.change=WINDOW_ACCESSIBILITY_CHANGE_UPDATED,
			.node_count=1,
			.text_length=6,
		},
	};
	mock.scene_generation=6;
	mock_send_event();
	mock_announcements_clear();
	check(assistive_consumer_poll(&consumer,0)==0&&announcement_count==1&&
		strstr(announcements[0],"Launch"),
		"assistive poll refreshes a stale window generation");
	mock.event.accessibility.snapshot_generation=8;
	mock_announcements_clear();
	consumer.spoken_window=consumer.spoken_node=consumer.spoken_hash=0;
	mock_send_event();
	check(assistive_consumer_poll(&consumer,0)==0&&announcement_count==1&&
		strstr(announcements[0],"Launch"),
		"assistive resynchronizes a superseded accessibility snapshot");
	mock.event.accessibility.snapshot_generation=9;
	mock.scene_generation=5;
	mock.drop_window_event=true;
	mock_announcements_clear();
	mock_send_event();
	check(assistive_consumer_poll(&consumer,0)==0&&!announcement_count,
		"assistive drops an event for a destroyed window");
	mock.drop_window_event=true;
	mock_announcements_clear();
	check(assistive_consumer_dump(&consumer)==0&&!announcement_count,
		"assistive drops a destroyed window during a snapshot dump");
	mock.scene_generation=5;
	mock.churn_scene_reads=(ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT+1U)*
		(ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT+1U)+1U;
	mock_announcements_clear(),errno=0;
	check(assistive_consumer_dump(&consumer)<0&&errno==EAGAIN&&
		mock.churn_scene_reads,"assistive bounds repeated generation churn");
	/* Another window can keep the shared accessibility generation moving. */
	mock.churn_scene_reads=(ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT+1U)*
		(ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT+1U)+1U;
	mock.scene_generation=5;
	mock.event.accessibility.node_id=7;
	mock_announcements_clear();
	consumer.spoken_window=consumer.spoken_node=consumer.spoken_hash=0;
	mock_send_event();
	check(assistive_consumer_poll(&consumer,0)<0&&errno==EAGAIN&&
		consumer.pending_event_valid,
		"assistive retains an event after bounded retry");
	mock_send_event();
	for(unsigned retry=0;retry<ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT+1U&&
		consumer.pending_event_valid;retry++)
		check(assistive_consumer_poll(&consumer,0)<0&&errno==EAGAIN,
			"assistive bounds a stale event while another window publishes");
	check(!consumer.pending_event_valid&&mock.churn_scene_reads,
		"assistive drops a stalled event and leaves the queue available");
	mock.churn_scene_reads=0;
	check(assistive_consumer_poll(&consumer,0)==0&&announcement_count==1&&
		strstr(announcements[0],"Launch"),
		"assistive drains the next event after dropping a stalled event");
	mock.event.accessibility.snapshot_generation=9;
	mock.scene_generation=5;
	mock.churn_scene_reads=0;
	consumer.spoken_window=consumer.spoken_node=consumer.spoken_hash=0;
	mock_announcements_clear();
	mock_send_event();
	mock_send_event();
	check(assistive_consumer_poll(&consumer,0)==0&&
		assistive_consumer_poll(&consumer,0)==0&&announcement_count==1,
		"assistive suppresses duplicate focus announcements");
	mock.event.accessibility.node_id=0;
	mock_send_event();
	mock_announcements_clear();
	check(assistive_consumer_poll(&consumer,0)==0&&!announcement_count,
		"an update elsewhere in the window does not repeat the focused control");
	if(mock_text_set("Launch now",10))mock.nodes[0].name_length=10;
	mock.event.accessibility.text_length=10;
	mock_send_event();
	mock_announcements_clear();
	check(assistive_consumer_poll(&consumer,0)==0&&announcement_count==1&&
		strstr(announcements[0],"Launch now"),
		"the focused control is spoken again once what it says changes");
	mock.nodes[0].state=0;
	mock.event.accessibility.node_id=0;
	mock_send_event();
	mock_announcements_clear();
	check(assistive_consumer_poll(&consumer,0)==0&&!announcement_count,
		"background semantic tree refreshes remain silent without a focused control");
	mock.event.accessibility.change=WINDOW_ACCESSIBILITY_CHANGE_REMOVED;
	mock_send_event();
	mock_announcements_clear();
	check(assistive_consumer_poll(&consumer,0)==0&&announcement_count==1&&
		strstr(announcements[0],"removed"),
		"assistive poll preserves accessibility window removal announcements");
	check(assistive_consumer_close(&consumer)==0&&!mock.owner&&mock.output.closes==1&&
		!consumer.announcement&&!consumer.announcement_capacity,
		"assistive close releases the owner claim and device");
	free(mock.text),mock.text=NULL;
	mock_announcements_clear();
	window_fake_fini(&mock.output);
}

int main(void){
	test_claim_dump_activate();
	if(failures){
		printf("%u assistive selftest failure(s)\n",failures);
		return 1;
	}
	puts("assistive selftest passed");
	return 0;
}
