/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

static gui_pixel_format notification_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int notification_canvas_setup(notification_output*output){
	gui_window_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(&output->window,&info)<0)return -1;
	format=notification_canvas_format(info.format);
	if((int)format<0){errno=ENOTSUP;return -1;}
	if(info.width>INT32_MAX||info.height>INT32_MAX||info.buffer_size>SIZE_MAX||info.stride>SIZE_MAX){
		errno=EOVERFLOW;
		return -1;
	}
	return gui_canvas_init(
		&output->canvas,gui_window_client_pixels(&output->window),
		(size_t)info.buffer_size,info.width,info.height,(size_t)info.stride,format
	);
}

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
	*width=output->window.caps.width>NOTIFICATION_WINDOW_MARGIN*2?
		output->window.caps.width-NOTIFICATION_WINDOW_MARGIN*2:output->window.caps.width;
	if(*width>NOTIFICATION_WINDOW_WIDTH)*width=NOTIFICATION_WINDOW_WIDTH;
	available_height=output->window.caps.height>NOTIFICATION_WINDOW_MARGIN*2?
		output->window.caps.height-NOTIFICATION_WINDOW_MARGIN*2:output->window.caps.height;
	maximum_cards=(available_height+NOTIFICATION_WINDOW_GAP)/
		(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP);
	if(!maximum_cards)maximum_cards=1;
	*visible=item_count<maximum_cards?item_count:maximum_cards;
	desired_height=(uint32_t)*visible*NOTIFICATION_CARD_HEIGHT;
	if(*visible>1)desired_height+=(uint32_t)(*visible-1)*NOTIFICATION_WINDOW_GAP;
	*height=desired_height<available_height?desired_height:available_height;
	*x=output->window.caps.width>*width+NOTIFICATION_WINDOW_MARGIN?
		output->window.caps.width-*width-NOTIFICATION_WINDOW_MARGIN:0;
	*y=output->window.caps.height>*height+NOTIFICATION_WINDOW_MARGIN?
		NOTIFICATION_WINDOW_MARGIN:0;
}

static int notification_output_open(
	notification_daemon*daemon,notification_output*output,size_t item_count
){
	gui_window_create_options options;
	uint32_t format,width,height;
	int saved;
	int64_t x,y;
	size_t visible;
	gui_window_client_init(&output->window);
	if(daemon->window_ops&&gui_window_client_set_ops(
		&output->window,daemon->window_ops,daemon->window_opaque
	)<0)goto fail;
	if(gui_window_client_open(&output->window,output->index)<0)goto fail;
	if((output->window.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT)){
		errno=ENOTSUP;
		goto fail;
	}
	format=output->window.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(output->window.caps.supported_formats&WINDOW_FORMAT_BIT(format))){errno=ENOTSUP;goto fail;}
	if(output->window.caps.features&WINDOW_FEATURE_TITLE)
		if(gui_window_client_set_title(&output->window,"Notifications")<0)goto fail;
	notification_output_geometry(output,item_count,&width,&height,&x,&y,&visible);
	(void)visible;
	if(!width||!height){errno=ENOSPC;goto fail;}
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=x,
		.y=y,
		.width=width,
		.height=height,
	.border_width=0,
		.format=format,
		.border_argb=0xff565e6c,
		.opacity=UINT8_MAX,
		.cookie=++output->cookie,
	};
	if(gui_window_client_create(&output->window,&options,NULL)<0||
		gui_window_client_map(&output->window)<0||notification_canvas_setup(output)<0)goto fail;
	output->active=true,output->pressed_action=NOTIFICATION_ACTION_NONE;
	return 0;
fail:
	saved=errno;
	if(output->window.created)(void)gui_window_client_destroy(&output->window);
	(void)gui_window_client_close(&output->window);
	errno=saved;
	return -1;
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

static int notification_output_resize(notification_output*output,size_t item_count){
	uint32_t width,height;
	int64_t x,y;
	size_t visible;
	notification_output_geometry(output,item_count,&width,&height,&x,&y,&visible);
	(void)visible;
	if(!width||!height){errno=ENOSPC;return -1;}
	if(output->window.info.width!=width||output->window.info.height!=height)
		if(gui_window_client_resize(&output->window,width,height,++output->cookie)<0||
			notification_canvas_setup(output)<0)return -1;
	if(output->window.info.x!=x||output->window.info.y!=y)
		if(gui_window_client_move(&output->window,x,y,++output->cookie)<0)return -1;
	return 0;
}

