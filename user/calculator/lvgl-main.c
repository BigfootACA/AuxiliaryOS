/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/style.h>
#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<gui/theme.h>
#include<gui/window-client.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>

static calculator_model calculator_lv_model;
static calculator_layout calculator_lv_layout;
static calculator_keyboard calculator_lv_keyboard;
static gui_theme calculator_lv_theme;

static void calculator_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Open a graphical calculator (LVGL).\n\n"
		"  -d, --display=INDEX  use /dev/windowINDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int calculator_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static uint32_t calculator_pixel(gui_color color){
	return ((uint32_t)color.alpha<<24)|((uint32_t)color.red<<16)|
		((uint32_t)color.green<<8)|(uint32_t)color.blue;
}

static bool calculator_operator_button(calculator_action action){
	return action>=CALCULATOR_ACTION_ADD&&action<=CALCULATOR_ACTION_DIVIDE;
}

static int32_t calculator_text_width(const lv_font_t*font,const char*text){
	if(!font||!text||!text[0])return 0;
	return lv_text_get_width(text,(uint32_t)strlen(text),font,0);
}

/* Right edge of a right-aligned run, never pushed past the left inset. */
static int32_t calculator_align_right(
	const gui_rect*rect,uint32_t inset,const lv_font_t*font,const char*text
){
	int32_t x=rect->x+(int32_t)rect->width-(int32_t)inset-calculator_text_width(font,text);
	return x<rect->x+(int32_t)inset?rect->x+(int32_t)inset:x;
}

static int32_t calculator_align_middle(const gui_rect*rect,const lv_font_t*font){
	int32_t line=font?(int32_t)lv_font_get_line_height(font):0;
	int32_t y=rect->y+((int32_t)rect->height-line)/2;
	return y<rect->y?rect->y:y;
}

static const char*calculator_visible_suffix(const char*text,size_t length,const lv_font_t*font,uint32_t width){
	if(!text||!length||!font||!width)return "";
	if(length>256U)text+=length-256U,length=256U;
	while(length&&lv_text_get_width(text,(uint32_t)length,font,0)>(int32_t)width)text++,length--;
	return text;
}

static lv_color_t calculator_lv_color(gui_color color){
	return lv_color_make(color.red,color.green,color.blue);
}

static void calculator_build(lv_obj_t*screen,void*opaque){
	(void)opaque;
	lv_obj_set_style_bg_color(
		screen,calculator_lv_color(calculator_lv_theme.background),0
	);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_obj_clear_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
}

