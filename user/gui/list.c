/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/list.h>
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>

static int gui_list_content_height(const gui_list*list,uint64_t*height){
	if(!list||!height||!list->row_height){errno=EINVAL;return -1;}
	if(list->count>UINT64_MAX/list->row_height){errno=EOVERFLOW;return -1;}
	*height=(uint64_t)list->count*list->row_height;
	return 0;
}

bool gui_list_item_available(const gui_list_item*item){
	return item&&!(item->flags&(GUI_LIST_ITEM_DISABLED|GUI_LIST_ITEM_SEPARATOR));
}

static int gui_list_validate_item(const gui_list_item*item){
	if(!item||(!item->label&&item->label_length)||(!item->detail&&item->detail_length)){
		errno=EINVAL;
		return -1;
	}
	return 0;
}

int gui_list_get_item(
	const gui_list*list,size_t index,gui_list_item*item
){
	if(!list||!item||index>=list->count){errno=EINVAL;return -1;}
	if(list->source){
		*item=(gui_list_item){0};
		if(list->source(index,item,list->source_opaque)<0)return -1;
	}else{
		if(!list->items){errno=EINVAL;return -1;}
		*item=list->items[index];
	}
	return gui_list_validate_item(item);
}

static int gui_list_init_common(
	gui_list*list,const gui_list_item*items,size_t count,uint32_t row_height,
	gui_list_item_source source,void*opaque
){
	uint64_t height;
	if(!list||(!items&&!source&&count)||!row_height||row_height>INT32_MAX){errno=EINVAL;return -1;}
	if(count>UINT64_MAX/row_height){errno=EOVERFLOW;return -1;}
	*list=(gui_list){
		.items=items,
		.count=count,
		.selected=GUI_LIST_NO_INDEX,
		.hovered=GUI_LIST_NO_INDEX,
		.row_height=row_height,
		.source=source,
		.source_opaque=opaque,
		.pressed_index=GUI_LIST_NO_INDEX,
	};
	if(gui_list_content_height(list,&height)<0)return -1;
	return gui_scroll_set_extents(&list->scroll,0,height,0,0);
}

int gui_list_init(
	gui_list*list,const gui_list_item*items,size_t count,uint32_t row_height
){
	return gui_list_init_common(list,items,count,row_height,NULL,NULL);
}

int gui_list_init_virtual(
	gui_list*list,size_t count,uint32_t row_height,
	gui_list_item_source source,void*opaque
){
	if(!source){errno=EINVAL;return -1;}
	return gui_list_init_common(list,NULL,count,row_height,source,opaque);
}

static int gui_list_set_model(
	gui_list*list,const gui_list_item*items,size_t count,
	gui_list_item_source source,void*opaque
){
	uint64_t height;
	gui_list_item item;
	bool selected_valid=false;
	if(!list||(!items&&!source&&count)){errno=EINVAL;return -1;}
	if(!list->row_height||count>UINT64_MAX/list->row_height){errno=EOVERFLOW;return -1;}
	if(list->selected<count){
		gui_list probe=*list;
		probe.items=items,probe.count=count,probe.source=source,probe.source_opaque=opaque;
		if(gui_list_get_item(&probe,list->selected,&item)<0)return -1;
		selected_valid=gui_list_item_available(&item);
	}
	list->items=items,list->count=count,list->source=source,list->source_opaque=opaque;
	if(!selected_valid)list->selected=GUI_LIST_NO_INDEX;
	list->hovered=GUI_LIST_NO_INDEX,list->pressed_index=GUI_LIST_NO_INDEX;
	list->pointer_pressed=false,list->touch_active=false;
	if(gui_list_content_height(list,&height)<0)return -1;
	return gui_scroll_set_extents(
		&list->scroll,list->scroll.content_width,height,
		list->scroll.viewport_width,list->scroll.viewport_height
	);
}

int gui_list_set_items(gui_list*list,const gui_list_item*items,size_t count){
	return gui_list_set_model(list,items,count,NULL,NULL);
}

int gui_list_set_source(
	gui_list*list,size_t count,gui_list_item_source source,void*opaque
){
	if(!source){errno=EINVAL;return -1;}
	return gui_list_set_model(list,NULL,count,source,opaque);
}

