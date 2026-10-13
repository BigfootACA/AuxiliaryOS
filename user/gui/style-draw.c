/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The canvas half of the shared style: text measurement and the chrome
 * primitives every application draws with.
 */

#include<gui/style.h>
#include<string.h>

void gui_style_attach_fonts(gui_style*style){
	if(!style)return;
	style->ui=gui_font_ui()?:gui_font_builtin();
	style->mono=gui_font_builtin();
}

int32_t gui_style_baseline(const gui_style*style,const gui_rect*box){
	uint32_t height;
	if(!style||!box||!style->ui)return box?box->y:0;
	height=style->ui->glyph_height;
	return box->y+(int32_t)(box->height>height?(box->height-height)/2U:0U);
}

uint32_t gui_style_text_width(const gui_style*style,const char*text){
	gui_size size={0};
	if(!style||!text||!text[0])return 0;
	if(gui_font_measure(style->ui,text,strlen(text),&size)<0)return 0;
	return size.width;
}

uint32_t gui_style_button_width(const gui_style*style,const char*label){
	uint32_t width;
	if(!style)return 0;
	/* A one-glyph action stays square; a worded one grows to fit its label. */
	width=gui_style_text_width(style,label)+(uint32_t)style->pad*2U;
	return width<(uint32_t)style->control?(uint32_t)style->control:width;
}

int gui_style_text(
	gui_canvas*canvas,const gui_font*font,const gui_rect*clip,
	gui_point origin,const char*text,gui_color color
){
	gui_rect saved,visible;
	int result=0;
	if(!text||!text[0])return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(gui_rect_intersect(&saved,clip,&visible)){
		if(gui_canvas_set_clip(canvas,&visible)<0)return -1;
		result=gui_font_draw(
			canvas,origin,font,text,strlen(text),color,GUI_COLOR_TRANSPARENT
		);
	}
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}

int gui_style_text_centered(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	const char*text,gui_color color
){
	uint32_t width;
	gui_point origin;
	if(!style||!box)return -1;
	width=gui_style_text_width(style,text);
	origin=(gui_point){
		box->x+(int32_t)(box->width>width?(box->width-width)/2U:0U),
		gui_style_baseline(style,box),
	};
	return gui_style_text(canvas,style->ui,box,origin,text,color);
}

int gui_style_fill_surface(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	gui_style_surface surface
){
	return gui_canvas_fill_rect(
		canvas,box,gui_style_surface_color(style,surface)
	);
}

int gui_style_separator(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,bool bottom
){
	gui_rect line;
	if(!style||!box||!box->height)return -1;
	line=(gui_rect){
		box->x,bottom?box->y+(int32_t)box->height-1:box->y,box->width,1,
	};
	return gui_canvas_fill_rect(
		canvas,&line,gui_theme_blend(style->theme.border,style->theme.surface,120)
	);
}

int gui_style_button(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	const char*label,gui_style_state state
){
	gui_color fill,text;
	if(!style||!box)return -1;
	switch(state){
	case GUI_STYLE_ACTIVE:
		fill=style->theme.accent;
		text=style->theme.accent_text;
		break;
	case GUI_STYLE_PRESSED:
		fill=gui_theme_blend(style->theme.accent,style->theme.surface_alt,140);
		text=style->theme.accent_text;
		break;
	case GUI_STYLE_DISABLED:
		fill=gui_theme_blend(style->theme.surface_alt,style->theme.background,120);
		text=style->theme.muted;
		break;
	case GUI_STYLE_NORMAL:
	default:
		fill=gui_theme_blend(style->theme.surface_alt,style->theme.surface,180);
		text=style->theme.foreground;
		break;
	}
	if(gui_canvas_fill_round_rect(canvas,box,style->radius,fill)<0)return -1;
	if(state==GUI_STYLE_ACTIVE&&gui_canvas_stroke_round_rect(
		canvas,box,style->radius,1,style->theme.accent
	)<0)return -1;
	return gui_style_text_centered(canvas,style,box,label,text);
}

int gui_style_app_bar(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	const char*title,const char*subtitle
){
	gui_rect line;
	gui_point origin;
	int32_t inset;
	if(!style||!box)return -1;
	if(gui_style_fill_surface(canvas,style,box,GUI_STYLE_SURFACE_RAISED)<0||
		gui_style_separator(canvas,style,box,true)<0)return -1;
	inset=box->x+(int32_t)style->pad;
	if(subtitle&&title&&!strcmp(subtitle,title))subtitle=NULL;
	if(!subtitle||!subtitle[0]){
		origin=(gui_point){inset,gui_style_baseline(style,box)};
		return gui_style_text(
			canvas,style->ui,box,origin,title,style->theme.foreground
		);
	}
	/* Two lines share the bar: the title sits above a muted subtitle. */
	line=(gui_rect){box->x,box->y,box->width,box->height/2U};
	origin=(gui_point){inset,gui_style_baseline(style,&line)};
	if(gui_style_text(
		canvas,style->ui,box,origin,title,style->theme.foreground
	)<0)return -1;
	line.y+=(int32_t)line.height;
	origin=(gui_point){inset,gui_style_baseline(style,&line)};
	return gui_style_text(
		canvas,style->ui,box,origin,subtitle,style->theme.muted
	);
}

