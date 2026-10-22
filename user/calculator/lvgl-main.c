/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>

/* Result sizes at SHELL_PREFS_DPI_DEFAULT, largest first; the first that fits is used. */
static const uint32_t calculator_result_sizes[]={56,44,34,26};

typedef struct calculator_ctx{
	calculator_model model;
	calculator_keyboard keyboard;
	lv_obj_t*history;
	lv_obj_t*result;
	bool sync_pending;
}calculator_ctx;

static calculator_ctx calculator_main;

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

/* The key faces: the model's ASCII labels as the symbols people know. */
static const char*calculator_face(calculator_action action,const char*label){
	switch(action){
	case CALCULATOR_ACTION_MULTIPLY:return "\xC3\x97";
	case CALCULATOR_ACTION_DIVIDE:return "\xC3\xB7";
	case CALCULATOR_ACTION_BACKSPACE:return LV_SYMBOL_BACKSPACE;
	case CALCULATOR_ACTION_SIGN_TOGGLE:return "\xC2\xB1";
	default:return label;
	}
}

/* The model's ASCII operators shown as the signs on the keys. */
static void calculator_pretty(const char*source,char*text,size_t size){
	size_t used=0;
	for(;*source&&used+3U<size;source++){
		if(*source=='*')memcpy(text+used,"\xC3\x97",2),used+=2;
		else if(*source=='/')memcpy(text+used,"\xC3\xB7",2),used+=2;
		else text[used++]=*source;
	}
	text[used]=0;
}

/* The readout follows the model: the expression above, the value as large as fits. */
static void calculator_sync(void*unused){
	const calculator_model*model=&calculator_main.model;
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	int32_t width=lv_obj_get_content_width(lv_obj_get_parent(calculator_main.result));
	const lv_font_t*font=NULL;
	char value[CALCULATOR_DISPLAY_CAPACITY*2U],history[256];
	(void)unused;
	calculator_main.sync_pending=false;
	if(model->error!=CALCULATOR_ERROR_NONE)snprintf(value,sizeof(value),"%s",calculator_error_text(model->error));
	else calculator_pretty(model->display[0]?model->display:"0",value,sizeof(value));
	for(size_t index=0;index<sizeof(calculator_result_sizes)/sizeof(calculator_result_sizes[0]);index++){
		font=aux_lv_font_px(calculator_result_sizes[index]);
		if(lv_text_get_width(value,(uint32_t)strlen(value),font,0)<=width)break;
	}
	lv_obj_set_style_text_font(calculator_main.result,font,0);
	lv_obj_set_style_text_color(
		calculator_main.result,model->error!=CALCULATOR_ERROR_NONE?scheme->error:scheme->on_surface,0
	);
	lv_label_set_text(calculator_main.result,value);
	/* A long expression keeps its end, the part just typed. */
	{
		const char*expression=calculator_model_history(model);
		size_t length=strlen(expression);
		calculator_pretty(length>120U?expression+length-120U:expression,history,sizeof(history));
	}
	lv_label_set_text(calculator_main.history,history);
}

static void calculator_schedule(void){
	if(calculator_main.sync_pending)return;
	calculator_main.sync_pending=true;
	lv_async_call(calculator_sync,NULL);
}

static void calculator_key_clicked(lv_event_t*event){
	size_t index=(size_t)(uintptr_t)lv_event_get_user_data(event);
	(void)calculator_model_apply(&calculator_main.model,calculator_buttons[index].action);
	calculator_schedule();
}

/* Digits are plain, operators secondary, the clearing keys tertiary and equals filled. */
static void calculator_key_colors(lv_obj_t*key,calculator_action action){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_color_t fill=scheme->surface_container_high,text=scheme->on_surface;
	if(action>=CALCULATOR_ACTION_ADD&&action<=CALCULATOR_ACTION_DIVIDE)
		fill=scheme->secondary_container,text=scheme->on_secondary_container;
	else if(action>=CALCULATOR_ACTION_CLEAR)
		fill=scheme->tertiary_container,text=scheme->on_tertiary_container;
	else if(action==CALCULATOR_ACTION_LEFT_PAREN||action==CALCULATOR_ACTION_RIGHT_PAREN)
		fill=scheme->secondary_container,text=scheme->on_secondary_container;
	if(action==CALCULATOR_ACTION_EQUALS)fill=scheme->primary,text=scheme->on_primary;
	lv_obj_set_style_bg_color(key,fill,0);
	lv_obj_set_style_text_color(key,text,0);
}

