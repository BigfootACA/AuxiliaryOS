/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/menu.h>
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>

static int gui_menu_measure_width(
	const gui_menu*menu,const gui_font*font,const gui_theme*theme,uint32_t*width
){
	uint64_t maximum=0;
	if(!menu||!font||!theme||!width){errno=EINVAL;return -1;}
	if(menu->list.source){*width=menu->minimum_width?:1;return 0;}
	for(size_t index=0;index<menu->list.count;index++){
		gui_menu_item item;
		gui_size label={0},detail={0};
		uint64_t current;
		if(gui_list_get_item(&menu->list,index,&item)<0)return -1;
		if(item.label_length&&gui_font_measure(font,item.label,item.label_length,&label)<0)return -1;
		if(item.detail_length&&gui_font_measure(font,item.detail,item.detail_length,&detail)<0)return -1;
		current=theme->padding*2ULL+(item.flags&GUI_MENU_ITEM_CHECKED?12:0)+label.width;
		if(item.detail_length){
			if(current>UINT64_MAX-theme->spacing-detail.width){errno=EOVERFLOW;return -1;}
			current+=theme->spacing+detail.width;
		}
		if(current>maximum)maximum=current;
	}
	if(maximum<menu->minimum_width)maximum=menu->minimum_width;
	if(maximum>UINT32_MAX)maximum=UINT32_MAX;
	*width=(uint32_t)maximum;
	return 0;
}

static int gui_menu_layout_frame(
	gui_menu*menu,const gui_rect*anchor,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
){
	uint32_t width,height;
	uint64_t wanted_height;
	int64_t x,y,right,bottom;
	if(!menu||!anchor||!bounds||!font||!theme||gui_rect_empty(bounds)){
		errno=EINVAL;
		return -1;
	}
	if(!menu->row_height||menu->row_height>INT32_MAX){errno=EINVAL;return -1;}
	if(gui_menu_measure_width(menu,font,theme,&width)<0)return -1;
	if(menu->list.count>UINT64_MAX/menu->row_height){errno=EOVERFLOW;return -1;}
	wanted_height=(uint64_t)menu->list.count*menu->row_height;
	if(!wanted_height)wanted_height=menu->row_height;
	if(width>bounds->width)width=bounds->width;
	height=wanted_height>bounds->height?bounds->height:(uint32_t)wanted_height;
	x=anchor->x,y=(int64_t)anchor->y+anchor->height;
	right=(int64_t)bounds->x+bounds->width,bottom=(int64_t)bounds->y+bounds->height;
	if(x+(int64_t)width>right)x=right-width;
	if(x<bounds->x)x=bounds->x;
	if(y+(int64_t)height>bottom)y=(int64_t)anchor->y-height;
	if(y<bounds->y)y=bounds->y;
	if(x<INT32_MIN||x>INT32_MAX||y<INT32_MIN||y>INT32_MAX){errno=EOVERFLOW;return -1;}
	menu->anchor=*anchor,menu->bounds=*bounds;
	menu->frame=(gui_rect){(int32_t)x,(int32_t)y,width,height};
	return gui_list_set_viewport(&menu->list,width,height);
}

static void gui_menu_list_action(
	gui_list*list,size_t index,const gui_list_item*item,void*opaque
){
	gui_menu*menu=opaque;
	if(!menu)return;
	menu->open=false,menu->pointer_pressed=false,menu->touch_active=false;
	gui_list_cancel_input(list);
	if(menu->action)menu->action(menu,index,item,GUI_MENU_ACTIVATED,menu->opaque);
}

int gui_menu_init(
	gui_menu*menu,const gui_menu_item*items,size_t count,uint32_t row_height
){
	if(!menu){errno=EINVAL;return -1;}
	if(gui_list_init(&menu->list,items,count,row_height)<0)return -1;
	menu->anchor=(gui_rect){0},menu->bounds=(gui_rect){0},menu->frame=(gui_rect){0};
	menu->row_height=row_height,menu->minimum_width=96;
	menu->open=false,menu->dismiss_on_outside=true;
	menu->pointer_pressed=false,menu->touch_active=false;
	menu->action=NULL,menu->opaque=NULL;
	menu->list.action=gui_menu_list_action,menu->list.opaque=menu;
	return 0;
}

int gui_menu_init_virtual(
	gui_menu*menu,size_t count,uint32_t row_height,
	gui_menu_item_source source,void*opaque
){
	if(!menu||!source){errno=EINVAL;return -1;}
	if(gui_list_init_virtual(&menu->list,count,row_height,source,opaque)<0)return -1;
	menu->anchor=(gui_rect){0},menu->bounds=(gui_rect){0},menu->frame=(gui_rect){0};
	menu->row_height=row_height,menu->minimum_width=96;
	menu->open=false,menu->dismiss_on_outside=true;
	menu->pointer_pressed=false,menu->touch_active=false;
	menu->action=NULL,menu->opaque=NULL;
	menu->list.action=gui_menu_list_action,menu->list.opaque=menu;
	return 0;
}