int gui_style_row(
	gui_canvas*canvas,const gui_style*style,const gui_rect*box,
	gui_style_state state,bool alternate
){
	gui_color fill;
	if(!style||!box)return -1;
	if(state==GUI_STYLE_ACTIVE)fill=style->theme.accent;
	else if(state==GUI_STYLE_PRESSED)
		fill=gui_theme_blend(style->theme.accent,style->theme.surface,60);
	else if(alternate)
		fill=gui_theme_blend(style->theme.surface_alt,style->theme.surface,64);
	else fill=style->theme.surface;
	return gui_canvas_fill_rect(canvas,box,fill);
}

uint16_t gui_style_scrollbar_width(const gui_style*style){
	uint16_t width;
	if(!style)return 0;
	width=(uint16_t)(style->unit+style->unit/2U);
	return width<4U?4U:width;
}

gui_rect gui_style_scrollbar_track(
	const gui_style*style,const gui_rect*viewport,gui_scroll_axis axis
){
	uint16_t width;
	if(!style||!viewport)return (gui_rect){0,0,0,0};
	width=gui_style_scrollbar_width(style);
	if(axis==GUI_SCROLL_HORIZONTAL){
		if(viewport->height<=width)return (gui_rect){0,0,0,0};
		return (gui_rect){
			viewport->x,viewport->y+(int32_t)(viewport->height-width),
			viewport->width,width,
		};
	}
	if(viewport->width<=width)return (gui_rect){0,0,0,0};
	return (gui_rect){
		viewport->x+(int32_t)(viewport->width-width),viewport->y,
		width,viewport->height,
	};
}

int gui_style_scrollbar(
	gui_canvas*canvas,const gui_style*style,const gui_rect*viewport,
	const gui_scroll_view*view,gui_scroll_axis axis
){
	gui_rect track,thumb;
	uint64_t content,extent;
	uint16_t radius;
	if(!style||!viewport||!view)return -1;
	content=axis==GUI_SCROLL_HORIZONTAL?view->content_width:view->content_height;
	extent=axis==GUI_SCROLL_HORIZONTAL?view->viewport_width:view->viewport_height;
	/* A view that fits shows no bar, the way a scrollbar is expected to behave. */
	if(!content||content<=extent)return 0;
	track=gui_style_scrollbar_track(style,viewport,axis);
	if(gui_rect_empty(&track))return 0;
	radius=(uint16_t)(track.width<track.height?track.width/2U:track.height/2U);
	if(gui_canvas_fill_round_rect(
		canvas,&track,radius,gui_theme_blend(
			style->theme.surface_alt,style->theme.background,150
		)
	)<0)return -1;
	if(gui_scrollbar_thumb(
		view,axis,&track,(uint32_t)style->control/2U,&thumb
	)<0)return -1;
	if(gui_rect_empty(&thumb))return 0;
	return gui_canvas_fill_round_rect(
		canvas,&thumb,radius,gui_theme_blend(
			style->theme.muted,style->theme.surface_alt,120
		)
	);
}

int gui_style_image(
	gui_canvas*canvas,const gui_rect*box,const uint32_t*pixels,
	uint32_t width,uint32_t height,size_t stride
){
	int32_t origin_x,origin_y;
	if(!box||!pixels||!width||!height||stride<(size_t)width*4U)return -1;
	origin_x=box->x+(int32_t)(box->width>width?(box->width-width)/2U:0U);
	origin_y=box->y+(int32_t)(box->height>height?(box->height-height)/2U:0U);
	for(uint32_t row=0;row<height;row++){
		const uint32_t*source=(const uint32_t*)(
			(const uint8_t*)pixels+(size_t)row*stride
		);
		for(uint32_t column=0;column<width;column++){
			uint32_t pixel=source[column];
			uint8_t alpha=(uint8_t)(pixel>>24);
			gui_color color,under;
			int32_t x=origin_x+(int32_t)column,y=origin_y+(int32_t)row;
			if(!alpha)continue;
			color=GUI_COLOR(
				(uint8_t)(pixel>>16),(uint8_t)(pixel>>8),(uint8_t)pixel,alpha
			);
			if(alpha!=255U){
				if(gui_canvas_get_pixel(canvas,x,y,&under)<0)continue;
				color=gui_theme_blend(color,under,alpha);
				color.alpha=255U;
			}
			if(gui_canvas_put_pixel(canvas,x,y,color)<0)return -1;
		}
	}
	return 0;
}