static void calculator_blit(uint32_t*fb,uint32_t width,uint32_t height,void*opaque){
	size_t index,count;
	lv_color_t foreground=calculator_lv_color(calculator_lv_theme.foreground);
	lv_color_t accent_text=calculator_lv_color(calculator_lv_theme.accent_text);
	lv_color_t muted=calculator_lv_color(calculator_lv_theme.muted);
	const lv_font_t*history_font,*display_font,*label_font;
	const char*display,*history;
	gui_rect readout,history_rect,display_rect;
	uint32_t history_width,history_height;
	(void)opaque;
	/* The host checked that fb holds width by height; a maximised phone window passes 2048 rows. */
	if(!fb||!width||!height)return;
	(void)aux_lv_fonts_init();
	if(gui_style_update(width))calculator_lv_theme=gui_style_current()->theme;
	if(calculator_layout_compute(&calculator_lv_layout,width,height,&calculator_lv_theme)<0)
		return;
	count=(size_t)width*(size_t)height;
	for(index=0;index<count;index++)fb[index]=calculator_pixel(calculator_lv_theme.background);
	/*
	 * The window manager already shows the title, so the reserved title band
	 * stays empty here and is folded into the readout instead.
	 */
	readout=calculator_lv_layout.readout;
	readout.height+=(uint32_t)(readout.y-calculator_lv_layout.title.y);
	readout.y=calculator_lv_layout.title.y;
	history_height=readout.height/3;
	history_rect=(gui_rect){readout.x,readout.y,readout.width,history_height};
	display_rect=(gui_rect){
		readout.x,readout.y+(int32_t)history_height,
		readout.width,readout.height-history_height,
	};
	aux_lv_blit_round_rect(
		fb,width,height,readout.x,readout.y,readout.width,readout.height,
		calculator_lv_theme.radius,
		calculator_pixel(calculator_lv_theme.surface_alt)
	);
	history_font=aux_lv_font_small();
	history_width=history_rect.width>32U?history_rect.width-32U:0;
	history=calculator_visible_suffix(
		calculator_model_history(&calculator_lv_model),
		calculator_lv_model.history_length,history_font,history_width
	);
	if(history[0])
		aux_lv_blit_ttf_text(
			fb,width,height,
			calculator_align_right(&history_rect,16,history_font,history),
			calculator_align_middle(&history_rect,history_font),
			history_font,history,muted
		);
	display=calculator_lv_model.display[0]?calculator_lv_model.display:"0";
	display_font=aux_lv_font_large();
	aux_lv_blit_ttf_text(
		fb,width,height,
		calculator_align_right(&display_rect,16,display_font,display),
		calculator_align_middle(&display_rect,display_font),
		display_font,display,foreground
	);
	label_font=aux_lv_font_normal();
	for(index=0;index<CALCULATOR_BUTTON_COUNT;index++){
		const gui_rect*cell=&calculator_lv_layout.buttons[index];
		const char*label=calculator_buttons[index].label;
		gui_color fill=calculator_lv_theme.surface;
		calculator_action action=calculator_buttons[index].action;
		lv_color_t text=foreground;
		int32_t tx;
		if(calculator_operator_button(action))fill=calculator_lv_theme.surface_alt;
		if(action==CALCULATOR_ACTION_EQUALS)
			fill=calculator_lv_theme.accent,text=accent_text;
		if(action==CALCULATOR_ACTION_CLEAR||action==CALCULATOR_ACTION_BACKSPACE)
			fill=gui_theme_blend(
				calculator_lv_theme.surface,calculator_lv_theme.background,160
			);
		aux_lv_blit_round_rect(
			fb,width,height,cell->x,cell->y,cell->width,cell->height,
			calculator_lv_theme.radius,calculator_pixel(fill)
		);
		tx=cell->x+((int32_t)cell->width-calculator_text_width(label_font,label))/2;
		if(tx<cell->x)tx=cell->x;
		aux_lv_blit_ttf_text(
			fb,width,height,tx,calculator_align_middle(cell,label_font),
			label_font,label,text
		);
	}
}

static void calculator_theme_changed(shell_prefs_theme kind,void*opaque){
	(void)kind,(void)opaque;
	(void)gui_style_update(calculator_lv_layout.readout.width);
	calculator_lv_theme=gui_style_current()->theme;
}

static bool calculator_click(int32_t x,int32_t y,void*opaque){
	uint32_t index;
	(void)opaque;
	index=calculator_layout_hit(&calculator_lv_layout,(gui_point){x,y});
	if(index==CALCULATOR_BUTTON_NONE)return false;
	(void)calculator_model_apply(&calculator_lv_model,calculator_buttons[index].action);
	return true;
}

static int calculator_event(const struct window_event*event,void*opaque){
	calculator_action action;
	int result;
	(void)opaque;
	if(!event)return AUX_LV_APP_EVENT_NONE;
	if(event->flags&WINDOW_EVENT_OVERFLOW)
		calculator_keyboard_reset(&calculator_lv_keyboard);
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		event->type==WINDOW_EVENT_KEYBOARD_RESET){
		calculator_keyboard_reset(&calculator_lv_keyboard);
		return AUX_LV_APP_EVENT_NONE;
	}
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY)return AUX_LV_APP_EVENT_NONE;
	result=calculator_keyboard_translate(
		&calculator_lv_keyboard,event->input.input_code,
		event->input.input_value,&action
	);
	if(result<0)return -1;
	if(result==CALCULATOR_KEY_QUIT)return AUX_LV_APP_EVENT_QUIT;
	if(result!=CALCULATOR_KEY_ACTION)return AUX_LV_APP_EVENT_NONE;
	result=calculator_model_apply(&calculator_lv_model,action);
	if(result<0)return -1;
	return result?AUX_LV_APP_EVENT_REDRAW:AUX_LV_APP_EVENT_NONE;
}

