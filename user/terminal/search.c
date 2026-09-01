/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"terminal-private.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdlib.h>
#include<string.h>
#include<gui/i18n.h>

static bool terminal_search_rect_contains(const gui_rect*rect,int64_t x,int64_t y){
	return rect->width&&rect->height&&x>=rect->x&&y>=rect->y&&
		(uint64_t)(x-rect->x)<rect->width&&(uint64_t)(y-rect->y)<rect->height;
}

void terminal_search_layout_build(
	const terminal_app*app,terminal_search_layout*layout
){
	uint32_t line_height,bar_height,buttons_width,button_width,label_width;
	uint32_t width,height,button_x;
	if(!layout)return;
	memset(layout,0,sizeof(*layout));
	if(!app||!app->font)return;
	width=app->canvas.width,height=app->canvas.height;
	line_height=(uint32_t)app->font->glyph_height+app->font->line_gap;
	bar_height=line_height+12U;
	if(bar_height>height)bar_height=height;
	layout->bar=(gui_rect){0,(int32_t)(height-bar_height),width,bar_height};
	buttons_width=bar_height>width/3U?width/3U:bar_height;
	buttons_width*=3U;
	button_width=buttons_width/3U;
	button_x=width-buttons_width;
	label_width=app->font->advance*5U+12U;
	if(label_width>(button_x/3U))label_width=button_x/3U;
	layout->field=(gui_rect){
		.x=(int32_t)label_width,
		.y=layout->bar.y+(bar_height>8U?4:0),
		.width=button_x-label_width,
		.height=bar_height>8U?bar_height-8U:bar_height,
	};
	layout->previous=(gui_rect){
		.x=(int32_t)button_x,
		.y=layout->bar.y,
		.width=button_width,
		.height=bar_height,
	};
	layout->next=layout->previous;
	layout->next.x+=(int32_t)button_width;
	layout->close=layout->next;
	layout->close.x+=(int32_t)button_width;
	layout->close.width=width-(uint32_t)layout->close.x;
}

static bool terminal_search_query_valid(const char*text,size_t length){
	size_t offset=0;
	while(offset<length){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(text+offset,length-offset,&used,&code)<0)return false;
		if(!code||code=='\r'||code=='\n')return false;
		offset+=used;
	}
	return true;
}

static bool terminal_search_match_at(
	const terminal_app*app,const gui_terminal_cell*line,size_t start,
	size_t*last
){
	size_t query=0,column=start,combining=0,matched=start;
	if(!app->search_length||start>=app->screen.columns||line[start].continuation)return false;
	while(query<app->search_length){
		const gui_terminal_cell*cell;
		size_t used;
		uint32_t actual,expected;
		if(column>=app->screen.columns||(cell=&line[column])->continuation)return false;
		if(gui_utf8_decode(
			app->search_query+query,app->search_length-query,&used,&expected
		)<0)return false;
		actual=combining?cell->combining[combining-1U]:cell->code?:' ';
		if(actual!=expected)return false;
		query+=used,matched=column,combining++;
		if(combining>cell->combining_count){
			combining=0,column++;
			while(column<app->screen.columns&&line[column].continuation)column++;
		}
	}
	*last=matched;
	return true;
}

static void terminal_search_reveal(terminal_app*app,uint64_t line){
	uint64_t top=app->history_sequence-app->view_offset;
	uint64_t bottom=top+app->screen.rows;
	size_t offset;
	if(line>=top&&line<bottom)return;
	if(line>=app->history_sequence)offset=0;
	else if(line<top)offset=(size_t)(app->history_sequence-line);
	else{
		uint64_t desired_top=line-(app->screen.rows-1U);
		offset=(size_t)(app->history_sequence-desired_top);
	}
	if(offset>app->history_count)offset=app->history_count;
	app->view_offset=offset;
}

static void terminal_search_select(
	terminal_app*app,uint64_t line,size_t first,size_t last
){
	app->search_match_first=(terminal_selection_point){line,first};
	app->search_match_last=(terminal_selection_point){line,last};
	app->selection_anchor=app->search_match_first;
	app->selection_focus=app->search_match_last;
	app->search_match_valid=true,app->search_not_found=false;
	app->selection_valid=true,app->selecting=false,app->touch_selecting=false;
	terminal_search_reveal(app,line);
	app->dirty=true;
}

static void terminal_search_clear_match(terminal_app*app){
	terminal_app_selection_cancel(app);
	app->search_match_valid=false,app->search_not_found=false;
}

