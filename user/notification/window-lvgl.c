/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include"../desktop-shell/icons.h"
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<gui/wm-client.h>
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

/* The bars the window manager keeps windows clear of; none without one. */
static void notification_output_insets(const notification_output*output,uint32_t*top,uint32_t*bottom){
	char path[GUI_WINDOW_PATH_MAX];
	*top=*bottom=0;
	if(gui_wm_client_path(output->index,path,sizeof(path))<0||
		gui_wm_client_workarea(path,top,bottom)<0)*top=*bottom=0;
}

static void notification_output_geometry(
	const notification_output*output,size_t item_count,
	uint32_t*width,uint32_t*height,int64_t*x,int64_t*y,size_t*visible
){
	uint32_t available_height,maximum_cards,desired_height,top,bottom,usable;
	gui_window_caps caps;
	aux_lv_window*lv=output->lv_window;
	if(lv)caps=aux_lv_window_client(lv)->caps;
	else caps=output->window.caps;
	notification_output_insets(output,&top,&bottom);
	/* Bars that leave no room are not kept clear of. */
	if((uint64_t)top+bottom>=caps.height)top=bottom=0;
	usable=caps.height-top-bottom;
	*width=caps.width>NOTIFICATION_WINDOW_MARGIN*2?
		caps.width-NOTIFICATION_WINDOW_MARGIN*2:caps.width;
	if(*width>NOTIFICATION_WINDOW_WIDTH)*width=NOTIFICATION_WINDOW_WIDTH;
	available_height=usable>NOTIFICATION_WINDOW_MARGIN*2?
		usable-NOTIFICATION_WINDOW_MARGIN*2:usable;
	maximum_cards=(available_height+NOTIFICATION_WINDOW_GAP)/
		(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP);
	if(!maximum_cards)maximum_cards=1;
	*visible=item_count<maximum_cards?item_count:maximum_cards;
	desired_height=(uint32_t)*visible*NOTIFICATION_CARD_HEIGHT;
	if(*visible>1)desired_height+=(uint32_t)(*visible-1)*NOTIFICATION_WINDOW_GAP;
	*height=desired_height<available_height?desired_height:available_height;
	*x=caps.width>*width+NOTIFICATION_WINDOW_MARGIN?
		caps.width-*width-NOTIFICATION_WINDOW_MARGIN:0;
	*y=usable>*height+NOTIFICATION_WINDOW_MARGIN?
		top+NOTIFICATION_WINDOW_MARGIN:top;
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
		/* Cards float over the desktop: round corners show it, and typing stays where it was. */
		.transparent=true,
		.no_keyboard_focus=true,
		.own_accessibility=true,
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

/* The saved shell theme, as every other window follows it. */
static void notification_apply_theme(lv_obj_t*screen){
	lv_display_t*display=lv_obj_get_display(screen);
	shell_prefs prefs;
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	if(!display||!aux_m3_theme_init(display,prefs.theme))return;
	aux_lv_fonts_apply(display);
	lv_theme_apply(screen);
	/* The theme paints screens a surface; behind these cards the desktop shows instead. */
	lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(display),LV_OPA_TRANSP,0);
}

