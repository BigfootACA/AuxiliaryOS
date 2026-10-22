/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The canvas front end: a window of its own, painted cell by cell with the
 * locale's bitmap font. The LVGL front end keeps the model and replaces this.
 */

#include"terminal-private.h"
#include<gui/style.h>
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<string.h>
#include<gui/i18n.h>

static void terminal_use_font(terminal_app*app,const gui_font*font){
	app->font=font;
	app->cell_width=font->advance?:1U;
	app->cell_height=(uint32_t)font->glyph_height+font->line_gap?:1U;
}

static gui_pixel_format terminal_canvas_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_ARGB8888:return GUI_PIXEL_ARGB8888;
	case WINDOW_FORMAT_RGB565:return GUI_PIXEL_RGB565;
	default:return (gui_pixel_format)-1;
	}
}

static int terminal_canvas_init(terminal_app*app){
	gui_window_info info;
	gui_pixel_format format;
	if(gui_window_client_get_info(&app->window,&info)<0)return -1;
	format=terminal_canvas_format(info.format);
	if((int)format<0||info.width>INT32_MAX||info.height>INT32_MAX||
		info.stride>SIZE_MAX||info.buffer_size>SIZE_MAX){errno=ENOTSUP;return -1;}
	if(gui_canvas_init(
		&app->canvas,gui_window_client_pixels(&app->window),
		(size_t)info.buffer_size,info.width,info.height,(size_t)info.stride,format
	)<0)return -1;
	app->surface=(gui_rect){0,0,info.width,info.height};
	app->terminal_frame=(gui_rect){
		.x=info.width>TERMINAL_PADDING*2?TERMINAL_PADDING:0,
		.y=info.height>TERMINAL_PADDING*2?TERMINAL_PADDING:0,
		.width=info.width>TERMINAL_PADDING*2?
			info.width-TERMINAL_PADDING*2:info.width,
		.height=info.height>TERMINAL_PADDING*2?
			info.height-TERMINAL_PADDING*2:info.height,
	};
	return 0;
}

static void terminal_calculate_geometry(
	const terminal_app*app,size_t*columns,size_t*rows
){
	uint32_t width=app->terminal_frame.width,height=app->terminal_frame.height;
	*columns=width/app->cell_width,*rows=height/app->cell_height;
	if(!*columns)*columns=1;
	if(!*rows)*rows=1;
	if(*columns>TERMINAL_MAX_COLUMNS)*columns=TERMINAL_MAX_COLUMNS;
	if(*rows>TERMINAL_MAX_ROWS)*rows=TERMINAL_MAX_ROWS;
}

static int terminal_window_setup(terminal_app*app){
	gui_window_create_options options;
	uint64_t requested_width,requested_height;
	uint32_t format;
	if(gui_window_client_open(&app->window,app->output)<0)return -1;
	if((app->window.caps.features&(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
		WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT))!=
		(WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
		WINDOW_FEATURE_INPUT)){errno=ENOTSUP;return -1;}
	format=app->window.caps.supported_formats&WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)?
		WINDOW_FORMAT_ARGB8888:WINDOW_FORMAT_RGB565;
	if(!(app->window.caps.supported_formats&WINDOW_FORMAT_BIT(format))){errno=ENOTSUP;return -1;}
	if((app->window.caps.features&WINDOW_FEATURE_TITLE)&&
		gui_window_client_set_title(&app->window,app->title)<0)return -1;
	requested_width=app->requested_columns*app->cell_width+TERMINAL_PADDING*2;
	requested_height=app->requested_rows*app->cell_height+TERMINAL_PADDING*2;
	options=(gui_window_create_options){
		.flags=WINDOW_CREATE_VISIBLE,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=requested_width<app->window.caps.width?
			(app->window.caps.width-(int64_t)requested_width)/2:0,
		.y=requested_height<app->window.caps.height?
			(app->window.caps.height-(int64_t)requested_height)/2:0,
		.width=requested_width<app->window.caps.width?
			(uint32_t)requested_width:app->window.caps.width,
		.height=requested_height<app->window.caps.height?
			(uint32_t)requested_height:app->window.caps.height,
		.format=format,
		.border_width=1,
		.border_argb=0xff303030,
		.opacity=UINT8_MAX,
		.cookie=++app->cookie,
	};
	if(!options.width||!options.height||gui_window_client_create(
		&app->window,&options,NULL
	)<0||gui_window_client_map(&app->window)<0||
		/* The manager may already have resized this window. */
		gui_window_client_sync_mapping(&app->window)<0||
		terminal_canvas_init(app)<0)return -1;
	app->window_alive=true;
	return 0;
}