static int terminal_search_find(terminal_app*app,bool previous){
	uint64_t oldest,line_count,total,current,start,position,line_offset;
	size_t column,last;
	if(!app->search_length){terminal_search_clear_match(app);return 0;}
	oldest=app->history_sequence-app->history_count;
	line_count=(uint64_t)app->history_count+app->screen.rows;
	if(!line_count||line_count>UINT64_MAX/app->screen.columns){errno=EOVERFLOW;return -1;}
	total=line_count*app->screen.columns;
	if(app->search_match_valid){
		current=(app->search_match_first.line-oldest)*app->screen.columns+
			app->search_match_first.column;
		start=previous?(current?current-1U:total-1U):(current+1U<total?current+1U:0);
	}else start=previous?total-1U:0;
	for(uint64_t step=0;step<total;step++){
		if(previous)
			position=start>=step?start-step:total-1U-(step-start-1U);
		else position=start+step<total?start+step:start+step-total;
		line_offset=position/app->screen.columns;
		column=(size_t)(position%app->screen.columns);
		const gui_terminal_cell*cells=terminal_line_at(app,oldest+line_offset);
		if(cells&&terminal_search_match_at(app,cells,column,&last)){
			terminal_search_select(app,oldest+line_offset,column,last);
			return 1;
		}
	}
	terminal_search_clear_match(app);
	app->search_not_found=true,app->dirty=true;
	return 0;
}

int terminal_app_search_begin(terminal_app*app){
	if(!app||!app->screen_cells){errno=EINVAL;return -1;}
	app->search_active=true,app->search_pointer_down=false;
	app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
	app->dirty=true;
	if(app->search_length){
		terminal_search_clear_match(app);
		return terminal_search_find(app,true)<0?-1:0;
	}
	return 0;
}

void terminal_app_search_close(terminal_app*app){
	if(!app)return;
	app->search_active=false,app->search_match_valid=false;
	app->search_pointer_down=false,app->search_pointer_touch=false;
	app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
	app->dirty=true;
}

int terminal_app_search_insert(
	terminal_app*app,const char*text,size_t length
){
	char*query;
	size_t required,capacity;
	if(!app||!app->search_active||(!text&&length)){errno=EINVAL;return -1;}
	if(!length)return 0;
	if(length>TERMINAL_SEARCH_LIMIT-app->search_length||
		!terminal_search_query_valid(text,length)){errno=EINVAL;return -1;}
	required=app->search_length+length+1U;
	if(required>app->search_capacity){
		capacity=app->search_capacity?:64U;
		while(capacity<required){
			if(capacity>TERMINAL_SEARCH_LIMIT/2U){capacity=TERMINAL_SEARCH_LIMIT+1U;break;}
			capacity*=2U;
		}
		if(!(query=realloc(app->search_query,capacity)))return -1;
		app->search_query=query,app->search_capacity=capacity;
	}
	memcpy(app->search_query+app->search_length,text,length);
	app->search_length+=length,app->search_query[app->search_length]=0;
	terminal_search_clear_match(app);
	return terminal_search_find(app,true)<0?-1:1;
}

int terminal_app_search_backspace(terminal_app*app){
	if(!app||!app->search_active){errno=EINVAL;return -1;}
	if(!app->search_length)return 0;
	do app->search_length--;while(
		app->search_length&&
		((uint8_t)app->search_query[app->search_length]&0xc0U)==0x80U
	);
	app->search_query[app->search_length]=0;
	terminal_search_clear_match(app);
	if(app->search_length&&terminal_search_find(app,true)<0)return -1;
	app->dirty=true;
	return 1;
}

int terminal_app_search_clear(terminal_app*app){
	if(!app||!app->search_active){errno=EINVAL;return -1;}
	if(!app->search_length)return 0;
	app->search_length=0;
	if(app->search_query)app->search_query[0]=0;
	terminal_search_clear_match(app);
	app->dirty=true;
	return 1;
}

int terminal_app_search_next(terminal_app*app,bool previous){
	if(!app||!app->search_active){errno=EINVAL;return -1;}
	return terminal_search_find(app,previous);
}

int terminal_app_search_refresh(terminal_app*app){
	const gui_terminal_cell*line;
	size_t last;
	uint64_t oldest,newest;
	if(!app||!app->screen_cells){errno=EINVAL;return -1;}
	if(!app->search_active||!app->search_length)return 0;
	oldest=app->history_sequence-app->history_count;
	newest=app->history_sequence+app->screen.rows-1U;
	if(app->search_match_valid&&app->search_match_first.line>=oldest&&
		app->search_match_first.line<=newest&&
		(line=terminal_line_at(app,app->search_match_first.line))&&
		terminal_search_match_at(app,line,app->search_match_first.column,&last)&&
		last==app->search_match_last.column){
		if(!terminal_selection_available(app)||
			app->selection_anchor.line!=app->search_match_first.line||
			app->selection_anchor.column!=app->search_match_first.column||
			app->selection_focus.line!=app->search_match_last.line||
			app->selection_focus.column!=app->search_match_last.column)
			terminal_search_select(
				app,app->search_match_first.line,
				app->search_match_first.column,app->search_match_last.column
			);
		return 0;
	}
	terminal_search_clear_match(app);
	return terminal_search_find(app,true)<0?-1:0;
}

