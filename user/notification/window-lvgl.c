/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include"../desktop-shell/icons.h"
#include<gui/lvgl-window.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<stdio.h>
#include<string.h>

static size_t notification_output_items(const notification_daemon*daemon,unsigned output){
	size_t count=0;
	for(size_t index=0;index<daemon->model.count;index++)
		if(daemon->model.items[index].message.output==output)count++;
	return count;
}

static void notification_output_geometry(
	const notification_output*output,size_t item_count,
	uint32_t*width,uint32_t*height,int64_t*x,int64_t*y,size_t*visible
){
	uint32_t available_height,maximum_cards,desired_height;
	gui_window_caps caps;
	aux_lv_window*lv=output->lv_window;
	if(lv)caps=aux_lv_window_client(lv)->caps;
	else caps=output->window.caps;
	*width=caps.width>NOTIFICATION_WINDOW_MARGIN*2?
		caps.width-NOTIFICATION_WINDOW_MARGIN*2:caps.width;
	if(*width>NOTIFICATION_WINDOW_WIDTH)*width=NOTIFICATION_WINDOW_WIDTH;
	available_height=caps.height>NOTIFICATION_WINDOW_MARGIN*2?
		caps.height-NOTIFICATION_WINDOW_MARGIN*2:caps.height;
	maximum_cards=(available_height+NOTIFICATION_WINDOW_GAP)/
		(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP);
	if(!maximum_cards)maximum_cards=1;
	*visible=item_count<maximum_cards?item_count:maximum_cards;
	desired_height=(uint32_t)*visible*NOTIFICATION_CARD_HEIGHT;
	if(*visible>1)desired_height+=(uint32_t)(*visible-1)*NOTIFICATION_WINDOW_GAP;
	*height=desired_height<available_height?desired_height:available_height;
	*x=caps.width>*width+NOTIFICATION_WINDOW_MARGIN?
		caps.width-*width-NOTIFICATION_WINDOW_MARGIN:0;
	*y=caps.height>*height+NOTIFICATION_WINDOW_MARGIN?
		NOTIFICATION_WINDOW_MARGIN:0;
}

static int notification_output_open(
	notification_daemon*daemon,notification_output*output,size_t item_count
){
	struct aux_lv_window_create options;
	uint32_t width,height;
	int64_t x,y;
	size_t visible;
	gui_window_caps caps;
	gui_window_client probe;
	int saved;
	gui_window_client_init(&probe);
	if(daemon->window_ops&&gui_window_client_set_ops(
		&probe,daemon->window_ops,daemon->window_opaque
	)<0)return -1;
	if(gui_window_client_open(&probe,output->index)<0)return -1;
	if(gui_window_client_get_caps(&probe,&caps)<0){
		saved=errno;
		(void)gui_window_client_close(&probe);
		errno=saved;
		return -1;
	}
	(void)gui_window_client_close(&probe);
	output->window.caps=caps;
	notification_output_geometry(output,item_count,&width,&height,&x,&y,&visible);
	(void)visible;
	if(!width||!height){errno=ENOSPC;return -1;}
	options=(struct aux_lv_window_create){
		.output=output->index,
		.x=x,
		.y=y,
		.width=width,
		.height=height,
		.title="Notifications",
		.ops=daemon->window_ops,
		.ops_opaque=daemon->window_opaque,
	};
	output->lv_window=aux_lv_window_create(&options);
	if(!output->lv_window)return -1;
	/*
	 * A view of the window's client, for its capabilities and calls; the
	 * client, its events and its buffer remain lv_window's.
	 */
	output->window=*aux_lv_window_client(output->lv_window);
	output->active=true,output->pressed_action=NOTIFICATION_ACTION_NONE;
	return 0;
}

