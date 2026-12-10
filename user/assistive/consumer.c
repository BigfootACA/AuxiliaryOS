/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"assistive.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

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

static int assistive_text_slice(
	const char*text,size_t text_length,uint32_t offset,uint32_t length,
	const char**result
){
	if(!text||!result||(size_t)offset>text_length||
		(size_t)length>text_length-(size_t)offset){errno=EPROTO;return -1;}
	*result=text+offset;
	return 0;
}

static int assistive_announcement_reserve(assistive_consumer*consumer,size_t required){
	char*announcement;
	size_t capacity=consumer->announcement_capacity?:256U;
	if(required<=consumer->announcement_capacity)return 0;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return -1;}
		capacity*=2U;
	}
	if(!(announcement=realloc(consumer->announcement,capacity)))return -1;
	consumer->announcement=announcement,consumer->announcement_capacity=capacity;
	return 0;
}

static int assistive_announce_node(
	assistive_consumer*consumer,uint32_t window_id,
	const struct window_accessibility_node*node,
	const char*text,size_t text_length
){
	static const char value_prefix[]="\" value \"";
	char prefix[128];
	const char*name,*value;
	const char*focused,*protected;
	size_t prefix_length,required,position=0;
	int length;
	if(assistive_text_slice(
		text,text_length,node->name_offset,node->name_length,&name
	)<0||assistive_text_slice(
		text,text_length,node->value_offset,node->value_length,&value
	)<0)return -1;
	focused=(node->state&WINDOW_ACCESSIBILITY_STATE_FOCUSED)?" focused":"";
	protected=(node->state&WINDOW_ACCESSIBILITY_STATE_PROTECTED)?" protected":"";
	length=snprintf(
		prefix,sizeof(prefix),"window %u node %llu %s%s%s \"",
		window_id,(unsigned long long)node->id,assistive_role_name(node->role),focused,
		protected
	);
	if(length<0||(size_t)length>=sizeof(prefix)){errno=EOVERFLOW;return -1;}
	prefix_length=(size_t)length,required=prefix_length;
	if(required>SIZE_MAX-node->name_length){errno=EOVERFLOW;return -1;}
	required+=node->name_length;
	if(node->value_length){
		if(required>SIZE_MAX-(sizeof(value_prefix)-1U)||
			required+sizeof(value_prefix)-1U>SIZE_MAX-node->value_length){errno=EOVERFLOW;return -1;}
		required+=sizeof(value_prefix)-1U+node->value_length;
	}
	if(required>SIZE_MAX-2U){errno=EOVERFLOW;return -1;}
	required+=2U;
	if(assistive_announcement_reserve(consumer,required)<0)return -1;
	memcpy(consumer->announcement+position,prefix,prefix_length),position+=prefix_length;
	memcpy(consumer->announcement+position,name,node->name_length),position+=node->name_length;
	if(node->value_length){
		memcpy(consumer->announcement+position,value_prefix,sizeof(value_prefix)-1U);
		position+=sizeof(value_prefix)-1U;
		memcpy(consumer->announcement+position,value,node->value_length),position+=node->value_length;
	}
	consumer->announcement[position++]='\"';
	consumer->announcement[position]='\0';
#ifdef ASSISTIVE_TEST_TRACE
	if (consumer->focus_trace && (node->state & WINDOW_ACCESSIBILITY_STATE_FOCUSED)) {
		size_t index = (size_t)(node - consumer->nodes);

		/* A redraw can replace the node without moving focus. */
		if (fprintf(consumer->focus_trace, "%zu %s\n", index,
			    consumer->announcement) < 0 || fflush(consumer->focus_trace))
			return -1;
	}
#endif
	assistive_say(consumer,consumer->announcement);
	return 0;
}

/* What a node says: its state, name and value. */
static int assistive_node_hash(
	const struct window_accessibility_node*node,const char*text,size_t text_length,uint64_t*hash
){
	const char*name,*value;
	uint64_t result=UINT64_C(1469598103934665603);
	if(assistive_text_slice(text,text_length,node->name_offset,node->name_length,&name)<0||
		assistive_text_slice(text,text_length,node->value_offset,node->value_length,&value)<0)return -1;
	for(size_t index=0;index<node->name_length;index++)result=(result^(uint8_t)name[index])*UINT64_C(1099511628211);
	result=(result^0xFFU)*UINT64_C(1099511628211);
	for(size_t index=0;index<node->value_length;index++)result=(result^(uint8_t)value[index])*UINT64_C(1099511628211);
	*hash=(result^node->state^(uint64_t)node->value_now<<32)*UINT64_C(1099511628211);
	return 0;
}