int gui_list_set_viewport(gui_list*list,uint64_t width,uint64_t height){
	uint64_t content_height;
	if(gui_list_content_height(list,&content_height)<0)return -1;
	return gui_scroll_set_extents(&list->scroll,width,content_height,width,height);
}

int gui_list_select(gui_list*list,size_t index){
	gui_list_item item;
	if(!list||index>=list->count){errno=EINVAL;return -1;}
	if(gui_list_get_item(list,index,&item)<0)return -1;
	if(!gui_list_item_available(&item)){errno=EACCES;return -1;}
	if(list->selected==index)return 0;
	list->selected=index;
	return gui_list_reveal_selection(list)<0?-1:1;
}

static int gui_list_find_forward(
	const gui_list*list,size_t start,size_t steps,size_t*found
){
	size_t index=start;
	gui_list_item item;
	while(index<list->count){
		if(gui_list_get_item(list,index,&item)<0)return -1;
		if(gui_list_item_available(&item)&&!--steps){*found=index;return 0;}
		index++;
	}
	*found=GUI_LIST_NO_INDEX;
	return 0;
}

static int gui_list_find_backward(
	const gui_list*list,size_t start,size_t steps,size_t*found
){
	size_t index=start;
	gui_list_item item;
	while(index){
		index--;
		if(gui_list_get_item(list,index,&item)<0)return -1;
		if(gui_list_item_available(&item)&&!--steps){*found=index;return 0;}
	}
	*found=GUI_LIST_NO_INDEX;
	return 0;
}

int gui_list_move_selection(gui_list*list,gui_list_move move){
	size_t target=GUI_LIST_NO_INDEX,steps=1,start;
	uint64_t page;
	int result;
	if(!list||move>GUI_LIST_MOVE_PAGE_DOWN){errno=EINVAL;return -1;}
	if(!list->count)return 0;
	if(move==GUI_LIST_MOVE_PAGE_UP||move==GUI_LIST_MOVE_PAGE_DOWN){
		page=list->scroll.viewport_height/list->row_height;
		steps=page>SIZE_MAX?SIZE_MAX:(size_t)page;
		if(!steps)steps=1;
	}
	switch(move){
	case GUI_LIST_MOVE_FIRST:result=gui_list_find_forward(list,0,1,&target);break;
	case GUI_LIST_MOVE_PREVIOUS:
	case GUI_LIST_MOVE_PAGE_UP:
		start=list->selected==GUI_LIST_NO_INDEX?list->count:list->selected;
		result=gui_list_find_backward(list,start,steps,&target);
		if(result==0&&target==GUI_LIST_NO_INDEX&&steps>1)
			result=gui_list_find_forward(list,0,1,&target);
		break;
	case GUI_LIST_MOVE_NEXT:
	case GUI_LIST_MOVE_PAGE_DOWN:
		if(list->selected==GUI_LIST_NO_INDEX)start=0;
		else if(list->selected==SIZE_MAX-1)start=list->count;
		else start=list->selected+1;
		result=gui_list_find_forward(list,start,steps,&target);
		if(result==0&&target==GUI_LIST_NO_INDEX&&steps>1)
			result=gui_list_find_backward(list,list->count,1,&target);
		break;
	case GUI_LIST_MOVE_LAST:result=gui_list_find_backward(list,list->count,1,&target);break;
	default:errno=EINVAL;return -1;
	}
	if(result<0)return -1;
	if(target==GUI_LIST_NO_INDEX||target==list->selected)return 0;
	list->selected=target;
	return gui_list_reveal_selection(list)<0?-1:1;
}

int gui_list_reveal_selection(gui_list*list){
	gui_scroll_rect row;
	if(!list){errno=EINVAL;return -1;}
	if(list->selected==GUI_LIST_NO_INDEX)return 0;
	if(list->selected>=list->count){errno=ERANGE;return -1;}
	if(list->selected>UINT64_MAX/list->row_height){errno=EOVERFLOW;return -1;}
	row=(gui_scroll_rect){
		.x=0,
		.y=(uint64_t)list->selected*list->row_height,
		.width=list->scroll.viewport_width,
		.height=list->row_height,
	};
	return gui_scroll_reveal(&list->scroll,&row);
}