/* Where a card's parts sit, from its top left corner. */
#define NOTIFICATION_CARD_PAD 12
#define NOTIFICATION_CLOSE_BUTTON 28
#define NOTIFICATION_ACTION_Y 72
#define NOTIFICATION_ACTION_HEIGHT 28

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
	if(aux_lv_window_resize(lv,width,height,++output->cookie)<0)return -1;
	screen=(lv_obj_t*)aux_lv_window_screen(lv);
	if(!screen){errno=EINVAL;return -1;}
	lv_obj_clean(screen);
	notification_apply_theme(screen);
	lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
	/* A bare column exactly the window's size: the cards fill its width and nothing scrolls. */
	list=lv_obj_create(screen);
	lv_obj_remove_style_all(list);
	lv_obj_set_size(list,(int32_t)width,(int32_t)height);
	lv_obj_remove_flag(list,LV_OBJ_FLAG_SCROLLABLE);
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
		const aux_m3_scheme*scheme=aux_m3_scheme_current();
		lv_obj_t*card,*app,*title,*body,*close_btn;
		const lv_image_dsc_t*icon;
		int32_t text_x=NOTIFICATION_CARD_PAD,text_width;
		uint32_t default_action,visible_actions;
		if(item->message.output!=output->index)continue;
		if(matched++<start)continue;
		card=aux_m3_card(list,AUX_M3_CARD_FILLED);
		lv_obj_set_layout(card,LV_LAYOUT_NONE);
		lv_obj_set_size(card,(int32_t)width,(int32_t)NOTIFICATION_CARD_HEIGHT);
		lv_obj_set_style_pad_all(card,0,0);
		lv_obj_set_style_radius(card,aux_m3_dp(16),0);
		lv_obj_set_style_bg_color(card,scheme->surface_container_high,0);
		lv_obj_set_style_border_width(card,1,0);
		lv_obj_set_style_border_color(card,scheme->outline_variant,0);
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
		/* The app's icon and name head the card, its title and body below them. */
		if(icon){
			lv_obj_t*image=lv_image_create(card);
			lv_image_set_src(image,icon);
			lv_obj_align(image,LV_ALIGN_TOP_LEFT,NOTIFICATION_CARD_PAD,NOTIFICATION_CARD_PAD);
			text_x=NOTIFICATION_CARD_PAD+32;
		}
		text_width=(int32_t)width-text_x-NOTIFICATION_CLOSE_BUTTON-NOTIFICATION_CARD_PAD;
		if(text_width<0)text_width=0;
		app=aux_m3_text(card,AUX_M3_TEXT_LABEL,item->message.app[0]?item->message.app:"Notification");
		aux_m3_text_set_variant(app);
		lv_label_set_long_mode(app,LV_LABEL_LONG_DOT);
		lv_obj_set_width(app,text_width);
		lv_obj_align(app,LV_ALIGN_TOP_LEFT,text_x,NOTIFICATION_CARD_PAD);
		title=aux_m3_text(card,AUX_M3_TEXT_TITLE_MEDIUM,item->message.title[0]?item->message.title:"Notification");
		lv_label_set_long_mode(title,LV_LABEL_LONG_DOT);
		lv_obj_set_width(title,text_width);
		lv_obj_align(title,LV_ALIGN_TOP_LEFT,text_x,NOTIFICATION_CARD_PAD+18);
		body=aux_m3_text(card,AUX_M3_TEXT_BODY,item->message.body);
		aux_m3_text_set_variant(body);
		lv_label_set_long_mode(body,LV_LABEL_LONG_DOT);
		/* One line above the actions; without them the body may take a second. */
		lv_obj_set_size(
			body,(int32_t)width-text_x-NOTIFICATION_CARD_PAD,
			visible_actions?NOTIFICATION_ACTION_Y-NOTIFICATION_CARD_PAD-40:
				(int32_t)NOTIFICATION_CARD_HEIGHT-NOTIFICATION_CARD_PAD*2-40
		);
		lv_obj_align(body,LV_ALIGN_TOP_LEFT,text_x,NOTIFICATION_CARD_PAD+40);
		close_btn=aux_m3_button(card,AUX_M3_BUTTON_ICON,LV_SYMBOL_CLOSE,NULL);
		lv_obj_set_size(close_btn,NOTIFICATION_CLOSE_BUTTON,NOTIFICATION_CLOSE_BUTTON);
		lv_obj_align(close_btn,LV_ALIGN_TOP_RIGHT,-NOTIFICATION_CARD_PAD/2,NOTIFICATION_CARD_PAD/2);
		lv_obj_set_user_data(close_btn,(void*)(uintptr_t)item->id);
		lv_obj_add_event_cb(close_btn,notification_dismiss_clicked,LV_EVENT_CLICKED,daemon);
		if(visible_actions){
			uint32_t gaps=(visible_actions-1U)*8U;
			uint32_t available=width>(uint32_t)NOTIFICATION_CARD_PAD*2U?width-(uint32_t)NOTIFICATION_CARD_PAD*2U:0;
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
				button=aux_m3_button(
					card,visible_index?AUX_M3_BUTTON_TEXT:AUX_M3_BUTTON_TONAL,NULL,
					item->message.actions[action_index].label
				);
				action_x=NOTIFICATION_CARD_PAD+(int32_t)(visible_index*(button_width+8U));
				/* Compact buttons: the theme's touch height would run past the card. */
				lv_obj_set_style_min_height(button,0,0);
				lv_obj_set_style_pad_ver(button,0,0);
				lv_obj_set_size(button,(int32_t)button_width,NOTIFICATION_ACTION_HEIGHT);
				lv_obj_align(button,LV_ALIGN_TOP_LEFT,action_x,NOTIFICATION_ACTION_Y);
				label=aux_m3_button_label(button);
				if(label)lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
				*target=(notification_action_target){
					.daemon=daemon,
					.id=item->id,
					.index=action_index,
				};
				lv_obj_add_event_cb(
					button,notification_action_clicked,LV_EVENT_CLICKED,target
				);
				output->action_rects[slot][action_index]=(gui_rect){
					action_x,
					(int32_t)(slot*(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP))+NOTIFICATION_ACTION_Y,
					button_width,NOTIFICATION_ACTION_HEIGHT,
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
			(int32_t)width-NOTIFICATION_CARD_PAD/2-NOTIFICATION_CLOSE_BUTTON,
			NOTIFICATION_CARD_PAD/2+(int32_t)(slot*(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP)),
			NOTIFICATION_CLOSE_BUTTON,NOTIFICATION_CLOSE_BUTTON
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