static terminal_search_target terminal_search_target_at(
	const terminal_search_layout*layout,int64_t x,int64_t y
){
	if(terminal_search_rect_contains(&layout->previous,x,y))return TERMINAL_SEARCH_TARGET_PREVIOUS;
	if(terminal_search_rect_contains(&layout->next,x,y))return TERMINAL_SEARCH_TARGET_NEXT;
	if(terminal_search_rect_contains(&layout->close,x,y))return TERMINAL_SEARCH_TARGET_CLOSE;
	if(terminal_search_rect_contains(&layout->field,x,y))return TERMINAL_SEARCH_TARGET_FIELD;
	if(terminal_search_rect_contains(&layout->bar,x,y))return TERMINAL_SEARCH_TARGET_BAR;
	return TERMINAL_SEARCH_TARGET_NONE;
}

static int terminal_search_activate(terminal_app*app,terminal_search_target target){
	switch(target){
	case TERMINAL_SEARCH_TARGET_PREVIOUS:return terminal_app_search_next(app,true)<0?-1:0;
	case TERMINAL_SEARCH_TARGET_NEXT:return terminal_app_search_next(app,false)<0?-1:0;
	case TERMINAL_SEARCH_TARGET_CLOSE:terminal_app_search_close(app);return 0;
	default:return 0;
	}
}

int terminal_app_search_input(
	terminal_app*app,const struct window_event*event
){
	terminal_search_layout layout;
	terminal_search_target target;
	bool touch;
	if(!app||!event){errno=EINVAL;return -1;}
	if(!app->search_active)return 0;
	touch=event->type==WINDOW_EVENT_TOUCH_DOWN||event->type==WINDOW_EVENT_TOUCH_MOTION||
		event->type==WINDOW_EVENT_TOUCH_UP||event->type==WINDOW_EVENT_TOUCH_CANCEL;
	terminal_search_layout_build(app,&layout);
	if(event->type==WINDOW_EVENT_POINTER_CANCEL||event->type==WINDOW_EVENT_TOUCH_CANCEL){
		if(!app->search_pointer_down||app->search_pointer_touch!=touch||
			(touch&&app->search_pointer_slot!=event->input.slot))return 0;
		app->search_pointer_down=false,app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
		return 1;
	}
	target=terminal_search_target_at(&layout,event->input.local_x,event->input.local_y);
	if(event->type==WINDOW_EVENT_POINTER_BUTTON){
		if(event->input.input_code!=BTN_LEFT)return target!=TERMINAL_SEARCH_TARGET_NONE;
		if(event->input.input_value){
			if(target==TERMINAL_SEARCH_TARGET_NONE)return 0;
			app->search_pointer_down=true,app->search_pointer_touch=false;
			app->search_pointer_target=target;
			return 1;
		}
		if(!app->search_pointer_down||app->search_pointer_touch)return 0;
		app->search_pointer_down=false;
		if(target==app->search_pointer_target&&terminal_search_activate(app,target)<0)return -1;
		app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
		return 1;
	}
	if(event->type==WINDOW_EVENT_TOUCH_DOWN){
		if(target==TERMINAL_SEARCH_TARGET_NONE)return 0;
		app->search_pointer_down=true,app->search_pointer_touch=true;
		app->search_pointer_slot=event->input.slot,app->search_pointer_target=target;
		return 1;
	}
	if(event->type==WINDOW_EVENT_TOUCH_UP){
		if(!app->search_pointer_down||!app->search_pointer_touch||
			app->search_pointer_slot!=event->input.slot)return 0;
		app->search_pointer_down=false;
		if(target==app->search_pointer_target&&terminal_search_activate(app,target)<0)return -1;
		app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
		return 1;
	}
	if(event->type==WINDOW_EVENT_POINTER_AXIS||event->type==WINDOW_EVENT_POINTER_MOTION||
		event->type==WINDOW_EVENT_POINTER_ENTER||event->type==WINDOW_EVENT_POINTER_LEAVE||
		event->type==WINDOW_EVENT_TOUCH_MOTION)
		return target!=TERMINAL_SEARCH_TARGET_NONE||app->search_pointer_down;
	return 0;
}