int gui_menu_set_items(
	gui_menu*menu,const gui_menu_item*items,size_t count
){
	if(!menu){errno=EINVAL;return -1;}
	return gui_list_set_items(&menu->list,items,count);
}

int gui_menu_set_source(
	gui_menu*menu,size_t count,gui_menu_item_source source,void*opaque
){
	if(!menu){errno=EINVAL;return -1;}
	return gui_list_set_source(&menu->list,count,source,opaque);
}

int gui_menu_layout(
	gui_menu*menu,const gui_rect*anchor,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
){
	if(!menu||!anchor||!bounds||!theme){errno=EINVAL;return -1;}
	font=font?:gui_font_builtin();
	return gui_menu_layout_frame(menu,anchor,bounds,font,theme);
}

int gui_menu_open(
	gui_menu*menu,const gui_rect*anchor,const gui_rect*bounds,
	const gui_font*font,const gui_theme*theme
){
	if(!menu){errno=EINVAL;return -1;}
	if(gui_menu_layout(menu,anchor,bounds,font?:gui_font_builtin(),theme)<0)return -1;
	if(!menu->list.count){
		menu->open=false,menu->frame=(gui_rect){0};
		return 0;
	}
	menu->open=true,menu->pointer_pressed=false,menu->touch_active=false;
	menu->list.selected=GUI_LIST_NO_INDEX,menu->list.hovered=GUI_LIST_NO_INDEX;
	gui_list_cancel_input(&menu->list);
	return gui_list_move_selection(&menu->list,GUI_LIST_MOVE_FIRST)<0?-1:0;
}

int gui_menu_dismiss(gui_menu*menu,gui_menu_close_reason reason){
	if(!menu||reason<GUI_MENU_DISMISSED||reason>GUI_MENU_CANCELLED){errno=EINVAL;return -1;}
	if(!menu->open)return 0;
	menu->open=false,menu->pointer_pressed=false,menu->touch_active=false;
	gui_list_cancel_input(&menu->list);
	if(menu->action)menu->action(menu,GUI_MENU_NO_INDEX,NULL,reason,menu->opaque);
	return 1;
}

bool gui_menu_is_open(const gui_menu*menu){
	return menu&&menu->open;
}

size_t gui_menu_selected(const gui_menu*menu){
	return menu?menu->list.selected:GUI_MENU_NO_INDEX;
}

size_t gui_menu_hovered(const gui_menu*menu){
	return menu?menu->list.hovered:GUI_MENU_NO_INDEX;
}

int gui_menu_handle_event(gui_menu*menu,const gui_input_event*event){
	int result;
	bool outside;
	if(!menu||!event){errno=EINVAL;return -1;}
	if(!menu->open)return 0;
	if(event->type==GUI_INPUT_KEY){
		if(!event->pressed)return 0;
		if(event->key==KEY_ESC||event->key==KEY_BACK)
			return gui_menu_dismiss(menu,GUI_MENU_CANCELLED);
		return gui_list_handle_event(&menu->list,&menu->frame,event);
	}
	outside=!gui_rect_contains(&menu->frame,event->position);
	if((event->type==GUI_INPUT_POINTER_DOWN||event->type==GUI_INPUT_TOUCH_DOWN)&&outside&&
		menu->dismiss_on_outside)
		return gui_menu_dismiss(menu,GUI_MENU_DISMISSED);
	if(event->type==GUI_INPUT_TOUCH_CANCEL){
		if(!menu->touch_active||event->touch_slot!=menu->touch_slot)return 0;
		menu->touch_active=false;
		result=gui_list_handle_event(&menu->list,&menu->frame,event);
		return result?:1;
	}
	result=gui_list_handle_event(&menu->list,&menu->frame,event);
	menu->pointer_pressed=menu->list.pointer_pressed;
	if(event->type==GUI_INPUT_TOUCH_DOWN&&menu->list.touch_active)
		menu->touch_active=true,menu->touch_slot=event->touch_slot;
	if(event->type==GUI_INPUT_TOUCH_UP&&event->touch_slot==menu->touch_slot)
		menu->touch_active=false;
	return result;
}

int gui_menu_draw(
	gui_canvas*canvas,gui_menu*menu,const gui_font*font,const gui_theme*theme
){
	gui_rect saved,clip;
	int result;
	if(!gui_canvas_valid(canvas)||!menu||!theme){errno=EINVAL;return -1;}
	if(!menu->open)return 0;
	font=font?:gui_font_builtin();
	if(gui_rect_empty(&menu->frame))return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,&menu->frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	result=gui_list_draw(canvas,&menu->list,&menu->frame,font,theme);
	if(result==0)result=gui_canvas_stroke_rect(canvas,&menu->frame,theme->border_width,theme->border);
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