int gui_list_index_at(
	const gui_list*list,const gui_rect*frame,gui_point point,size_t*index
){
	uint64_t local,found;
	if(!list||!frame||!index||!list->row_height){errno=EINVAL;return -1;}
	if(!gui_rect_contains(frame,point))return 0;
	local=(uint64_t)((int64_t)point.y-frame->y);
	if(local>UINT64_MAX-list->scroll.offset_y)return 0;
	found=(local+list->scroll.offset_y)/list->row_height;
	if(found>=list->count||found>SIZE_MAX)return 0;
	*index=(size_t)found;
	return 1;
}

int gui_list_set_hover(gui_list*list,const gui_rect*frame,gui_point point){
	size_t index=GUI_LIST_NO_INDEX,old;
	gui_list_item item;
	int found;
	if(!list){errno=EINVAL;return -1;}
	old=list->hovered;
	if((found=gui_list_index_at(list,frame,point,&index))<0)return -1;
	if(found&&gui_list_get_item(list,index,&item)<0)return -1;
	list->hovered=found&&gui_list_item_available(&item)?index:GUI_LIST_NO_INDEX;
	return old!=list->hovered;
}

int gui_list_visible_range(
	const gui_list*list,size_t*first,size_t*last
){
	uint64_t start,end;
	if(!list||!first||!last||!list->row_height){errno=EINVAL;return -1;}
	start=list->scroll.offset_y/list->row_height;
	if(start>=list->count){*first=*last=list->count;return 0;}
	end=list->scroll.offset_y+list->scroll.viewport_height;
	if(end<list->scroll.offset_y)end=UINT64_MAX;
	end=end/list->row_height+(end%list->row_height!=0);
	if(end>list->count)end=list->count;
	*first=(size_t)start,*last=(size_t)end;
	return 0;
}

static int gui_list_event_key(gui_list*list,uint32_t key){
	switch(key){
	case KEY_HOME:return gui_list_move_selection(list,GUI_LIST_MOVE_FIRST);
	case KEY_END:return gui_list_move_selection(list,GUI_LIST_MOVE_LAST);
	case KEY_UP:return gui_list_move_selection(list,GUI_LIST_MOVE_PREVIOUS);
	case KEY_DOWN:return gui_list_move_selection(list,GUI_LIST_MOVE_NEXT);
	case KEY_PAGEUP:return gui_list_move_selection(list,GUI_LIST_MOVE_PAGE_UP);
	case KEY_PAGEDOWN:return gui_list_move_selection(list,GUI_LIST_MOVE_PAGE_DOWN);
	case KEY_ENTER:
	case KEY_KPENTER:
	case KEY_SPACE:
		if(list->selected==GUI_LIST_NO_INDEX)return 0;
		return gui_list_activate(list,list->selected);
	default:return 0;
	}
}

void gui_list_cancel_input(gui_list*list){
	if(!list)return;
	list->pointer_pressed=false,list->touch_active=false;
	list->pressed_index=GUI_LIST_NO_INDEX;
}