static int assistive_read_window(
	assistive_consumer*consumer,uint32_t window_id,uint64_t window_generation,
	uint64_t generation,bool follow_snapshot,
	gui_window_accessibility_read*result
){
	int saved;
	unsigned attempts=0;

	if(assistive_ensure_buffers(consumer)<0)return -1;
	for(;;){
		if(gui_window_client_accessibility_read(
			&consumer->client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,window_id,
			window_generation,generation,
			consumer->nodes,consumer->node_capacity,consumer->text,
			consumer->text_capacity,result
		)==0)return 0;
		saved=errno;
		if(saved==EAGAIN){
			bool retry=false;
			if(result->generation&&result->generation!=generation){
				if(!follow_snapshot){
					errno=ESTALE;
					return -1;
				}
				generation=result->generation;
				retry=true;
			}
			if(result->window_generation&&
				result->window_generation!=window_generation){
				window_generation=result->window_generation;
				retry=true;
			}
			if(!retry){
				gui_window_accessibility_window window;
				if(gui_window_client_accessibility_window(
					&consumer->client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,0,
					window_id,0,&window
				)<0)return -1;
				if(window.snapshot_generation!=generation&&!follow_snapshot){
					errno=ESTALE;
					return -1;
				}
				if(window.generation!=window_generation||
					window.snapshot_generation!=generation){
					window_generation=window.generation;
					generation=window.snapshot_generation;
					retry=true;
				}
			}
			if(retry){
				if(attempts++>=ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT){
					errno=EAGAIN;
					return -1;
				}
				continue;
			}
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
	assistive_consumer*consumer,const gui_window_accessibility_window*window
){
	gui_window_accessibility_read read={0};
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
		consumer,window->id,window->generation,window->snapshot_generation,true,&read
	)<0){
		snprintf(
			line,sizeof(line),"window %u read failed: %s",
			window->id,strerror(errno)
		);
		assistive_say(consumer,line);
		return -1;
	}
	snprintf(
		line,sizeof(line),"window %u tree read nodes %llu text %llu",
		window->id,(unsigned long long)read.node_count,
		(unsigned long long)read.text_length
	);
	assistive_say(consumer,line);
	for(index=0;index<(size_t)read.node_count;index++)
		if(assistive_announce_node(
			consumer,window->id,&consumer->nodes[index],consumer->text,
			(size_t)read.text_length
		)<0)return -1;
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

int assistive_consumer_open(assistive_consumer*consumer,unsigned output){
	if(!consumer){errno=EINVAL;return -1;}
	if(gui_window_client_open(&consumer->client,output)<0)return -1;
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
	free(consumer->announcement);
	consumer->pending_event_valid=false;
	consumer->pending_event_retries=0;
	consumer->nodes=NULL;
	consumer->text=NULL;
	consumer->announcement=NULL;
	consumer->node_capacity=0;
	consumer->text_capacity=0;
	consumer->announcement_capacity=0;
	consumer->claimed=false;
	if(saved){errno=saved;return -1;}
	return 0;
}

int assistive_consumer_claim(assistive_consumer*consumer){
	gui_window_accessibility_status owner;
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
	gui_window_accessibility_status owner;
	gui_window_accessibility_window window;
	uint32_t index;
	int result;
	unsigned attempts=0;

	if(!consumer||!consumer->claimed){errno=EINVAL;return -1;}
	for(;;){
		bool retry=false;
		result=0;
		if(gui_window_client_accessibility_status(&consumer->client,&owner)<0)return -1;
		for(index=0;index<owner.window_count;index++){
			if(gui_window_client_accessibility_window(
				&consumer->client,0,index,0,owner.generation,&window
			)<0){
				if(errno==EAGAIN){retry=true;break;}
				if(errno==ENOENT)continue;
				result=-1;
				continue;
			}
			if(assistive_dump_window(consumer,&window)<0){
				if(errno==EAGAIN){retry=true;break;}
				if(errno==ENOENT)continue;
				result=-1;
			}
		}
		if(!retry)return result;
		if(attempts++>=ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT){
			errno=EAGAIN;
			return -1;
		}
	}
}

int assistive_consumer_handle_event(
	assistive_consumer*consumer,const struct window_event*event
){
	gui_window_accessibility_window window;
	gui_window_accessibility_read read={0};
	char line[192];
	const struct window_event_accessibility*a11y;

	if(!consumer||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_CHANGED)return 0;
	a11y=&event->accessibility;
	if(a11y->change!=WINDOW_ACCESSIBILITY_CHANGE_UPDATED){
		snprintf(
			line,sizeof(line),
			"event %s window %u generation %llu snapshot %llu nodes %u",
			assistive_change_name(a11y->change),event->window_id,
			(unsigned long long)a11y->generation,
			(unsigned long long)a11y->snapshot_generation,a11y->node_count
		);
		assistive_say(consumer,line);
	}
	if(a11y->change==WINDOW_ACCESSIBILITY_CHANGE_REMOVED){
		if(consumer->spoken_window==event->window_id)
			consumer->spoken_window=consumer->spoken_node=consumer->spoken_hash=0;
		return 0;
	}
	if(!a11y->snapshot_generation)return 0;
	if(gui_window_client_accessibility_window(
		&consumer->client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,0,event->window_id,
		a11y->generation,&window
	)<0){
		if(errno==ENOENT)return 0;
		if(errno!=EAGAIN)return -1;
		if(gui_window_client_accessibility_window(
			&consumer->client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,0,event->window_id,
			0,&window
		)<0){
			if(errno==ENOENT)return 0;
			return -1;
		}
	}
	if(!window.snapshot_generation)return 0;
	if(assistive_read_window(
		consumer,event->window_id,window.generation,window.snapshot_generation,
		true,&read
	)<0){
		if(errno==ENOENT||errno==ESTALE)return 0;
		return -1;
	}
	for(size_t index=0;index<(size_t)read.node_count;index++){
		const struct window_accessibility_node*node=&consumer->nodes[index];
		uint64_t hash;
		if(!(node->state&WINDOW_ACCESSIBILITY_STATE_FOCUSED)){
			if(node->id!=a11y->node_id)continue;
		}else{
			if(assistive_node_hash(node,consumer->text,(size_t)read.text_length,&hash)<0)return -1;
			/* A clock or a countdown elsewhere in the window updates it; the focus stayed and says the same. */
			if(consumer->spoken_window==event->window_id&&
				consumer->spoken_node==node->id&&consumer->spoken_hash==hash)continue;
			consumer->spoken_window=event->window_id,consumer->spoken_node=node->id;
			consumer->spoken_hash=hash;
		}
		if(assistive_announce_node(
			consumer,event->window_id,&consumer->nodes[index],consumer->text,
			(size_t)read.text_length
		)<0)return -1;
	}
	return 0;
}

int assistive_consumer_action(
	assistive_consumer*consumer,uint32_t window_id,uint64_t window_generation,
	uint64_t generation,
	uint64_t node_id,gui_accessibility_action action,int64_t value,
	uint64_t cookie
){
	if(!consumer||!consumer->claimed){errno=EINVAL;return -1;}
	return gui_window_client_accessibility_action(
		&consumer->client,window_id,window_generation,generation,
		node_id,action,value,cookie
	);
}

int assistive_consumer_activate(
	assistive_consumer*consumer,uint32_t window_id,uint64_t window_generation,
	uint64_t generation,
	uint64_t node_id,uint64_t cookie
){
	return assistive_consumer_action(
		consumer,window_id,window_generation,generation,node_id,
		GUI_ACCESSIBILITY_ACTION_ACTIVATE,0,cookie
	);
}

int assistive_consumer_poll(assistive_consumer*consumer,int timeout_ms){
	struct window_event event;
	struct timespec delay={0,1000000L};
	int ready,result,saved;

	if(!consumer||!consumer->claimed){errno=EINVAL;return -1;}
	if(consumer->stop){errno=ECANCELED;return -1;}
	if(consumer->pending_event_valid){
		nanosleep(&delay,NULL);
		event=consumer->pending_event;
	}else{
		ready=gui_window_client_wait_event(&consumer->client,&event,timeout_ms);
		if(ready<=0)return ready;
	}
	result=assistive_consumer_handle_event(consumer,&event);
	saved=errno;
	if(result<0&&(saved==EAGAIN||saved==ETIMEDOUT)){
		if(!consumer->pending_event_valid){
			consumer->pending_event=event;
			consumer->pending_event_valid=true;
			consumer->pending_event_retries=0;
		}
		if(consumer->pending_event_retries++>=ASSISTIVE_ACCESSIBILITY_RETRY_LIMIT){
			consumer->pending_event_valid=false;
			consumer->pending_event_retries=0;
		}
		errno=saved;
		return -1;
	}
	consumer->pending_event_valid=false;
	consumer->pending_event_retries=0;
	errno=saved;
	return result;
}

void assistive_consumer_request_stop(assistive_consumer*consumer){
	if(consumer)consumer->stop=true;
}
