/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../assistive.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>

typedef struct assistive_mock assistive_mock;

struct assistive_mock{
	unsigned open_count;
	unsigned close_count;
	bool owner;
	uint64_t scene_generation;
	uint64_t snapshot_generation;
	uint32_t window_id;
	struct window_accessibility_node nodes[2];
	char*text;
	size_t text_length;
	struct window_ioctl_accessibility_action last_action;
	struct window_event event;
	bool has_event;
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

static bool mock_text_set(const void*text,size_t length){
	char*copy=malloc(length?:1U);
	check(copy!=NULL,"mock semantic text allocates");
	if(!copy)return false;
	if(length)memcpy(copy,text,length);
	free(mock.text);
	mock.text=copy,mock.text_length=length;
	return true;
}

static int mock_open(void*opaque,const char*path,int flags){
	assistive_mock*state=opaque;
	(void)path;
	(void)flags;
	state->open_count++;
	return 11;
}

static int mock_close(void*opaque,int fd){
	assistive_mock*state=opaque;
	if(fd!=11){errno=EBADF;return -1;}
	state->close_count++;
	return 0;
}

static void*mock_map(void*opaque,int fd,size_t length){
	(void)opaque;
	(void)fd;
	(void)length;
	errno=ENOSYS;
	return NULL;
}

static int mock_unmap(void*opaque,void*address,size_t length){
	(void)opaque;
	(void)address;
	(void)length;
	return 0;
}

static ssize_t mock_read(void*opaque,int fd,void*buffer,size_t length){
	assistive_mock*state=opaque;
	if(fd!=11){errno=EBADF;return -1;}
	if(!state->has_event){errno=EAGAIN;return -1;}
	if(length<sizeof(struct window_event)){errno=EINVAL;return -1;}
	memcpy(buffer,&state->event,sizeof(state->event));
	state->has_event=false;
	return (ssize_t)sizeof(state->event);
}

static int mock_wait(void*opaque,int fd,int timeout_ms){
	assistive_mock*state=opaque;
	(void)timeout_ms;
	if(fd!=11){errno=EBADF;return -1;}
	if(state->has_event)return 1;
	errno=EAGAIN;
	return 0;
}

static int mock_ioctl(void*opaque,int fd,unsigned long action,void*value){
	assistive_mock*state=opaque;
	if(fd!=11){errno=EBADF;return -1;}
	switch(action){
	case WINDOW_IOC_GET_CAPS:
		*(struct window_ioctl_caps*)value=(struct window_ioctl_caps){
			.version=WINDOW_ABI_VERSION,
			.features=WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_ACCESSIBILITY,
			.output_index=0,
			.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888),
			.width=800,
			.height=600,
			.preferred_format=WINDOW_FORMAT_ARGB8888,
		};
		return 0;
	case WINDOW_IOC_ACCESSIBILITY_CLAIM:{
		struct window_ioctl_accessibility_owner*owner=value;
		state->owner=true;
		*owner=(struct window_ioctl_accessibility_owner){
			.version=WINDOW_ABI_VERSION,
			.flags=WINDOW_ACCESSIBILITY_OWNER_CLAIMED,
			.generation=state->scene_generation,
			.window_count=1,
		};
		return 0;
	}
	case WINDOW_IOC_ACCESSIBILITY_RELEASE:
		state->owner=false;
		return 0;
	case WINDOW_IOC_ACCESSIBILITY_STATUS:
		*(struct window_ioctl_accessibility_owner*)value=(
			struct window_ioctl_accessibility_owner
		){
			.version=WINDOW_ABI_VERSION,
			.flags=state->owner?WINDOW_ACCESSIBILITY_OWNER_CLAIMED:0,
			.generation=state->scene_generation,
			.window_count=1,
		};
		return 0;
	case WINDOW_IOC_ACCESSIBILITY_WINDOW:{
		struct window_ioctl_accessibility_window*window=value;
		*window=(struct window_ioctl_accessibility_window){
			.version=WINDOW_ABI_VERSION,
			.flags=window->flags,
			.index=0,
			.id=state->window_id,
			.owner_pid=42,
			.generation=state->scene_generation,
			.snapshot_generation=state->snapshot_generation,
			.node_count=1,
			.text_length=state->text_length,
		};
		return 0;
	}
	case WINDOW_IOC_ACCESSIBILITY_READ:{
		struct window_ioctl_accessibility_read*read=value;
		struct window_accessibility_node*nodes=
			(struct window_accessibility_node*)(uintptr_t)read->nodes;
		char*text=(char*)(uintptr_t)read->text;
		if(read->generation!=state->snapshot_generation){
			read->generation=state->snapshot_generation;
			errno=EAGAIN;
			return -1;
		}
		if(read->node_capacity<1||read->text_capacity<state->text_length){
			errno=ENOSPC;
			return -1;
		}
		nodes[0]=state->nodes[0];
		memcpy(text,state->text,state->text_length);
		read->node_count=1;
		read->text_length=state->text_length;
		read->generation=state->snapshot_generation;
		return 0;
	}
	case WINDOW_IOC_ACCESSIBILITY_ACTION:
		state->last_action=*(struct window_ioctl_accessibility_action*)value;
		return 0;
	default:
		errno=ENOTTY;
		return -1;
	}
}