int gui_list_handle_event(
	gui_list*list,const gui_rect*frame,const gui_input_event*event
){
	size_t index=GUI_LIST_NO_INDEX;
	gui_list_item item;
	int found,result=0;
	if(!list||!frame||!event){errno=EINVAL;return -1;}
	switch(event->type){
	case GUI_INPUT_POINTER_MOVE:
		return gui_list_set_hover(list,frame,event->position);
	case GUI_INPUT_POINTER_DOWN:
		if(!event->primary)return 0;
		found=gui_list_index_at(list,frame,event->position,&index);
		if(found<=0)return found;
		if(gui_list_get_item(list,index,&item)<0)return -1;
		if(!gui_list_item_available(&item))return 0;
		result=gui_list_select(list,index);
		if(result<0)return -1;
		list->pointer_pressed=true,list->pressed_index=index;
		return result?:1;
	case GUI_INPUT_POINTER_UP:
		if(!event->primary||!list->pointer_pressed)return 0;
		list->pointer_pressed=false;
		found=gui_list_index_at(list,frame,event->position,&index);
		if(found<0)return -1;
		if(!found||index!=list->pressed_index){
			list->pressed_index=GUI_LIST_NO_INDEX;
			return 1;
		}
		list->pressed_index=GUI_LIST_NO_INDEX;
		result=gui_list_activate(list,index);
		return result<0?-1:1;
	case GUI_INPUT_TOUCH_DOWN:
		if(list->touch_active)return 0;
		found=gui_list_index_at(list,frame,event->position,&index);
		if(found<=0)return found;
		if(gui_list_get_item(list,index,&item)<0)return -1;
		if(!gui_list_item_available(&item))return 0;
		result=gui_list_select(list,index);
		if(result<0)return -1;
		list->touch_active=true,list->touch_slot=event->touch_slot,list->pressed_index=index;
		return result?:1;
	case GUI_INPUT_TOUCH_MOVE:
		if(!list->touch_active||event->touch_slot!=list->touch_slot)return 0;
		return gui_list_set_hover(list,frame,event->position);
	case GUI_INPUT_TOUCH_UP:
		if(!list->touch_active||event->touch_slot!=list->touch_slot)return 0;
		list->touch_active=false;
		found=gui_list_index_at(list,frame,event->position,&index);
		if(found<0)return -1;
		if(!found||index!=list->pressed_index){
			list->pressed_index=GUI_LIST_NO_INDEX;
			return 1;
		}
		list->pressed_index=GUI_LIST_NO_INDEX;
		result=gui_list_activate(list,index);
		return result<0?-1:1;
	case GUI_INPUT_TOUCH_CANCEL:
		if(!list->touch_active||event->touch_slot!=list->touch_slot)return 0;
		gui_list_cancel_input(list);
		return 1;
	case GUI_INPUT_KEY:
		if(!event->pressed)return 0;
		return gui_list_event_key(list,event->key);
	case GUI_INPUT_SCROLL:{
		uint64_t old_x=list->scroll.offset_x,old_y=list->scroll.offset_y;
		if(gui_scroll_by(&list->scroll,event->delta_x,event->delta_y)<0)return -1;
		return old_x!=list->scroll.offset_x||old_y!=list->scroll.offset_y;
	}
	default:errno=EINVAL;return -1;
	}
}

int gui_list_activate(gui_list*list,size_t index){
	gui_list_item item;
	if(!list||index>=list->count){errno=EINVAL;return -1;}
	if(gui_list_get_item(list,index,&item)<0)return -1;
	if(!gui_list_item_available(&item))return 0;
	list->selected=index;
	if(gui_list_reveal_selection(list)<0)return -1;
	if(list->action)list->action(list,index,&item,list->opaque);
	return 1;
}

static int gui_list_draw_check(
	gui_canvas*canvas,const gui_rect*row,const gui_theme*theme
){
	int32_t left=row->x+(int32_t)theme->padding;
	int32_t center=row->y+(int32_t)(row->height/2);
	if(gui_canvas_draw_line(canvas,(gui_point){left,center},
		(gui_point){left+3,center+3},theme->accent)<0)return -1;
	return gui_canvas_draw_line(canvas,(gui_point){left+3,center+3},
		(gui_point){left+8,center-3},theme->accent);
}

static int gui_list_draw_text(
	gui_canvas*canvas,const gui_list_item*item,const gui_rect*row,
	const gui_font*font,const gui_theme*theme,gui_color color
){
	gui_rect saved,label_clip,clipped;
	gui_size detail_size={0};
	gui_point label_origin,detail_origin;
	int64_t detail_x,label_right;
	int result;
	int32_t text_y=row->y+(int32_t)(row->height>font->glyph_height?
		(row->height-font->glyph_height)/2:0);
	uint32_t mark_width=(item->flags&GUI_LIST_ITEM_CHECKED)?12:0;
	label_origin=(gui_point){row->x+(int32_t)theme->padding+(int32_t)mark_width,text_y};
	if(item->detail&&item->detail_length){
		if(gui_font_measure(font,item->detail,item->detail_length,&detail_size)<0)return -1;
		detail_x=(int64_t)row->x+row->width-theme->padding-detail_size.width;
		if(detail_x<(int64_t)row->x+theme->padding)detail_x=(int64_t)row->x+theme->padding;
		if(detail_x>INT32_MAX)detail_x=INT32_MAX;
		detail_origin=(gui_point){(int32_t)detail_x,text_y};
		label_right=detail_x-theme->spacing;
	}else label_right=(int64_t)row->x+row->width-theme->padding;
	if(item->label&&item->label_length&&label_right>label_origin.x){
		uint64_t width=(uint64_t)(label_right-label_origin.x);
		label_clip=(gui_rect){label_origin.x,row->y,width>UINT32_MAX?UINT32_MAX:(uint32_t)width,row->height};
		if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
		if(gui_rect_intersect(&saved,&label_clip,&clipped)){
			if(gui_canvas_set_clip(canvas,&clipped)<0)return -1;
			result=gui_font_draw(canvas,label_origin,font,item->label,item->label_length,
				color,GUI_COLOR_TRANSPARENT);
			if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
			if(result<0)return -1;
		}
	}
	if(!item->detail||!item->detail_length)return 0;
	return gui_font_draw(canvas,detail_origin,font,item->detail,item->detail_length,color,GUI_COLOR_TRANSPARENT);
}

