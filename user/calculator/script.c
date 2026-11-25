/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-script.h"
#include"calculator-private.h"
#include<gui/lvgl-app-host.h>
#include<linux/input-event-codes.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"../script/script.h"

extern const char calculator_xml[],calculator_xml_end[];
extern const char calculator_css[],calculator_css_end[];
extern const char calculator_lua[],calculator_lua_end[];

static size_t calculator_asset_size(const char*start,const char*end){
	return start&&end&&end>=start?(size_t)(end-start):0;
}

void calculator_script_init(calculator_script*app){
	if(app)memset(app,0,sizeof(*app));
}

static void calculator_script_reset(calculator_script*app){
	if(!app)return;
	if(app->ui)aux_lv_script_ui_destroy(app->ui);
	app->ui=NULL;
	if(app->engine){
		script_shutdown(app->engine);
		script_lua.destroy(app->engine);
		free(app->engine);
	}
	app->engine=NULL;
}

void calculator_script_build(lv_obj_t*screen,void*opaque){
	calculator_script*app=opaque;
	aux_lv_script_ui_diag diag;
	size_t xml_size,css_size,lua_size;
	if(!app||!screen){errno=EINVAL;return;}
	calculator_script_reset(app);
	app->failed=false;
	xml_size=calculator_asset_size(calculator_xml,calculator_xml_end);
	css_size=calculator_asset_size(calculator_css,calculator_css_end);
	lua_size=calculator_asset_size(calculator_lua,calculator_lua_end);
	if(!xml_size||!lua_size||!(app->engine=calloc(1,sizeof(*app->engine)))){
		app->failed=true;errno=ENOMEM;return;
	}
	app->engine->bus=-1;
	if(script_lua.init(app->engine)<0){app->failed=true;calculator_script_reset(app);return;}
	app->ui=aux_lv_script_ui_load(app->engine,screen,calculator_xml,xml_size,
		"<calculator.xml>",calculator_css,css_size,"<calculator.css>",&diag);
	if(!app->ui){
		if(diag.css.error)fprintf(stderr,"calculator: CSS %s:%u: %s\n",
			diag.css.path,diag.css.line,diag.css.message);
		else if(diag.xml.error)fprintf(stderr,"calculator: XML %s:%u: %s\n",
			diag.xml.path,diag.xml.line,diag.xml.message);
		app->failed=true;calculator_script_reset(app);return;
	}
	if(script_lua.eval(app->engine,calculator_lua,lua_size,
		"<calculator.lua>",false)<0){
		app->failed=true;calculator_script_reset(app);
	}
}

static const char*calculator_script_key(calculator_action action){
	switch(action){
	case CALCULATOR_ACTION_DIGIT_0:return "key_0";
	case CALCULATOR_ACTION_DIGIT_1:return "key_1";
	case CALCULATOR_ACTION_DIGIT_2:return "key_2";
	case CALCULATOR_ACTION_DIGIT_3:return "key_3";
	case CALCULATOR_ACTION_DIGIT_4:return "key_4";
	case CALCULATOR_ACTION_DIGIT_5:return "key_5";
	case CALCULATOR_ACTION_DIGIT_6:return "key_6";
	case CALCULATOR_ACTION_DIGIT_7:return "key_7";
	case CALCULATOR_ACTION_DIGIT_8:return "key_8";
	case CALCULATOR_ACTION_DIGIT_9:return "key_9";
	case CALCULATOR_ACTION_DECIMAL:return "key_decimal";
	case CALCULATOR_ACTION_ADD:return "key_add";
	case CALCULATOR_ACTION_SUBTRACT:return "key_subtract";
	case CALCULATOR_ACTION_MULTIPLY:return "key_multiply";
	case CALCULATOR_ACTION_DIVIDE:return "key_divide";
	case CALCULATOR_ACTION_LEFT_PAREN:return "key_left";
	case CALCULATOR_ACTION_RIGHT_PAREN:return "key_right";
	case CALCULATOR_ACTION_EQUALS:return "key_equals";
	case CALCULATOR_ACTION_CLEAR:return "key_clear";
	case CALCULATOR_ACTION_BACKSPACE:return "key_backspace";
	case CALCULATOR_ACTION_SIGN_TOGGLE:return "key_sign";
	case CALCULATOR_ACTION_PERCENT:return "key_percent";
	}
	return NULL;
}

static int calculator_script_press(calculator_script*app,calculator_action action){
	const char*name=calculator_script_key(action);
	lv_obj_t*button;
	if(!name){errno=EINVAL;return -1;}
	if(!app||app->failed||!app->ui){errno=ENOENT;return -1;}
	if(!(button=aux_lv_script_ui_find(app->ui,name)))return -1;
	return lv_obj_send_event(button,LV_EVENT_CLICKED,NULL)==LV_RESULT_OK?0:-1;
}

int calculator_script_event(const struct window_event*event,void*opaque){
	calculator_script*app=opaque;
	calculator_action action;
	int result;
	if(!event||!app)return AUX_LV_APP_EVENT_NONE;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		event->type==WINDOW_EVENT_KEYBOARD_RESET){
		calculator_keyboard_reset(&app->keyboard);
		return AUX_LV_APP_EVENT_NONE;
	}
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY)return AUX_LV_APP_EVENT_NONE;
	result=calculator_keyboard_translate(&app->keyboard,event->input.input_code,
		event->input.input_value,&action);
	if(result<0)return -1;
	if(result==CALCULATOR_KEY_QUIT)return AUX_LV_APP_EVENT_QUIT;
	if(result!=CALCULATOR_KEY_ACTION)return AUX_LV_APP_EVENT_NONE;
	return calculator_script_press(app,action)<0?-1:AUX_LV_APP_EVENT_NONE;
}

int calculator_script_tick(void*opaque){
	calculator_script*app=opaque;
	lv_obj_t*root;
	if(!app||app->failed||!app->ui||!app->engine){errno=EINVAL;return -1;}
	if(aux_lv_script_ui_dispatch(app->ui,16)<0||
		script_step(app->engine,&script_lua,0,16)<0)return -1;
	if(aux_lv_script_ui_closed(app->ui)){aux_lv_app_request_quit();return 0;}
	if(aux_lv_script_ui_take_redraw(app->ui)&&
		(root=aux_lv_script_ui_root(app->ui)))lv_obj_invalidate(root);
	return 0;
}

void calculator_script_cleanup(void*opaque){
	calculator_script*app=opaque;
	if(app)calculator_script_reset(app);
}

aux_lv_script_ui*calculator_script_ui(const calculator_script*app){
	return app?app->ui:NULL;
}