/* The limits and margins are lengths at SHELL_PREFS_DPI_DEFAULT, scaled to dpi. */
static void calculator_choose_size(
	const struct window_ioctl_caps*caps,shell_prefs*prefs,uint32_t dpi,
	uint32_t*width,uint32_t*height,int64_t*x,int64_t*y
){
	uint32_t status_h=0,nav_h=0,work_w,work_h;
	uint32_t margin=shell_prefs_scale(24U,dpi),gap=shell_prefs_scale(16U,dpi);
	uint32_t wide=shell_prefs_scale(40U,dpi);
	shell_prefs_safe_area(prefs,caps->width,caps->height,&status_h,&nav_h);
	work_w=caps->width>margin?caps->width-margin:caps->width;
	work_h=caps->height>status_h+nav_h+gap?
		caps->height-status_h-nav_h-gap:caps->height;
	if(work_w>shell_prefs_scale(420U,dpi))work_w=shell_prefs_scale(420U,dpi);
	if(work_h>shell_prefs_scale(640U,dpi))work_h=shell_prefs_scale(640U,dpi);
	if(work_w<shell_prefs_scale(240U,dpi))work_w=caps->width>wide?caps->width-wide:caps->width;
	if(work_h<shell_prefs_scale(320U,dpi))work_h=caps->height>status_h+nav_h?
		caps->height-status_h-nav_h:caps->height;
	*width=work_w;
	*height=work_h;
	*x=(int64_t)((caps->width-work_w)/2U);
	/* Centred in the room between the status and navigation areas, not pinned under the top one. */
	{
		uint32_t room=caps->height>status_h+nav_h?caps->height-status_h-nav_h:caps->height;
		*y=(int64_t)status_h+(room>work_h?(int64_t)(room-work_h)/2:(int64_t)shell_prefs_scale(8U,dpi));
	}
}

int main(int argc,char**argv){
	enum{CALCULATOR_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,CALCULATOR_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.width=360,.height=480,.title="Calculator",
		.build=calculator_build,
		.blit=calculator_blit,
		.click=calculator_click,
		.event=calculator_event,
		.theme_changed=calculator_theme_changed,
	};
	int option,rc;
	struct window_ioctl_caps caps;
	shell_prefs prefs;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(calculator_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			calculator_usage(argv[0]);
			return 2;
		}
		break;
	case CALCULATOR_OPT_ONCE:host.once=true;break;
	case 'h':calculator_usage(argv[0]);return 0;
	default:calculator_usage(argv[0]);return 2;
	}
	if(optind!=argc){calculator_usage(argv[0]);return 2;}
	calculator_model_init(&calculator_lv_model);
	calculator_keyboard_reset(&calculator_lv_keyboard);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_theme_select(&calculator_lv_theme,prefs.theme);
	calculator_lv_theme=gui_style_current()->theme;
	host.dpi=prefs.dpi;
	{
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		if(caps.width&&caps.height)
			calculator_choose_size(&caps,&prefs,dpi,&host.width,&host.height,&host.x,&host.y);
	}
	if(calculator_layout_compute(
		&calculator_lv_layout,host.width,host.height,&calculator_lv_theme
	)<0){
		fprintf(stderr,"calculator: layout: %s\n",strerror(errno));
		calculator_model_destroy(&calculator_lv_model);
		return 1;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0){
		int saved=errno;
		calculator_model_destroy(&calculator_lv_model);
		fprintf(stderr,"calculator: %s\n",strerror(saved));
		return 1;
	}
	calculator_model_destroy(&calculator_lv_model);
	return rc;
}