static int notification_draw_text(
	gui_canvas*canvas,const gui_rect*frame,const char*text,gui_color color
){
	const gui_font*font=gui_font_builtin();
	gui_rect saved,clip;
	gui_point origin;
	int result;
	if(!text||!text[0]||gui_rect_empty(frame))return 0;
	if(!font||gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	origin=(gui_point){frame->x,frame->y+(int32_t)(frame->height>font->glyph_height?
		(frame->height-font->glyph_height)/2:0)};
	result=gui_font_draw(
		canvas,origin,font,text,strlen(text),color,GUI_COLOR_TRANSPARENT
	);
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static gui_color notification_accent(notification_urgency urgency){
	switch(urgency){
	case NOTIFICATION_URGENCY_LOW:return GUI_COLOR(102,187,106,255);
	case NOTIFICATION_URGENCY_NORMAL:return GUI_COLOR(77,166,255,255);
	case NOTIFICATION_URGENCY_CRITICAL:return GUI_COLOR(239,83,80,255);
	}
	return GUI_COLOR(77,166,255,255);
}

static int notification_draw_card(
	notification_daemon*daemon,notification_output*output,const notification_item*item,
	const gui_rect*card,size_t slot
){
	gui_theme theme;
	gui_rect accent,title,app,body,metadata,close;
	uint32_t default_action,visible_actions;
	char meta[NOTIFICATION_CATEGORY_MAX+NOTIFICATION_HINT_MAX+8];
	gui_theme_default(&theme);
	if(item->message.urgency==NOTIFICATION_URGENCY_CRITICAL)
		theme.surface=gui_theme_blend(GUI_COLOR(86,31,34,255),theme.surface,96);
	accent=(gui_rect){card->x,card->y,4,card->height};
	close=(gui_rect){
		card->x+(int32_t)card->width-(int32_t)NOTIFICATION_CLOSE_SIZE-6,
		card->y+6,NOTIFICATION_CLOSE_SIZE,NOTIFICATION_CLOSE_SIZE
	};
	title=(gui_rect){card->x+12,card->y+6,
		card->width>NOTIFICATION_CLOSE_SIZE+30?card->width-NOTIFICATION_CLOSE_SIZE-30:0,16};
	app=(gui_rect){card->x+12,card->y+22,card->width>24?card->width-24:0,13};
	body=(gui_rect){card->x+12,card->y+37,card->width>24?card->width-24:0,16};
	metadata=(gui_rect){card->x+12,card->y+55,card->width>24?card->width-24:0,13};
	if(gui_canvas_fill_rect(&output->canvas,card,theme.surface)<0||
		gui_canvas_stroke_rect(&output->canvas,card,1,theme.border)<0||
		gui_canvas_fill_rect(&output->canvas,&accent,notification_accent(item->message.urgency))<0||
		notification_draw_text(&output->canvas,&title,item->message.title,theme.foreground)<0||
		notification_draw_text(&output->canvas,&app,item->message.app,theme.muted)<0||
		notification_draw_text(&output->canvas,&body,item->message.body,theme.foreground)<0||
		notification_draw_text(&output->canvas,&close,"x",theme.muted)<0)return -1;
	meta[0]=0;
	if(item->message.category[0])
		(void)snprintf(meta,sizeof(meta),"%s",item->message.category);
	if(item->message.hint[0])
		(void)snprintf(meta+strlen(meta),sizeof(meta)-strlen(meta),"%s%s",
			meta[0]?" | ":"",item->message.hint);
	if(notification_draw_text(&output->canvas,&metadata,meta,theme.muted)<0)return -1;
	default_action=notification_default_action(
		item->message.actions,item->message.action_count
	);
	visible_actions=item->message.action_count-(default_action!=NOTIFICATION_ACTION_NONE);
	output->item_rects[slot]=*card,output->close_rects[slot]=close;
	output->item_ids[slot]=item->id,output->default_actions[slot]=default_action;
	if(visible_actions){
		uint32_t gaps=(visible_actions-1U)*6U;
		uint32_t available=card->width>24U?card->width-24U:0;
		uint32_t button_width=available>gaps?
			(available-gaps)/visible_actions:0;
		uint32_t visible_index=0;
		if(!button_width){errno=ENOSPC;return -1;}
		for(uint32_t index=0;index<item->message.action_count;index++){
			if(index==default_action)continue;
			gui_rect button={
				card->x+12+(int32_t)(visible_index*(button_width+6U)),
				card->y+(int32_t)card->height-28,
				button_width,22,
			};
			if(gui_canvas_fill_rect(
				&output->canvas,&button,theme.surface_alt
			)<0||gui_canvas_stroke_rect(
				&output->canvas,&button,1,theme.border
			)<0||notification_draw_text(
				&output->canvas,&button,item->message.actions[index].label,
				theme.foreground
			)<0)return -1;
			output->action_rects[slot][index]=button;
			output->action_targets[slot][index]=(notification_action_target){
				.daemon=daemon,
				.id=item->id,
				.index=index,
			};
			visible_index++;
		}
	}
	return 0;
}

int notification_output_render(notification_daemon*daemon,notification_output*output){
	size_t total=notification_output_items(daemon,output->index),visible,start,matched=0,slot=0;
	uint32_t width,height;
	int64_t x,y;
	gui_rect damage;
	int saved;
	if(!total){errno=ENOENT;return -1;}
	if(!output->active&&notification_output_open(daemon,output,total)<0)return -1;
	if(notification_output_resize(output,total)<0)return -1;
	notification_output_geometry(output,total,&width,&height,&x,&y,&visible);
	(void)width,(void)height,(void)x,(void)y;
	start=total-visible;
	output->item_count=0;
	memset(output->item_rects,0,sizeof(output->item_rects));
	memset(output->close_rects,0,sizeof(output->close_rects));
	memset(output->action_rects,0,sizeof(output->action_rects));
	memset(output->item_ids,0,sizeof(output->item_ids));
	memset(output->action_targets,0,sizeof(output->action_targets));
	for(size_t index=0;index<NOTIFICATION_QUEUE_MAX;index++)
		output->default_actions[index]=NOTIFICATION_ACTION_NONE;
	if(gui_canvas_clear(&output->canvas,GUI_COLOR_TRANSPARENT)<0)return -1;
	for(size_t index=0;index<daemon->model.count;index++){
		const notification_item*item=&daemon->model.items[index];
		gui_rect card;
		if(item->message.output!=output->index)continue;
		if(matched++<start)continue;
		card=(gui_rect){0,(int32_t)(slot*(NOTIFICATION_CARD_HEIGHT+NOTIFICATION_WINDOW_GAP)),
			output->canvas.width,NOTIFICATION_CARD_HEIGHT};
		if(card.y+(int64_t)card.height>output->canvas.height)card.height=output->canvas.height-(uint32_t)card.y;
		if(notification_draw_card(daemon,output,item,&card,slot)<0)return -1;
		slot++;
	}
	output->item_count=slot;
	if(notification_accessibility_publish(
		&output->accessibility,daemon,output
	)<0)return -1;
	if(!gui_canvas_take_damage(&output->canvas,&damage))return 0;
	if(gui_window_client_damage(&output->window,&damage,++output->cookie)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(&output->canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	if(gui_window_client_present(&output->window,false,output->cookie,NULL)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(&output->canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	if(output->window.caps.features&WINDOW_FEATURE_RESTACK)
		if(gui_window_client_restack(&output->window,WINDOW_RESTACK_RAISE,++output->cookie)<0)return -1;
	return 1;
}

static uint32_t notification_output_hit(
	const notification_output*output,int64_t x,int64_t y,uint32_t*action_index
){
	if(action_index)*action_index=NOTIFICATION_ACTION_NONE;
	if(x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX)return NOTIFICATION_ID_NONE;
	for(size_t index=0;index<output->item_count;index++)
		if(gui_rect_contains(&output->close_rects[index],(gui_point){(int32_t)x,(int32_t)y}))
			return output->item_ids[index];
	for(size_t slot=0;slot<output->item_count;slot++)
		for(uint32_t index=0;index<NOTIFICATION_ACTION_MAX;index++)
			if(output->action_targets[slot][index].id&&gui_rect_contains(
				&output->action_rects[slot][index],(gui_point){(int32_t)x,(int32_t)y}
			)){
				if(action_index)*action_index=index;
				return output->action_targets[slot][index].id;
			}
	for(size_t slot=0;slot<output->item_count;slot++)
		if(output->default_actions[slot]!=NOTIFICATION_ACTION_NONE&&gui_rect_contains(
			&output->item_rects[slot],(gui_point){(int32_t)x,(int32_t)y}
		)){
			if(action_index)*action_index=output->default_actions[slot];
			return output->item_ids[slot];
		}
	return NOTIFICATION_ID_NONE;
}

bool notification_output_pending(const notification_output*output){
	return output->active&&gui_window_client_has_events(&output->window);
}

int notification_output_poll(
	notification_daemon*daemon,notification_output*output
){
	struct window_event event;
	int result;
	if(!daemon||!output){errno=EINVAL;return -1;}
	if(output->active&&output->window.mapping_stale){
		if(gui_window_client_remap(&output->window)<0||
			notification_canvas_setup(output)<0||
			notification_output_render(daemon,output)<0)return -1;
		if(output->window.mapping_stale)return 0;
	}
	while((result=gui_window_client_next_event(&output->window,&event))>0)
		if(notification_output_handle(daemon,output,&event)<0)return -1;
	return result<0&&errno!=EAGAIN?-1:0;
}

int notification_output_handle(
	notification_daemon*daemon,notification_output*output,
	const struct window_event*event
){
	uint32_t hit,hit_action;
	if(!daemon||!output||!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if((event->flags&WINDOW_EVENT_HAS_TARGET)&&event->window_id!=output->window.info.id)return 0;
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)
		return notification_accessibility_handle_event(
			&output->accessibility,daemon,output,event
		);
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		output->pressed_id=NOTIFICATION_ID_NONE;
		output->pressed_action=NOTIFICATION_ACTION_NONE;
		output->touch_active=false;
	}
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:
		if(!gui_window_client_event_replaces_buffer(&output->window,event))return 0;
		if(gui_window_client_remap(&output->window)<0||notification_canvas_setup(output)<0)return -1;
		return notification_output_render(daemon,output);
	case WINDOW_EVENT_DESTROYED:
		return notification_output_disconnect(daemon,output);
	case WINDOW_EVENT_POINTER_BUTTON:
		if(event->input.input_code!=BTN_LEFT)return 0;
		hit=notification_output_hit(
			output,event->input.local_x,event->input.local_y,&hit_action
		);
		if(event->input.input_value){
			output->pressed_id=hit,output->pressed_action=hit_action;
			return hit?1:0;
		}
		if(hit&&hit==output->pressed_id&&hit_action==output->pressed_action){
			output->pressed_id=NOTIFICATION_ID_NONE;
			output->pressed_action=NOTIFICATION_ACTION_NONE;
			if(hit_action!=NOTIFICATION_ACTION_NONE)
				return notification_daemon_activate(daemon,hit,hit_action);
			if(notification_model_dismiss(&daemon->model,hit)<0)return -1;
			daemon->dirty=true;
			return 1;
		}
		output->pressed_id=NOTIFICATION_ID_NONE,output->pressed_action=NOTIFICATION_ACTION_NONE;
		return 0;
	case WINDOW_EVENT_POINTER_CANCEL:
		output->pressed_id=NOTIFICATION_ID_NONE,output->pressed_action=NOTIFICATION_ACTION_NONE;
		return 1;
	case WINDOW_EVENT_TOUCH_DOWN:
		hit=notification_output_hit(
			output,event->input.local_x,event->input.local_y,&hit_action
		);
		if(output->touch_active||!hit)return 0;
		output->touch_active=true,output->touch_slot=event->input.slot;
		output->pressed_id=hit,output->pressed_action=hit_action;
		return hit?1:0;
	case WINDOW_EVENT_TOUCH_UP:
		if(!output->touch_active||output->touch_slot!=event->input.slot)return 0;
		hit=notification_output_hit(
			output,event->input.local_x,event->input.local_y,&hit_action
		);
		output->touch_active=false;
		if(hit&&hit==output->pressed_id&&hit_action==output->pressed_action){
			output->pressed_id=NOTIFICATION_ID_NONE;
			output->pressed_action=NOTIFICATION_ACTION_NONE;
			if(hit_action!=NOTIFICATION_ACTION_NONE)
				return notification_daemon_activate(daemon,hit,hit_action);
			if(notification_model_dismiss(&daemon->model,hit)<0)return -1;
			daemon->dirty=true;
			return 1;
		}
		output->pressed_id=NOTIFICATION_ID_NONE,output->pressed_action=NOTIFICATION_ACTION_NONE;
		return 0;
	case WINDOW_EVENT_TOUCH_CANCEL:
		if(!output->touch_active||output->touch_slot!=event->input.slot)return 0;
		output->touch_active=false,output->pressed_id=NOTIFICATION_ID_NONE;
		output->pressed_action=NOTIFICATION_ACTION_NONE;
		return 1;
	default:return 0;
	}
}

static int notification_output_destroy(notification_output*output){
	int saved=0;
	if(output->window.created&&gui_window_client_destroy(&output->window)<0)saved=errno;
	if(gui_window_client_close(&output->window)<0&&!saved)saved=errno;
	output->active=false,output->item_count=0,output->pressed_id=NOTIFICATION_ID_NONE;
	output->pressed_action=NOTIFICATION_ACTION_NONE;
	output->touch_active=false;
	if(saved){errno=saved;return -1;}
	return 0;
}

int notification_output_disconnect(
	notification_daemon*daemon,notification_output*output
){
	int saved=0;
	if(!daemon||!output){errno=EINVAL;return -1;}
	if(gui_window_client_close(&output->window)<0)saved=errno;
	output->active=false,output->item_count=0,output->pressed_id=NOTIFICATION_ID_NONE;
	output->pressed_action=NOTIFICATION_ACTION_NONE;
	output->touch_active=false;
	for(size_t index=daemon->model.count;index>0;index--)
		if(daemon->model.items[index-1].message.output==output->index)
			(void)notification_model_dismiss(&daemon->model,daemon->model.items[index-1].id);
	daemon->dirty=true;
	if(saved){errno=saved;return -1;}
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
