/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"assistive.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static const char*assistive_role_name(uint32_t role){
	static const char*const names[WINDOW_ACCESSIBILITY_ROLE_COUNT]={
		[WINDOW_ACCESSIBILITY_ROLE_APPLICATION]="application",
		[WINDOW_ACCESSIBILITY_ROLE_WINDOW]="window",
		[WINDOW_ACCESSIBILITY_ROLE_GROUP]="group",
		[WINDOW_ACCESSIBILITY_ROLE_LABEL]="label",
		[WINDOW_ACCESSIBILITY_ROLE_BUTTON]="button",
		[WINDOW_ACCESSIBILITY_ROLE_CHECKBOX]="checkbox",
		[WINDOW_ACCESSIBILITY_ROLE_SLIDER]="slider",
		[WINDOW_ACCESSIBILITY_ROLE_PROGRESS]="progress",
		[WINDOW_ACCESSIBILITY_ROLE_TEXT_FIELD]="text field",
		[WINDOW_ACCESSIBILITY_ROLE_LIST]="list",
		[WINDOW_ACCESSIBILITY_ROLE_LIST_ITEM]="list item",
		[WINDOW_ACCESSIBILITY_ROLE_MENU]="menu",
		[WINDOW_ACCESSIBILITY_ROLE_MENU_ITEM]="menu item",
		[WINDOW_ACCESSIBILITY_ROLE_DIALOG]="dialog",
		[WINDOW_ACCESSIBILITY_ROLE_TERMINAL]="terminal",
		[WINDOW_ACCESSIBILITY_ROLE_IMAGE]="image",
	};
	if(role>=WINDOW_ACCESSIBILITY_ROLE_COUNT||!names[role])return "unknown";
	return names[role];
}

static const char*assistive_change_name(uint32_t change){
	switch(change){
	case WINDOW_ACCESSIBILITY_CHANGE_ADDED:return "added";
	case WINDOW_ACCESSIBILITY_CHANGE_REMOVED:return "removed";
	case WINDOW_ACCESSIBILITY_CHANGE_UPDATED:return "updated";
	default:return "changed";
	}
}

static void assistive_say(assistive_consumer*consumer,const char*line){
	if(consumer->announce)consumer->announce(consumer->announce_opaque,line);
}

static int assistive_ensure_buffers(assistive_consumer*consumer){
	if(consumer->nodes&&consumer->text)return 0;
	if(!consumer->nodes){
		consumer->nodes=calloc(WINDOW_ACCESSIBILITY_NODE_MAX,
			sizeof(*consumer->nodes));
		if(!consumer->nodes)return -1;
		consumer->node_capacity=WINDOW_ACCESSIBILITY_NODE_MAX;
	}
	if(!consumer->text){
		consumer->text=malloc(WINDOW_ACCESSIBILITY_TEXT_MAX);
		if(!consumer->text){
			free(consumer->nodes);
			consumer->nodes=NULL;
			consumer->node_capacity=0;
			return -1;
		}
		consumer->text_capacity=WINDOW_ACCESSIBILITY_TEXT_MAX;
	}
	return 0;
}

static int assistive_copy_text(
	const char*text,size_t text_length,uint32_t offset,uint32_t length,
	char*out,size_t capacity
){
	if(!out||!capacity){errno=EINVAL;return -1;}
	out[0]='\0';
	if(!length)return 0;
	if((size_t)offset+(size_t)length>text_length||length>=capacity){
		errno=EPROTO;
		return -1;
	}
	memcpy(out,text+offset,length);
	out[length]='\0';
	return 0;
}

static void assistive_announce_node(
	assistive_consumer*consumer,uint32_t window_id,
	const struct window_accessibility_node*node,
	const char*text,size_t text_length
){
	char name[128],value[128],line[384];
	const char*focused;

	if(assistive_copy_text(
		text,text_length,node->name_offset,node->name_length,name,sizeof(name)
	)<0){
		snprintf(name,sizeof(name),"(name)");
	}
	if(assistive_copy_text(
		text,text_length,node->value_offset,node->value_length,value,sizeof(value)
	)<0)value[0]='\0';
	focused=(node->state&WINDOW_ACCESSIBILITY_STATE_FOCUSED)?" focused":"";
	if(value[0]){
		snprintf(
			line,sizeof(line),"window %u node %llu %s%s \"%s\" value \"%s\"",
			window_id,(unsigned long long)node->id,assistive_role_name(node->role),
			focused,name,value
		);
	}else{
		snprintf(
			line,sizeof(line),"window %u node %llu %s%s \"%s\"",
			window_id,(unsigned long long)node->id,assistive_role_name(node->role),
			focused,name
		);
	}
	assistive_say(consumer,line);
}