static const gui_window_client_ops mock_ops={
	.open=mock_open,
	.close=mock_close,
	.ioctl=mock_ioctl,
	.map=mock_map,
	.unmap=mock_unmap,
	.read=mock_read,
	.wait=mock_wait,
};

static void mock_reset(void){
	free(mock.text);
	mock_announcements_clear();
	memset(&mock,0,sizeof(mock));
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
	check(assistive_consumer_dump(consumer)==0&&announcement_count==2,
		"assistive dump announces a long semantic node");
	line=announcement_count==2?announcements[1]:NULL;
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
	check(assistive_consumer_dump(consumer)<0&&errno==EPROTO&&announcement_count==1,
		"assistive consumer rejects malformed semantic text slices without a placeholder");
}

static void test_claim_dump_activate(void){
	assistive_consumer consumer;
	gui_accessibility_action action;
	int64_t value;

	mock_reset();
	assistive_consumer_init(&consumer);
	check(gui_window_client_set_ops(&consumer.client,&mock_ops,&mock)==0,
		"assistive consumer accepts injectable window ops");
	check(assistive_consumer_set_announce(&consumer,mock_announce,NULL)==0,
		"assistive consumer installs an announcement sink");
	check(assistive_consumer_open(&consumer,0,true)==0&&mock.open_count==1,
		"assistive consumer opens the window device without creating a window");
	check(assistive_consumer_claim(&consumer)==0&&consumer.claimed&&mock.owner,
		"assistive consumer claims the independent accessibility owner");
	check(assistive_consumer_dump(&consumer)==0&&announcement_count>=3&&
		strstr(announcements[0],"claimed")&&
		strstr(announcements[1],"window 17")&&
		strstr(announcements[2],"button focused \"Launch\""),
		"assistive dump enumerates windows and announces focused controls");
	check(assistive_consumer_activate(&consumer,17,9,7,99)==0&&
		mock.last_action.node_id==7&&
		mock.last_action.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE&&
		mock.last_action.cookie==99,
		"assistive activate forwards a directed accessibility action");
	for(action=GUI_ACCESSIBILITY_ACTION_FOCUS;
		action<GUI_ACCESSIBILITY_ACTION_COUNT;action++){
		value=action==GUI_ACCESSIBILITY_ACTION_SET_VALUE?-17:0;
		check(assistive_consumer_action(
			&consumer,17,9,7,action,value,100U+(uint64_t)action
		)==0&&mock.last_action.id==17&&
			mock.last_action.generation==9&&mock.last_action.node_id==7&&
			mock.last_action.action==(uint32_t)action&&
			mock.last_action.value==value&&
			mock.last_action.cookie==100U+(uint64_t)action,
			"assistive generic action forwards every accessibility operation");
	}
	check(assistive_consumer_action(
		&consumer,17,9,7,GUI_ACCESSIBILITY_ACTION_COUNT,0,0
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
	mock.has_event=true;
	mock_announcements_clear();
	check(assistive_consumer_poll(&consumer,0)==0&&announcement_count==1&&
		strstr(announcements[0],"Launch"),
		"assistive poll announces the focused control without protocol metadata");
	mock.nodes[0].state=0;
	mock.event.accessibility.node_id=0;
	mock.has_event=true;
	mock_announcements_clear();
	check(assistive_consumer_poll(&consumer,0)==0&&!announcement_count,
		"background semantic tree refreshes remain silent without a focused control");
	mock.event.accessibility.change=WINDOW_ACCESSIBILITY_CHANGE_REMOVED;
	mock.has_event=true;
	mock_announcements_clear();
	check(assistive_consumer_poll(&consumer,0)==0&&announcement_count==1&&
		strstr(announcements[0],"removed"),
		"assistive poll preserves accessibility window removal announcements");
	check(assistive_consumer_close(&consumer)==0&&!mock.owner&&mock.close_count==1&&
		!consumer.announcement&&!consumer.announcement_capacity,
		"assistive close releases the owner claim and device");
	free(mock.text),mock.text=NULL;
	mock_announcements_clear();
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
