/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

static const notification_item*notification_accessibility_item(
	const notification_daemon*daemon,uint32_t id
){
	for(size_t index=0;index<daemon->model.count;index++)
		if(daemon->model.items[index].id==id)return &daemon->model.items[index];
	return NULL;
}

static int notification_accessibility_add(
	notification_accessibility*accessibility,
	const gui_accessibility_node*node
){
	return gui_accessibility_upsert(&accessibility->tree,node);
}

int notification_accessibility_build(
	notification_accessibility*accessibility,notification_daemon*daemon,
	notification_output*output
){
	gui_accessibility_node node;
	if(!accessibility||!daemon||!output||!output->active){errno=EINVAL;return -1;}
	if(gui_accessibility_tree_init(
		&accessibility->tree,accessibility->nodes,
		NOTIFICATION_ACCESSIBILITY_NODE_CAPACITY
	)<0)return -1;
	node=(gui_accessibility_node){
		.id=NOTIFICATION_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_APPLICATION,
		.frame=(gui_rect){0,0,output->canvas.width,output->canvas.height},
		.name="Notifications",
		.name_length=sizeof("Notifications")-1,
	};
	if(notification_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=NOTIFICATION_ACCESSIBILITY_WINDOW_ID,
		.parent_id=NOTIFICATION_ACCESSIBILITY_ROOT_ID,
		.role=GUI_ACCESSIBILITY_ROLE_WINDOW,
		.frame=(gui_rect){0,0,output->canvas.width,output->canvas.height},
		.name="Notifications",
		.name_length=sizeof("Notifications")-1,
	};
	if(notification_accessibility_add(accessibility,&node)<0)return -1;
	node=(gui_accessibility_node){
		.id=NOTIFICATION_ACCESSIBILITY_LIST_ID,
		.parent_id=NOTIFICATION_ACCESSIBILITY_WINDOW_ID,
		.role=GUI_ACCESSIBILITY_ROLE_LIST,
		.frame=(gui_rect){0,0,output->canvas.width,output->canvas.height},
		.name="Notification list",
		.name_length=sizeof("Notification list")-1,
	};
	if(notification_accessibility_add(accessibility,&node)<0)return -1;
	for(size_t index=0;index<output->item_count;index++){
		const notification_item*item=notification_accessibility_item(
			daemon,output->item_ids[index]
		);
		gui_rect frame=(gui_rect){
			0,(int32_t)(index*(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP)),
			output->canvas.width,NOTIFICATION_CARD_HEIGHT,
		};
		if(!item)continue;
		(void)snprintf(accessibility->values[index],
			sizeof(accessibility->values[index]),"%s",item->message.app);
		node=(gui_accessibility_node){
			.id=NOTIFICATION_ACCESSIBILITY_ITEM_BASE+index,
			.parent_id=NOTIFICATION_ACCESSIBILITY_LIST_ID,
			.role=GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
			.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_FOCUS)|
				GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
			.frame=frame,
			.name=item->message.title,
			.name_length=strlen(item->message.title),
			.value=accessibility->values[index],
			.value_length=strlen(accessibility->values[index]),
			.description=item->message.body,
			.description_length=strlen(item->message.body),
		};
		if(accessibility->focused_id==node.id)node.state|=
			GUI_ACCESSIBILITY_STATE_FOCUSED;
		if(notification_accessibility_add(accessibility,&node)<0)return -1;
	}
	return 0;
}

int notification_accessibility_publish(
	notification_accessibility*accessibility,notification_daemon*daemon,
	notification_output*output
){
	uint64_t generation;
	if(!accessibility||!daemon||!output){errno=EINVAL;return -1;}
	if(!(output->window.caps.features&WINDOW_FEATURE_ACCESSIBILITY))return 0;
	if(notification_accessibility_build(accessibility,daemon,output)<0)return -1;
	return gui_window_client_accessibility_set(
		&output->window,&accessibility->tree,&generation
	);
}

int notification_accessibility_handle_event(
	notification_accessibility*accessibility,notification_daemon*daemon,
	notification_output*output,const struct window_event*event
){
	uint64_t id;
	size_t index;
	if(!accessibility||!daemon||!output||!event){errno=EINVAL;return -1;}
	if(event->type!=WINDOW_EVENT_ACCESSIBILITY_ACTION)return 0;
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	id=event->accessibility.node_id;
	if(id<NOTIFICATION_ACCESSIBILITY_ITEM_BASE||
		id>=NOTIFICATION_ACCESSIBILITY_ITEM_BASE+output->item_count){
		errno=ENOENT;
		return -1;
	}
	index=(size_t)(id-NOTIFICATION_ACCESSIBILITY_ITEM_BASE);
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_FOCUS){
		accessibility->focused_id=id;
		return 1;
	}
	if(event->accessibility.action==WINDOW_ACCESSIBILITY_ACTION_ACTIVATE){
		if(notification_model_dismiss(
			&daemon->model,output->item_ids[index]
		)<0)return -1;
		accessibility->focused_id=GUI_ACCESSIBILITY_ID_NONE;
		daemon->dirty=true;
		return 1;
	}
	errno=ENOTSUP;
	return -1;
}