static int assistive_read_window(
	assistive_consumer*consumer,uint32_t window_id,uint64_t generation,
	struct window_ioctl_accessibility_read*result
){
	int saved;

	if(assistive_ensure_buffers(consumer)<0)return -1;
	for(;;){
		if(gui_window_client_accessibility_read(
			&consumer->client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,window_id,generation,
			consumer->nodes,consumer->node_capacity,consumer->text,
			consumer->text_capacity,result
		)==0)return 0;
		saved=errno;
		if(saved==EAGAIN&&result->generation&&result->generation!=generation){
			generation=result->generation;
			continue;
		}
		if(saved==ENOSPC){
			errno=ENOSPC;
			return -1;
		}
		errno=saved;
		return -1;
	}
}

static int assistive_dump_window(
	assistive_consumer*consumer,const struct window_ioctl_accessibility_window*window
){
	struct window_ioctl_accessibility_read read={0};
	char line[160];
	size_t index;

	snprintf(
		line,sizeof(line),
		"window %u pid %d nodes %llu snapshot %llu",
		window->id,window->owner_pid,(unsigned long long)window->node_count,
		(unsigned long long)window->snapshot_generation
	);
	assistive_say(consumer,line);
	if(!window->snapshot_generation||!window->node_count)return 0;
	if(assistive_read_window(
		consumer,window->id,window->snapshot_generation,&read
	)<0){
		snprintf(
			line,sizeof(line),"window %u read failed: %s",
			window->id,strerror(errno)
		);
		assistive_say(consumer,line);
		return -1;
	}
	for(index=0;index<(size_t)read.node_count;index++)
		assistive_announce_node(
			consumer,window->id,&consumer->nodes[index],consumer->text,
			(size_t)read.text_length
		);
	return 0;
}

void assistive_announce_stdio(void*opaque,const char*line){
	FILE*stream=opaque?opaque:stdout;
	fputs(line,stream);
	fputs("\n",stream);
	fflush(stream);
}

void assistive_consumer_init(assistive_consumer*consumer){
	if(!consumer)return;
	memset(consumer,0,sizeof(*consumer));
	gui_window_client_init(&consumer->client);
	consumer->announce=assistive_announce_stdio;
	consumer->announce_opaque=stdout;
}

int assistive_consumer_set_announce(
	assistive_consumer*consumer,assistive_announce_fn announce,void*opaque
){
	if(!consumer||!announce){errno=EINVAL;return -1;}
	consumer->announce=announce;
	consumer->announce_opaque=opaque;
	return 0;
}

int assistive_consumer_open(
	assistive_consumer*consumer,unsigned output,bool nonblocking
){
	if(!consumer){errno=EINVAL;return -1;}
	if(gui_window_client_open(&consumer->client,output,nonblocking)<0)return -1;
	consumer->output=output;
	return 0;
}

int assistive_consumer_close(assistive_consumer*consumer){
	int saved=0;

	if(!consumer){errno=EINVAL;return -1;}
	if(consumer->claimed&&assistive_consumer_release(consumer)<0)saved=errno;
	if(gui_window_client_close(&consumer->client)<0&&!saved)saved=errno;
	free(consumer->nodes);
	free(consumer->text);
	consumer->nodes=NULL;
	consumer->text=NULL;
	consumer->node_capacity=0;
	consumer->text_capacity=0;
	consumer->claimed=false;
	if(saved){errno=saved;return -1;}
	return 0;
}