static int terminal_search_draw_text(
	terminal_app*app,const gui_rect*frame,gui_point origin,const char*text,
	size_t length,gui_color color
){
	gui_rect saved,clip;
	int result=0;
	if(gui_canvas_get_clip(&app->canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(&app->canvas,&clip)<0)return -1;
	if(gui_font_draw(
		&app->canvas,origin,app->font,text,length,color,GUI_COLOR_TRANSPARENT
	)<0)result=-1;
	if(gui_canvas_set_clip(&app->canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static size_t terminal_search_visible_start(
	const terminal_app*app,size_t columns
){
	size_t offset=0,count=0,skip;
	while(offset<app->search_length){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(
			app->search_query+offset,app->search_length-offset,&used,&code
		)<0)return 0;
		offset+=used,count++;
	}
	if(count<=columns)return 0;
	skip=count-columns,offset=0;
	while(skip--){
		size_t used;
		uint32_t code;
		if(gui_utf8_decode(
			app->search_query+offset,app->search_length-offset,&used,&code
		)<0)return 0;
		offset+=used;
	}
	return offset;
}

static int terminal_search_draw_button(
	terminal_app*app,const gui_rect*frame,const char*label
){
	gui_size size={0};
	gui_point origin;
	if(!frame->width||!frame->height)return 0;
	if(gui_canvas_fill_rect(&app->canvas,frame,app->theme.surface)<0||
		gui_canvas_stroke_rect(
			&app->canvas,frame,app->theme.border_width?:1U,app->theme.border
		)<0||gui_font_measure(app->font,label,strlen(label),&size)<0)return -1;
	origin=(gui_point){
		.x=frame->x+(int32_t)(frame->width>size.width?(frame->width-size.width)/2U:0),
		.y=frame->y+(int32_t)(frame->height>app->font->glyph_height?
			(frame->height-app->font->glyph_height)/2U:0),
	};
	return terminal_search_draw_text(
		app,frame,origin,label,strlen(label),app->theme.foreground
	);
}

int terminal_app_search_render(terminal_app*app){
	terminal_search_layout layout;
	const char*label=gui_i18n_tr("Find");
	const char*placeholder=gui_i18n_tr("Search scrollback");
	gui_color border=app->search_not_found?GUI_COLOR(218,76,76,255):app->theme.focus;
	size_t start=0,columns=0;
	gui_point origin;
	if(!app||!app->search_active)return 0;
	terminal_search_layout_build(app,&layout);
	if(gui_canvas_fill_rect(&app->canvas,&layout.bar,app->theme.surface_alt)<0||
		gui_canvas_draw_line(
			&app->canvas,(gui_point){layout.bar.x,layout.bar.y},
			(gui_point){layout.bar.x+(int32_t)layout.bar.width-1,layout.bar.y},app->theme.border
		)<0||terminal_search_draw_text(
			app,&layout.bar,
			(gui_point){layout.bar.x+6,layout.bar.y+(int32_t)((layout.bar.height-app->font->glyph_height)/2U)},
			label,strlen(label),app->theme.muted
		)<0||gui_canvas_fill_rect(&app->canvas,&layout.field,app->theme.background)<0||
		gui_canvas_stroke_rect(
			&app->canvas,&layout.field,app->theme.border_width?:1U,border
		)<0)return -1;
	if(layout.field.width>10U&&app->font->advance)
		columns=(layout.field.width-10U)/app->font->advance;
	if(app->search_length){
		start=terminal_search_visible_start(app,columns?:1U);
		origin=(gui_point){layout.field.x+5,layout.field.y+5};
		if(terminal_search_draw_text(
			app,&layout.field,origin,app->search_query+start,
			app->search_length-start,app->theme.foreground
		)<0)return -1;
	}else if(terminal_search_draw_text(
		app,&layout.field,(gui_point){layout.field.x+5,layout.field.y+5},
		placeholder,strlen(placeholder),app->theme.muted
	)<0)return -1;
	if(app->search_length&&layout.field.width>8U){
		gui_size size={0};
		gui_rect caret;
		if(gui_font_measure(
			app->font,app->search_query+start,app->search_length-start,&size
		)<0)return -1;
		caret=(gui_rect){
			.x=layout.field.x+5+(int32_t)size.width,
			.y=layout.field.y+4,
			.width=2,
			.height=layout.field.height>8U?layout.field.height-8U:1U,
		};
		if((uint64_t)(caret.x-layout.field.x)<layout.field.width&&
			gui_canvas_fill_rect(&app->canvas,&caret,app->theme.focus)<0)return -1;
	}
	if(terminal_search_draw_button(app,&layout.previous,"^")<0||
		terminal_search_draw_button(app,&layout.next,"v")<0||
		terminal_search_draw_button(app,&layout.close,"x")<0)return -1;
	return 0;
}