int terminal_app_configure_window(terminal_app*app,bool remap){
	size_t columns,rows;
	gui_window_info info;
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(gui_window_client_get_info(&app->window,&info)<0)return -1;
	if(remap&&gui_window_client_remap(&app->window)<0)return -1;
	if(terminal_canvas_init(app)<0)return -1;
	/*
	 * A grown surface arrives with whatever the allocation held, and the cell
	 * renderer only paints its own grid, so clear the new canvas first.
	 */
	if(gui_canvas_clear(&app->canvas,app->theme.background)<0)return -1;
	terminal_calculate_geometry(app,&columns,&rows);
	if(columns!=app->screen.columns||rows!=app->screen.rows){
		if(terminal_app_resize_screen(app,columns,rows)<0)return -1;
		if(terminal_app_resize_pty(app)<0)return -1;
	}
	app->dirty=true;
	return 0;
}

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

int terminal_app_render(terminal_app*app){
	gui_terminal view;
	gui_rect damage;
	int saved;
	if(!app||!app->window_alive||!app->window.created||!app->screen_cells||
		!gui_canvas_valid(&app->canvas)){errno=EINVAL;return -1;}
	if(!app->dirty)return 0;
	if(terminal_app_build_view(app,&view)<0||
		gui_canvas_clear(&app->canvas,app->screen.default_background)<0||
		gui_terminal_draw(&app->canvas,&view,&app->terminal_frame,app->font)<0||
		terminal_app_search_render(app)<0)return -1;
	if(app->history_count){
		/*
		 * The scrollback is a scrolling view like any other, so it shows the
		 * same bar. The offset counts rows back from the live screen.
		 */
		uint64_t rows=(uint64_t)app->history_count+app->screen.rows;
		gui_scroll_view scroll={
			.content_width=app->terminal_frame.width,
			.content_height=rows*app->cell_height,
			.viewport_width=app->terminal_frame.width,
			.viewport_height=app->terminal_frame.height,
			.offset_y=(uint64_t)(app->history_count-app->view_offset)*app->cell_height,
		};
		if(gui_style_scrollbar(
			&app->canvas,gui_style_current(),&app->terminal_frame,&scroll,
			GUI_SCROLL_VERTICAL
		)<0)return -1;
	}
	terminal_search_layout_build(app,&app->search_layout);
	if(terminal_accessibility_publish(app)<0)return -1;
	(void)gui_terminal_take_damage(&app->screen,NULL,NULL);
	if(!gui_canvas_take_damage(&app->canvas,&damage)){
		app->dirty=false;
		return 0;
	}
	if(gui_window_client_damage(&app->window,&damage,++app->cookie)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(&app->canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	if(gui_window_client_present(&app->window,false,app->cookie,NULL)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(&app->canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	app->dirty=false;
	return 1;
}

int terminal_app_handle_event(
	terminal_app*app,const struct window_event*event
){
	int result;
	if(!app||!event){errno=EINVAL;return -1;}
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->type==WINDOW_EVENT_ACCESSIBILITY_ACTION)
		return terminal_accessibility_handle_event(app,event);
	if(event->flags&WINDOW_EVENT_OVERFLOW){
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		terminal_app_selection_cancel(app);
		app->search_pointer_down=false;
		app->search_pointer_target=TERMINAL_SEARCH_TARGET_NONE;
		app->pointer_buttons=0;
	}
	switch(event->type){
	case WINDOW_EVENT_CONFIGURE:
		/*
		 * Repaint on every configure. A geometry change that keeps the
		 * buffer can still leave the surface holding what was there
		 * before, and the renderer only runs while the screen is dirty.
		 */
		if(!gui_window_client_event_replaces_buffer(&app->window,event)){
			app->dirty=true;
			return 0;
		}
		return terminal_app_configure_window(app,true);
	case WINDOW_EVENT_DESTROYED:
		app->window_alive=false,app->running=false;
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
		app->focused=true,app->dirty=true;
		if(app->screen.focus_reporting)
			return terminal_app_queue_input(app,"\033[I",3);
		return 0;
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
		app->focused=false,terminal_app_keyboard_reset(app),app->dirty=true;
		gui_scroll_axis_input_reset(&app->wheel_input);
		if(app->screen.focus_reporting)
			return terminal_app_queue_input(app,"\033[O",3);
		return 0;
	case WINDOW_EVENT_KEYBOARD_RESET:
		terminal_app_keyboard_reset(app);
		gui_scroll_axis_input_reset(&app->wheel_input);
		return 0;
	case WINDOW_EVENT_KEYBOARD_KEY:
		if(!app->focused||event->input.input_type!=EV_KEY)return 0;
		return terminal_app_key(
			app,event->input.input_code,event->input.input_value
		);
	case WINDOW_EVENT_POINTER_ENTER:return 0;
	case WINDOW_EVENT_POINTER_LEAVE:case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_POINTER_CANCEL:
		if(app->search_active&&(result=terminal_app_search_input(app,event)))
			return result<0?-1:0;
		return terminal_app_pointer_event(app,event);
	case WINDOW_EVENT_TOUCH_DOWN:case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:case WINDOW_EVENT_TOUCH_CANCEL:
		if(app->search_active&&(result=terminal_app_search_input(app,event)))
			return result<0?-1:0;
		return terminal_app_touch_event(app,event);
	default:return 0;
	}
}

static int terminal_drain_window(terminal_app*app){
	struct window_event event;
	int result,count=0;
	while((result=gui_window_client_next_event(&app->window,&event))>0){
		if(terminal_app_handle_event(app,&event)<0)return -1;
		count++;
	}
	if(result<0)return -1;
	return count;
}

int terminal_app_step(terminal_app*app,int timeout_ms){
	struct pollfd fds[2];
	short pty_events=POLLIN;
	int result;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(!app->running)return 0;
	if(app->window.mapping_stale){
		if(terminal_app_configure_window(app,true)<0||terminal_app_render(app)<0)return -1;
		if(app->window.mapping_stale)return 1;
	}
	if(app->input_offset<app->input_length)pty_events|=POLLOUT;
	fds[0]=(struct pollfd){.fd=gui_window_client_poll_fd(&app->window),.events=POLLIN};
	fds[1]=(struct pollfd){.fd=app->pty_fd,.events=pty_events};
	/* Events dispatched already wait in the window's queue, which polling does not see. */
	if(gui_window_client_has_events(&app->window))timeout_ms=0;
	result=app->backend->poll(app->backend_opaque,fds,2,timeout_ms);
	if(result<0){if(errno==EINTR)return 1;return -1;}
	if((fds[0].revents&(POLLIN|POLLERR|POLLHUP|POLLNVAL))||gui_window_client_has_events(&app->window)){
		int drained=terminal_drain_window(app);
		if(drained<0&&errno!=EAGAIN)return -1;
		if(!drained&&(fds[0].revents&(POLLERR|POLLHUP|POLLNVAL)))
			app->window_alive=false,app->running=false;
	}
	if(terminal_app_service_pty(app,fds[1].revents)<0)return -1;
	if(app->window_alive&&app->dirty&&terminal_app_render(app)<0)return -1;
	return app->running?1:0;
}

int terminal_app_init(terminal_app*app,const terminal_config*config){
	if(terminal_app_init_model(app,config)<0)return -1;
	terminal_use_font(app,gui_font_i18n());
	return 0;
}

bool terminal_app_theme_changed(terminal_app*app){
	if(!app||!app->initialized)return false;
	if(!gui_style_update(app->canvas.width))return false;
	app->theme=gui_style_current()->theme;
	terminal_app_apply_palette(app);
	app->dirty=true;
	return true;
}

int terminal_app_locale_changed(terminal_app*app){
	const gui_font*font;
	size_t columns,rows;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(app->title_is_default){
		strlcpy(app->title,gui_i18n_tr("Terminal"),sizeof(app->title));
		if(app->window_alive&&(app->window.caps.features&WINDOW_FEATURE_TITLE)&&
			gui_window_client_set_title(&app->window,app->title)<0)return -1;
	}
	font=gui_font_i18n();
	if(font!=app->font){
		terminal_use_font(app,font);
		if(app->window_alive&&app->screen_cells){
			terminal_calculate_geometry(app,&columns,&rows);
			if((columns!=app->screen.columns||rows!=app->screen.rows)&&
				(terminal_app_resize_screen(app,columns,rows)<0||terminal_app_resize_pty(app)<0))return -1;
		}
	}
	app->dirty=true;
	return 0;
}

int terminal_app_open(terminal_app*app){
	size_t columns,rows;
	if(!app||!app->initialized){errno=EINVAL;return -1;}
	if(app->running){errno=EBUSY;return -1;}
	if(terminal_window_setup(app)<0)goto fail;
	terminal_calculate_geometry(app,&columns,&rows);
	if(terminal_app_start(app,columns,rows)<0||terminal_app_render(app)<0)goto fail;
	return 0;
	fail:
	{
		int saved=errno;
		(void)terminal_app_destroy(app);
		errno=saved;
	}
	return -1;
}