int assistive_consumer_claim(assistive_consumer*consumer){
	struct window_ioctl_accessibility_owner owner;
	char line[96];

	if(!consumer){errno=EINVAL;return -1;}
	if(gui_window_client_accessibility_claim(&consumer->client,&owner)<0)return -1;
	consumer->claimed=true;
	snprintf(
		line,sizeof(line),"claimed accessibility owner windows %u generation %llu",
		owner.window_count,(unsigned long long)owner.generation
	);
	assistive_say(consumer,line);
	return 0;
}

int assistive_consumer_release(assistive_consumer*consumer){
	if(!consumer){errno=EINVAL;return -1;}
	if(!consumer->claimed)return 0;
	if(gui_window_client_accessibility_release(&consumer->client)<0)return -1;
	consumer->claimed=false;
	assistive_say(consumer,"released accessibility owner");
	return 0;
}

int assistive_consumer_dump(assistive_consumer*consumer){
	struct window_ioctl_accessibility_owner owner;
	struct window_ioctl_accessibility_window window;
	uint32_t index;
	int result=0;

	if(!consumer||!consumer->claimed){errno=EINVAL;return -1;}
	if(gui_window_client_accessibility_status(&consumer->client,&owner)<0)return -1;
	for(index=0;index<owner.window_count;index++){
		if(gui_window_client_accessibility_window(
			&consumer->client,0,index,0,owner.generation,&window
		)<0){
			result=-1;
			continue;
		}
		if(assistive_dump_window(consumer,&window)<0)result=-1;
	}
	return result;
}

int assistive_consumer_handle_event(
	assistive_consumer*consumer,const struct window_event*event
){
	struct window_ioctl_accessibility_window window;
	struct window_ioctl_accessibility_read read={0};
	char line[192];
	const struct window_event_accessibility*a11y;

	if(!consumer||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_CHANGED)return 0;
	a11y=&event->accessibility;
	snprintf(
		line,sizeof(line),
		"event %s window %u generation %llu snapshot %llu nodes %u",
		assistive_change_name(a11y->change),event->window_id,
		(unsigned long long)a11y->generation,
		(unsigned long long)a11y->snapshot_generation,a11y->node_count
	);
	assistive_say(consumer,line);
	if(a11y->change==WINDOW_ACCESSIBILITY_CHANGE_REMOVED||
		!a11y->snapshot_generation)return 0;
	if(gui_window_client_accessibility_window(
		&consumer->client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,0,event->window_id,
		a11y->generation,&window
	)<0)return -1;
	if(assistive_read_window(
		consumer,event->window_id,a11y->snapshot_generation,&read
	)<0)return -1;
	for(size_t index=0;index<(size_t)read.node_count;index++){
		if(!(consumer->nodes[index].state&WINDOW_ACCESSIBILITY_STATE_FOCUSED)&&
			consumer->nodes[index].id!=a11y->node_id)continue;
		assistive_announce_node(
			consumer,event->window_id,&consumer->nodes[index],consumer->text,
			(size_t)read.text_length
		);
	}
	return 0;
}

int assistive_consumer_action(
	assistive_consumer*consumer,uint32_t window_id,uint64_t generation,
	uint64_t node_id,gui_accessibility_action action,int64_t value,
	uint64_t cookie
){
	if(!consumer||!consumer->claimed){errno=EINVAL;return -1;}
	return gui_window_client_accessibility_action(
		&consumer->client,window_id,generation,node_id,action,value,cookie
	);
}

int assistive_consumer_activate(
	assistive_consumer*consumer,uint32_t window_id,uint64_t generation,
	uint64_t node_id,uint64_t cookie
){
	return assistive_consumer_action(
		consumer,window_id,generation,node_id,
		GUI_ACCESSIBILITY_ACTION_ACTIVATE,0,cookie
	);
}

int assistive_consumer_poll(assistive_consumer*consumer,int timeout_ms){
	struct window_event event;
	int ready;

	if(!consumer||!consumer->claimed){errno=EINVAL;return -1;}
	if(consumer->stop){errno=ECANCELED;return -1;}
	ready=gui_window_client_wait_event(&consumer->client,&event,timeout_ms);
	if(ready<=0)return ready;
	return assistive_consumer_handle_event(consumer,&event);
}

void assistive_consumer_request_stop(assistive_consumer*consumer){
	if(consumer)consumer->stop=true;
}