int notification_output_prepare(notification_daemon*daemon,unsigned index){
	notification_output*output;
	bool created;
	int saved;
	if(!daemon||index>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	created=!notification_output_find(daemon,index);
	if(!(output=notification_output_get(daemon,index)))return -1;
	if(output->active)return 0;
	if(notification_output_open(daemon,output,1)==0)return 0;
	saved=errno;
	if(created)(void)notification_output_remove(daemon,output);
	errno=saved;
	return -1;
}

static void notification_dismiss_clicked(lv_event_t*event){
	notification_daemon*daemon=lv_event_get_user_data(event);
	uintptr_t id=(uintptr_t)lv_obj_get_user_data(lv_event_get_target(event));
	if(!daemon||!id)return;
	(void)notification_model_dismiss(&daemon->model,(uint32_t)id);
	daemon->dirty=true;
}

static void notification_action_clicked(lv_event_t*event){
	notification_action_target*target=lv_event_get_user_data(event);
	if(!target||!target->daemon||!target->id)return;
	(void)notification_daemon_activate(target->daemon,target->id,target->index);
}

int notification_output_render(notification_daemon*daemon,notification_output*output){
	size_t total=notification_output_items(daemon,output->index),visible,start,matched=0,slot=0;
	uint32_t width,height;
	int64_t x,y;
	lv_obj_t*screen,*list;
	aux_lv_window*lv;
	if(!total){errno=ENOENT;return -1;}
	if(!output->active&&notification_output_open(daemon,output,total)<0)return -1;
	lv=output->lv_window;
	notification_output_geometry(output,total,&width,&height,&x,&y,&visible);
	(void)gui_window_client_move(aux_lv_window_client(lv),x,y,++output->cookie);
	(void)gui_window_client_resize(aux_lv_window_client(lv),width,height,++output->cookie);
	screen=(lv_obj_t*)aux_lv_window_screen(lv);
	if(!screen){errno=EINVAL;return -1;}
	lv_obj_clean(screen);
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x000000),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	list=lv_obj_create(screen);
	lv_obj_set_size(list,(int32_t)width,(int32_t)height);
	lv_obj_set_style_bg_opa(list,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(list,0,0);
	lv_obj_set_flex_flow(list,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(list,(int32_t)NOTIFICATION_WINDOW_GAP,0);
	output->lv_list=list;
	start=total-visible;
	output->item_count=0;
	memset(output->item_rects,0,sizeof(output->item_rects));
	memset(output->close_rects,0,sizeof(output->close_rects));
	memset(output->action_rects,0,sizeof(output->action_rects));
	memset(output->item_ids,0,sizeof(output->item_ids));
	memset(output->action_targets,0,sizeof(output->action_targets));
	for(size_t index=0;index<NOTIFICATION_QUEUE_MAX;index++)
		output->default_actions[index]=NOTIFICATION_ACTION_NONE;
	for(size_t index=0;index<daemon->model.count;index++){
		const notification_item*item=&daemon->model.items[index];
		lv_obj_t*card,*title,*body,*close_btn;
		const lv_image_dsc_t*icon;
		char heading[160];
		int32_t heading_x=10;
		uint32_t default_action,visible_actions;
		if(item->message.output!=output->index)continue;
		if(matched++<start)continue;
		card=lv_obj_create(list);
		lv_obj_set_size(card,(int32_t)width,(int32_t)NOTIFICATION_CARD_HEIGHT);
		lv_obj_set_style_bg_color(card,lv_color_hex(0x2b3340),0);
		lv_obj_set_style_radius(card,6,0);
		default_action=notification_default_action(
			item->message.actions,item->message.action_count
		);
		visible_actions=item->message.action_count-(default_action!=NOTIFICATION_ACTION_NONE);
		output->default_actions[slot]=default_action;
		if(default_action!=NOTIFICATION_ACTION_NONE){
			notification_action_target*target=&output->action_targets[slot][default_action];
			*target=(notification_action_target){
				.daemon=daemon,
				.id=item->id,
				.index=default_action,
			};
			lv_obj_add_event_cb(
				card,notification_action_clicked,LV_EVENT_CLICKED,target
			);
		}
		icon=shell_icon_for_notification(
			item->message.icon,item->message.app_icon,item->message.app
		);
		if(icon){
			lv_obj_t*image=lv_image_create(card);
			lv_image_set_src(image,icon);
			lv_obj_align(image,LV_ALIGN_TOP_LEFT,10,8);
			heading_x=42;
		}
		snprintf(
			heading,sizeof(heading),"%s - %s",
			item->message.app[0]?item->message.app:"app",
			item->message.title[0]?item->message.title:"Notification"
		);
		title=lv_label_create(card);
		lv_label_set_text(title,heading);
		lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
		lv_obj_set_width(title,width>(uint32_t)heading_x+42U?
			(int32_t)width-heading_x-42:0);
		lv_obj_align(title,LV_ALIGN_TOP_LEFT,heading_x,8);
		body=lv_label_create(card);
		lv_label_set_text(body,item->message.body[0]?item->message.body:"");
		lv_obj_align(body,LV_ALIGN_TOP_LEFT,10,32);
		close_btn=lv_button_create(card);
		lv_obj_set_size(close_btn,22,20);
		lv_obj_align(close_btn,LV_ALIGN_TOP_RIGHT,-8,8);
		lv_obj_set_user_data(close_btn,(void*)(uintptr_t)item->id);
		lv_obj_add_event_cb(close_btn,notification_dismiss_clicked,LV_EVENT_CLICKED,daemon);
		{
			lv_obj_t*xlab=lv_label_create(close_btn);
			lv_label_set_text(xlab,"X");
			lv_obj_center(xlab);
		}
		if(visible_actions){
			uint32_t gaps=(visible_actions-1U)*6U;
			uint32_t available=width>20U?width-20U:0;
			uint32_t button_width=available>gaps?
				(available-gaps)/visible_actions:0;
			uint32_t visible_index=0;
			if(!button_width){errno=ENOSPC;return -1;}
			for(uint32_t action_index=0;action_index<item->message.action_count;action_index++){
				notification_action_target*target;
				lv_obj_t*button;
				lv_obj_t*label;
				int32_t action_x;
				if(action_index==default_action)continue;
				target=&output->action_targets[slot][action_index];
				button=lv_button_create(card);
				action_x=10+(int32_t)(visible_index*(button_width+6U));
				lv_obj_set_size(button,(int32_t)button_width,24);
				lv_obj_align(button,LV_ALIGN_TOP_LEFT,action_x,76);
				*target=(notification_action_target){
					.daemon=daemon,
					.id=item->id,
					.index=action_index,
				};
				lv_obj_add_event_cb(
					button,notification_action_clicked,LV_EVENT_CLICKED,target
				);
				label=lv_label_create(button);
				lv_label_set_text(label,item->message.actions[action_index].label);
				lv_obj_center(label);
				output->action_rects[slot][action_index]=(gui_rect){
					action_x,
					(int32_t)(slot*(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP))+76,
					button_width,24,
				};
				visible_index++;
			}
		}
		output->item_ids[slot]=item->id;
		output->item_rects[slot]=(gui_rect){
			0,(int32_t)(slot*(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP)),
			width,NOTIFICATION_CARD_HEIGHT,
		};
		output->close_rects[slot]=(gui_rect){
			(int32_t)width-28,8+(int32_t)(slot*(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP)),
			22,20
		};
		slot++;
	}
	output->item_count=slot;
	if(notification_accessibility_publish(
		&output->accessibility,daemon,output
	)<0)return -1;
	aux_lv_tick(16);
	aux_lv_timer_handler();
	if(aux_lv_window_present(lv)<0)return -1;
	if(aux_lv_window_client(lv)->caps.features&WINDOW_FEATURE_RESTACK)
		(void)gui_window_client_restack(
			aux_lv_window_client(lv),WINDOW_RESTACK_RAISE,++output->cookie
		);
	return 1;
}

bool notification_output_pending(const notification_output*output){
	if(!output->active)return false;
	if(output->lv_window)return gui_window_client_has_events(aux_lv_window_client(output->lv_window));
	return gui_window_client_has_events(&output->window);
}

int notification_output_poll(
	notification_daemon*daemon,notification_output*output
){
	struct window_event event;
	int result;
	if(!daemon||!output){errno=EINVAL;return -1;}
	if(output->lv_window){
		if(aux_lv_window_poll(output->lv_window,0)<0)return -1;
		return 0;
	}
	while((result=gui_window_client_next_event(&output->window,&event))>0)
		if(notification_output_handle(daemon,output,&event)<0)return -1;
	return result<0&&errno!=EAGAIN?-1:0;
}

int notification_output_handle(
	notification_daemon*daemon,notification_output*output,
	const struct window_event*event
){
	if(!daemon||!output||!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(!output->lv_window)return 0;
	if(event->type==WINDOW_EVENT_DESTROYED)
		return notification_output_disconnect(daemon,output);
	if(event->type==WINDOW_EVENT_CONFIGURE)
		return notification_output_render(daemon,output);
	(void)event;
	return 0;
}

static int notification_output_destroy(notification_output*output){
	if(output->lv_window){
		aux_lv_window_destroy(output->lv_window);
		output->lv_window=NULL;
		output->lv_list=NULL;
	}
	memset(&output->window,0,sizeof(output->window));
	gui_window_client_init(&output->window);
	output->active=false,output->item_count=0,output->pressed_id=NOTIFICATION_ID_NONE;
	output->pressed_action=NOTIFICATION_ACTION_NONE;
	output->touch_active=false;
	return 0;
}

int notification_output_disconnect(
	notification_daemon*daemon,notification_output*output
){
	if(!daemon||!output){errno=EINVAL;return -1;}
	(void)notification_output_destroy(output);
	for(size_t index=daemon->model.count;index>0;index--)
		if(daemon->model.items[index-1].message.output==output->index)
			(void)notification_model_dismiss(&daemon->model,daemon->model.items[index-1].id);
	daemon->dirty=true;
	return 1;
}

int notification_outputs_refresh(notification_daemon*daemon){
	if(!daemon){errno=EINVAL;return -1;}
	for(size_t index=0;index<daemon->model.count;index++)
		if(notification_output_prepare(
			daemon,daemon->model.items[index].message.output
		)<0)return -1;
	for(size_t index=0;index<daemon->output_count;){
		notification_output*output=daemon->outputs[index];
		if(notification_output_items(daemon,output->index)){
			if(notification_output_render(daemon,output)<0)return -1;
			index++;
			continue;
		}
		if(output->active&&notification_output_destroy(output)<0)return -1;
		if(notification_output_remove(daemon,output)<0)return -1;
	}
	daemon->dirty=false;
	return 0;
}

void notification_outputs_destroy(notification_daemon*daemon){
	if(!daemon)return;
	for(size_t index=0;index<daemon->output_count;index++)
		if(daemon->outputs[index]->active)(void)notification_output_destroy(daemon->outputs[index]);
	notification_output_registry_clear(daemon);
}
