/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<gui/lvgl-app-host.h>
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
static const gui_theme calculator_lv_theme={
	.background={24,27,32,255},
	.surface={36,40,48,255},
	.surface_alt={48,53,63,255},
	.foreground={236,239,244,255},
	.muted={157,165,180,255},
	.accent={77,166,255,255},
	.padding=8,
	.spacing=6,
};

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

static void calculator_fill_rect(
	uint32_t*fb,uint32_t fb_w,uint32_t fb_h,gui_rect rect,uint32_t pixel
){
	int32_t row,col;
	if(!fb||rect.width==0||rect.height==0)return;
	for(row=0;row<(int32_t)rect.height;row++){
		int32_t py=rect.y+row;
		if(py<0||(uint32_t)py>=fb_h)continue;
		for(col=0;col<(int32_t)rect.width;col++){
			int32_t px=rect.x+col;
			if(px<0||(uint32_t)px>=fb_w)continue;
			fb[(uint32_t)py*fb_w+(uint32_t)px]=pixel;
		}
	}
}

static bool calculator_operator_button(calculator_action action){
	return action>=CALCULATOR_ACTION_ADD&&action<=CALCULATOR_ACTION_DIVIDE;
}

static const char*calculator_visible_suffix(const char*text,size_t length,const lv_font_t*font,uint32_t width){
	if(!text||!length||!font||!width)return "";
	if(length>256U)text+=length-256U,length=256U;
	while(length&&lv_text_get_width(text,(uint32_t)length,font,0)>(int32_t)width)text++,length--;
	return text;
}

static void calculator_build(lv_obj_t*screen,void*opaque){
	(void)opaque;
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x1e2430),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_obj_clear_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
}

static void calculator_blit(uint32_t*fb,uint32_t width,uint32_t height,void*opaque){
	size_t index,count;
	lv_color_t white=lv_color_hex(0xffffff);
	lv_color_t muted=lv_color_hex(0x9da5b4);
	const lv_font_t*history_font;
	const char*display,*history;
	uint32_t history_width;
	(void)opaque;
	if(!fb||!width||!height||width>2048U||height>2048U)return;
	(void)aux_lv_fonts_init();
	if(calculator_layout_compute(&calculator_lv_layout,width,height,&calculator_lv_theme)<0)
		return;
	count=(size_t)width*(size_t)height;
	for(index=0;index<count;index++)fb[index]=calculator_pixel(calculator_lv_theme.background);
	calculator_fill_rect(
		fb,width,height,calculator_lv_layout.readout,
		calculator_pixel(calculator_lv_theme.surface_alt)
	);
	history_font=aux_lv_font_small();
	history_width=calculator_lv_layout.history.width>16U?calculator_lv_layout.history.width-16U:0;
	history=calculator_visible_suffix(
		calculator_model_history(&calculator_lv_model),
		calculator_lv_model.history_length,history_font,history_width
	);
	if(history[0])
		aux_lv_blit_ttf_text(
			fb,width,height,
			calculator_lv_layout.history.x+8,calculator_lv_layout.history.y+4,
			history_font,history,muted
		);
	display=calculator_lv_model.display[0]?calculator_lv_model.display:"0";
	aux_lv_blit_ttf_text(
		fb,width,height,
		calculator_lv_layout.display.x+8,calculator_lv_layout.display.y+8,
		aux_lv_font_large(),display,white
	);
	for(index=0;index<CALCULATOR_BUTTON_COUNT;index++){
		gui_color fill=calculator_lv_theme.surface;
		calculator_action action=calculator_buttons[index].action;
		int32_t tx,ty;
		if(calculator_operator_button(action))fill=calculator_lv_theme.surface_alt;
		if(action==CALCULATOR_ACTION_EQUALS)fill=calculator_lv_theme.accent;
		if(action==CALCULATOR_ACTION_CLEAR||action==CALCULATOR_ACTION_BACKSPACE)
			fill=(gui_color){40,44,52,255};
		calculator_fill_rect(
			fb,width,height,calculator_lv_layout.buttons[index],calculator_pixel(fill)
		);
		tx=calculator_lv_layout.buttons[index].x+8;
		ty=calculator_lv_layout.buttons[index].y+
			(int32_t)(calculator_lv_layout.buttons[index].height>20?
				(calculator_lv_layout.buttons[index].height-16)/2:4);
		aux_lv_blit_ttf_text(
			fb,width,height,tx,ty,aux_lv_font_normal(),calculator_buttons[index].label,white
		);
	}
}

static bool calculator_click(int32_t x,int32_t y,void*opaque){
	uint32_t index;
	(void)opaque;
	index=calculator_layout_hit(&calculator_lv_layout,(gui_point){x,y});
	if(index==CALCULATOR_BUTTON_NONE)return false;
	fprintf(stderr,"calculator: click %d,%d key %u %s\n",x,y,index,calculator_buttons[index].label);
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

static void calculator_choose_size(
	const struct window_ioctl_caps*caps,shell_prefs*prefs,
	uint32_t*width,uint32_t*height,int64_t*x,int64_t*y
){
	uint32_t status_h=0,nav_h=0,work_w,work_h;
	shell_prefs_safe_area(prefs,caps->width,caps->height,&status_h,&nav_h);
	work_w=caps->width>24?caps->width-24:caps->width;
	work_h=caps->height>status_h+nav_h+16?
		caps->height-status_h-nav_h-16:caps->height;
	if(work_w>420)work_w=420;
	if(work_h>640)work_h=640;
	if(work_w<240)work_w=caps->width>40?caps->width-40:caps->width;
	if(work_h<320)work_h=caps->height>status_h+nav_h?
		caps->height-status_h-nav_h:caps->height;
	*width=work_w;
	*height=work_h;
	*x=(int64_t)((caps->width-work_w)/2U);
	*y=(int64_t)status_h+8;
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
		.width=360,.height=480,.x=90,.y=100,.title="Calculator",
		.build=calculator_build,
		.blit=calculator_blit,
		.click=calculator_click,
		.event=calculator_event,
	};
	int option,rc;
	struct window_ioctl_caps caps;
	gui_window_client probe;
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
	gui_window_client_init(&probe);
	if(gui_window_client_open(&probe,host.output,true)==0){
		if(gui_window_client_get_caps(&probe,&caps)==0&&caps.width&&caps.height)
			calculator_choose_size(&caps,&prefs,&host.width,&host.height,&host.x,&host.y);
		(void)gui_window_client_close(&probe);
	}
	host.dpi=prefs.dpi;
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