static int gui_list_draw_row(
	gui_canvas*canvas,const gui_list*list,size_t index,const gui_rect*row,
	const gui_font*font,const gui_theme*theme
){
	gui_list_item item;
	gui_color background=theme->surface,color=theme->foreground;
	if(gui_list_get_item(list,index,&item)<0)return -1;
	if(item.flags&GUI_LIST_ITEM_SEPARATOR){
		gui_rect line={row->x+(int32_t)theme->padding,row->y+(int32_t)(row->height/2),
			row->width>theme->padding*2?row->width-theme->padding*2:0,theme->border_width?:1};
		return gui_canvas_fill_rect(canvas,&line,theme->border);
	}
	if(index==list->selected)background=theme->accent,color=theme->accent_text;
	else if(index==list->hovered)background=theme->surface_alt;
	if(item.flags&GUI_LIST_ITEM_DISABLED)color=theme->muted;
	if(gui_canvas_fill_rect(canvas,row,background)<0)return -1;
	if(item.flags&GUI_LIST_ITEM_CHECKED)
		if(gui_list_draw_check(canvas,row,theme)<0)return -1;
	return gui_list_draw_text(canvas,&item,row,font,theme,color);
}

int gui_list_draw(
	gui_canvas*canvas,gui_list*list,const gui_rect*frame,
	const gui_font*font,const gui_theme*theme
){
	gui_rect saved,clip;
	size_t first,last;
	uint64_t content_start,content_end,remainder,row_first,row_last;
	int64_t y,bottom;
	int result=0;
	if(!gui_canvas_valid(canvas)||!list||!frame||!theme||!list->row_height){errno=EINVAL;return -1;}
	font=font?:gui_font_builtin();
	if((!font->glyph&&!font->rasterize)||!font->glyph_width||!font->glyph_height||!font->advance){errno=EINVAL;return -1;}
	if(gui_list_set_viewport(list,frame->width,frame->height)<0)return -1;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	if(gui_canvas_fill_rect(canvas,frame,theme->surface)<0){result=-1;goto out;}
	content_start=(uint64_t)((int64_t)clip.y-frame->y);
	if(content_start>UINT64_MAX-list->scroll.offset_y)content_start=UINT64_MAX;
	else content_start+=list->scroll.offset_y;
	content_end=clip.height>UINT64_MAX-content_start?UINT64_MAX:content_start+clip.height;
	row_first=content_start/list->row_height;
	row_last=content_end/list->row_height+(content_end%list->row_height!=0);
	if(row_first>list->count)row_first=list->count;
	if(row_last>list->count)row_last=list->count;
	first=(size_t)row_first,last=(size_t)row_last;
	remainder=content_start%list->row_height;
	y=(int64_t)clip.y-(int64_t)remainder;
	bottom=(int64_t)clip.y+clip.height;
	for(size_t index=first;index<last&&y<bottom;index++,y+=list->row_height){
		gui_rect row,row_clip;
		if(y>INT32_MAX||y<INT32_MIN)continue;
		row=(gui_rect){frame->x,(int32_t)y,frame->width,list->row_height};
		if(!gui_rect_intersect(&clip,&row,&row_clip))continue;
		if(gui_canvas_set_clip(canvas,&row_clip)<0){result=-1;break;}
		if(gui_list_draw_row(canvas,list,index,&row,font,theme)<0){result=-1;break;}
		if(gui_canvas_set_clip(canvas,&clip)<0){result=-1;break;}
	}
out:
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}