static void calculator_build(lv_obj_t*screen,void*opaque){
	static int32_t columns[CALCULATOR_BUTTON_COLUMNS+1U];
	static int32_t rows[CALCULATOR_BUTTON_ROWS+1U];
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*readout,*grid;
	(void)opaque;
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(screen,aux_m3_dp(12),0);
	lv_obj_set_style_pad_row(screen,aux_m3_dp(12),0);

	readout=lv_obj_create(screen);
	lv_obj_set_width(readout,LV_PCT(100));
	lv_obj_set_flex_grow(readout,2);
	lv_obj_set_style_bg_color(readout,scheme->surface_container_low,0);
	lv_obj_set_style_bg_opa(readout,LV_OPA_COVER,0);
	lv_obj_set_style_radius(readout,aux_m3_dp(24),0);
	lv_obj_set_style_pad_hor(readout,aux_m3_dp(20),0);
	lv_obj_set_style_pad_ver(readout,aux_m3_dp(12),0);
	lv_obj_set_flex_flow(readout,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(readout,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END,LV_FLEX_ALIGN_END);
	lv_obj_remove_flag(readout,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(readout,LV_OBJ_FLAG_CLICKABLE);
	calculator_main.history=aux_m3_text(readout,AUX_M3_TEXT_TITLE,"");
	aux_m3_text_set_variant(calculator_main.history);
	lv_obj_set_width(calculator_main.history,LV_PCT(100));
	lv_obj_set_style_text_align(calculator_main.history,LV_TEXT_ALIGN_RIGHT,0);
	lv_label_set_long_mode(calculator_main.history,LV_LABEL_LONG_DOT);
	calculator_main.result=lv_label_create(readout);
	lv_obj_set_width(calculator_main.result,LV_PCT(100));
	lv_obj_set_style_text_align(calculator_main.result,LV_TEXT_ALIGN_RIGHT,0);
	lv_label_set_long_mode(calculator_main.result,LV_LABEL_LONG_DOT);

	for(unsigned index=0;index<CALCULATOR_BUTTON_COLUMNS;index++)columns[index]=LV_GRID_FR(1);
	columns[CALCULATOR_BUTTON_COLUMNS]=LV_GRID_TEMPLATE_LAST;
	for(unsigned index=0;index<CALCULATOR_BUTTON_ROWS;index++)rows[index]=LV_GRID_FR(1);
	rows[CALCULATOR_BUTTON_ROWS]=LV_GRID_TEMPLATE_LAST;
	grid=lv_obj_create(screen);
	lv_obj_set_width(grid,LV_PCT(100));
	lv_obj_set_flex_grow(grid,5);
	lv_obj_set_style_pad_gap(grid,aux_m3_dp(10),0);
	lv_obj_set_grid_dsc_array(grid,columns,rows);
	lv_obj_remove_flag(grid,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(grid,LV_OBJ_FLAG_CLICKABLE);
	for(size_t index=0;index<CALCULATOR_BUTTON_COUNT;index++){
		const calculator_button_definition*button=&calculator_buttons[index];
		lv_obj_t*key=aux_m3_button(
			grid,AUX_M3_BUTTON_TONAL,NULL,calculator_face(button->action,button->label)
		);
		aux_m3_text_set_role(aux_m3_button_label(key),AUX_M3_TEXT_HEADLINE);
		calculator_key_colors(key,button->action);
		lv_obj_set_style_pad_all(key,0,0);
		lv_obj_set_grid_cell(
			key,LV_GRID_ALIGN_STRETCH,(int32_t)(index%CALCULATOR_BUTTON_COLUMNS),1,
			LV_GRID_ALIGN_STRETCH,(int32_t)(index/CALCULATOR_BUTTON_COLUMNS),1
		);
		lv_obj_add_event_cb(key,calculator_key_clicked,LV_EVENT_CLICKED,(void*)(uintptr_t)index);
		/* Typing is the window's; the keys only take taps. */
		lv_group_remove_obj(key);
	}
	lv_obj_update_layout(screen);
	calculator_sync(NULL);
}

static int calculator_event(const struct window_event*event,void*opaque){
	calculator_action action;
	int result;
	(void)opaque;
	if(!event)return AUX_LV_APP_EVENT_NONE;
	if(event->flags&WINDOW_EVENT_OVERFLOW)
		calculator_keyboard_reset(&calculator_main.keyboard);
	if(event->type==WINDOW_EVENT_DESTROYED)return AUX_LV_APP_EVENT_QUIT;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		event->type==WINDOW_EVENT_KEYBOARD_RESET){
		calculator_keyboard_reset(&calculator_main.keyboard);
		return AUX_LV_APP_EVENT_NONE;
	}
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY)return AUX_LV_APP_EVENT_NONE;
	result=calculator_keyboard_translate(
		&calculator_main.keyboard,event->input.input_code,
		event->input.input_value,&action
	);
	if(result<0)return -1;
	if(result==CALCULATOR_KEY_QUIT)return AUX_LV_APP_EVENT_QUIT;
	if(result!=CALCULATOR_KEY_ACTION)return AUX_LV_APP_EVENT_NONE;
	if(calculator_model_apply(&calculator_main.model,action)<0)return -1;
	calculator_schedule();
	return AUX_LV_APP_EVENT_NONE;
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
	if(work_w>shell_prefs_scale(400U,dpi))work_w=shell_prefs_scale(400U,dpi);
	if(work_h>shell_prefs_scale(600U,dpi))work_h=shell_prefs_scale(600U,dpi);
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
		.live=true,
		.build=calculator_build,
		.event=calculator_event,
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
	calculator_model_init(&calculator_main.model);
	calculator_keyboard_reset(&calculator_main.keyboard);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	{
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		if(caps.width&&caps.height)
			calculator_choose_size(&caps,&prefs,dpi,&host.width,&host.height,&host.x,&host.y);
	}
	rc=aux_lv_app_run(&host);
	if(rc<0){
		int saved=errno;
		calculator_model_destroy(&calculator_main.model);
		fprintf(stderr,"calculator: %s\n",strerror(saved));
		return 1;
	}
	calculator_model_destroy(&calculator_main.model);
	return rc;
}
