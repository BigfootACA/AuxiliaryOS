/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../calculator-private.h"
#include"../calculator-script.h"
#include"../../gui/tests/window-fake.h"
#include"../../script/script.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

#define CALCULATOR_TEST_WIDTH 480U
#define CALCULATOR_TEST_HEIGHT 640U
#define CALCULATOR_TEST_LONG_TERMS 257U

static unsigned calculator_test_failures;
static window_fake calculator_test_mock;

static void calculator_test_flush_display(
	lv_display_t*display,const lv_area_t*area,uint8_t*map
){
	(void)area;(void)map;lv_display_flush_ready(display);
}

static void calculator_test_check(bool condition,const char*message){
	if(condition)return;
	calculator_test_failures++;
	printf("FAIL: %s\n",message);
}

static void calculator_test_model(void){
	calculator_model model;
	calculator_model_init(&model);
	calculator_test_check(!strcmp(model.display,"0"),"model starts with zero");
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_1);
	calculator_model_apply(&model,CALCULATOR_ACTION_ADD);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_2);
	calculator_test_check(!strcmp(calculator_model_expression(&model),"1+2"),"append digits and operators");
	calculator_test_check(
		calculator_model_apply(&model,CALCULATOR_ACTION_EQUALS)==1&&
		!strcmp(model.display,"3")&&!strcmp(calculator_model_history(&model),"1+2 =")&&model.evaluated,
		"evaluate a basic addition and retain history"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_4);
	calculator_model_apply(&model,CALCULATOR_ACTION_MULTIPLY);
	calculator_model_apply(&model,CALCULATOR_ACTION_LEFT_PAREN);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_5);
	calculator_model_apply(&model,CALCULATOR_ACTION_SUBTRACT);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_2);
	calculator_model_apply(&model,CALCULATOR_ACTION_RIGHT_PAREN);
	calculator_model_apply(&model,CALCULATOR_ACTION_EQUALS);
	calculator_test_check(!strcmp(model.display,"12"),"evaluate nested parenthesized multiplication");
	calculator_model_apply(&model,CALCULATOR_ACTION_SIGN_TOGGLE);
	calculator_test_check(
		!strcmp(calculator_model_expression(&model),"-12")&&!strcmp(model.display,"-12")&&model.evaluated,
		"toggle the sign of an evaluated result"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_SIGN_TOGGLE);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_4);
	calculator_test_check(
		!strcmp(calculator_model_expression(&model),"4"),
		"replace a sign-toggled result when entering a new value"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_CLEAR);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_1);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_2);
	calculator_model_apply(&model,CALCULATOR_ACTION_ADD);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_3);
	calculator_model_apply(&model,CALCULATOR_ACTION_SIGN_TOGGLE);
	calculator_test_check(
		!strcmp(calculator_model_expression(&model),"12+-3"),
		"toggle the sign of the current operand"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_SIGN_TOGGLE);
	calculator_test_check(
		!strcmp(calculator_model_expression(&model),"12+3"),
		"restore the current operand sign"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_CLEAR);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_2);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_0);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_0);
	calculator_model_apply(&model,CALCULATOR_ACTION_ADD);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_1);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_0);
	calculator_model_apply(&model,CALCULATOR_ACTION_PERCENT);
	calculator_test_check(
		!strcmp(calculator_model_expression(&model),"200+10%"),
		"retain percentage notation in the expression"
	);
	calculator_test_check(
		calculator_model_apply(&model,CALCULATOR_ACTION_EQUALS)==1&&
		!strcmp(model.display,"220")&&!strcmp(calculator_model_history(&model),"200+10% ="),
		"apply additive percentages relative to the accumulated value"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_CLEAR);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_2);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_0);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_0);
	calculator_model_apply(&model,CALCULATOR_ACTION_MULTIPLY);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_1);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_0);
	calculator_model_apply(&model,CALCULATOR_ACTION_PERCENT);
	calculator_model_apply(&model,CALCULATOR_ACTION_EQUALS);
	calculator_test_check(!strcmp(model.display,"20"),"apply multiplicative percentages as fractions");
	calculator_model_apply(&model,CALCULATOR_ACTION_CLEAR);
	calculator_model_apply(&model,CALCULATOR_ACTION_LEFT_PAREN);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_5);
	calculator_model_apply(&model,CALCULATOR_ACTION_ADD);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_5);
	calculator_model_apply(&model,CALCULATOR_ACTION_RIGHT_PAREN);
	calculator_model_apply(&model,CALCULATOR_ACTION_SIGN_TOGGLE);
	calculator_model_apply(&model,CALCULATOR_ACTION_PERCENT);
	calculator_test_check(
		!strcmp(calculator_model_expression(&model),"-(5+5)%")&&
		calculator_model_apply(&model,CALCULATOR_ACTION_EQUALS)==1&&!strcmp(model.display,"-0.1"),
		"apply sign and percentage actions to a parenthesized value"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_CLEAR);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_1);
	calculator_model_apply(&model,CALCULATOR_ACTION_DECIMAL);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_5);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIVIDE);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_0);
	calculator_model_apply(&model,CALCULATOR_ACTION_EQUALS);
	calculator_test_check(
		model.error==CALCULATOR_ERROR_DIVIDE_BY_ZERO&&
		!strcmp(model.display,"Cannot divide by zero"),
		"report division by zero without crashing"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_7);
	calculator_test_check(!strcmp(calculator_model_expression(&model),"7")&&model.error==CALCULATOR_ERROR_NONE,
		"recover from an error on a new value");
	calculator_model_apply(&model,CALCULATOR_ACTION_BACKSPACE);
	calculator_test_check(!strcmp(model.display,"0"),"backspace clears the last value");
	calculator_model_destroy(&model);
}

static void calculator_test_long_model(void){
	calculator_model model;
	char*storage;
	size_t capacity,expression_length=CALCULATOR_TEST_LONG_TERMS*2U-1U;
	bool complete=true;
	calculator_model_init(&model);
	for(unsigned index=0;index<CALCULATOR_TEST_LONG_TERMS;index++){
		if(calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_1)!=1){complete=false;break;}
		if(index+1U<CALCULATOR_TEST_LONG_TERMS&&calculator_model_apply(&model,CALCULATOR_ACTION_ADD)!=1){complete=false;break;}
	}
	calculator_test_check(
		complete&&model.expression_length==expression_length&&
		strlen(calculator_model_expression(&model))==expression_length,
		"grow an expression substantially beyond the former fixed limit"
	);
	if(!complete){calculator_model_destroy(&model);return;}
	calculator_model_apply(&model,CALCULATOR_ACTION_BACKSPACE);
	calculator_test_check(
		model.expression_length==expression_length-1U&&
		calculator_model_expression(&model)[expression_length-2U]=='+',
		"backspace a dynamically grown expression"
	);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_1);
	calculator_test_check(
		calculator_model_apply(&model,CALCULATOR_ACTION_EQUALS)==1&&
		!strcmp(model.display,"257")&&model.evaluated,
		"evaluate a dynamically grown expression"
	);
	complete=model.history_length==expression_length+2U;
	for(size_t index=0;complete&&index<expression_length;index++)
		complete=calculator_model_history(&model)[index]==(index&1U?'+':'1');
	calculator_test_check(
		complete&&!strcmp(calculator_model_history(&model)+expression_length," ="),
		"retain the complete dynamically grown expression in history"
	);
	storage=model.expression;
	capacity=model.expression_capacity;
	calculator_model_apply(&model,CALCULATOR_ACTION_CLEAR);
	calculator_model_apply(&model,CALCULATOR_ACTION_DIGIT_9);
	calculator_test_check(
		model.expression==storage&&model.expression_capacity==capacity&&
		!strcmp(calculator_model_expression(&model),"9")&&!calculator_model_history(&model)[0],
		"reuse dynamic storage after clearing the model"
	);
	calculator_model_destroy(&model);
	calculator_test_check(
		!model.expression&&!model.history&&!model.expression_capacity&&!model.history_capacity,
		"release dynamic expression and history storage"
	);
}

static void calculator_test_keyboard(void){
	calculator_keyboard keyboard={0};
	calculator_action action=CALCULATOR_ACTION_CLEAR;
	calculator_test_check(calculator_keyboard_translate(
		&keyboard,KEY_2,1,&action
	)==CALCULATOR_KEY_ACTION&&action==CALCULATOR_ACTION_DIGIT_2,
		"main keyboard digits map to calculator actions");
	calculator_test_check(calculator_keyboard_translate(
		&keyboard,KEY_LEFTSHIFT,1,&action
	)==CALCULATOR_KEY_NONE&&calculator_keyboard_translate(
		&keyboard,KEY_EQUAL,1,&action
	)==CALCULATOR_KEY_ACTION&&action==CALCULATOR_ACTION_ADD,
		"shifted equals maps to addition");
	calculator_test_check(calculator_keyboard_translate(
		&keyboard,KEY_LEFTSHIFT,0,&action
	)==CALCULATOR_KEY_NONE&&calculator_keyboard_translate(
		&keyboard,KEY_EQUAL,1,&action
	)==CALCULATOR_KEY_ACTION&&action==CALCULATOR_ACTION_EQUALS,
		"releasing shift restores the equals action");
	calculator_test_check(calculator_keyboard_translate(
		&keyboard,KEY_LEFTSHIFT,1,&action
	)==CALCULATOR_KEY_NONE&&calculator_keyboard_translate(
		&keyboard,KEY_5,1,&action
	)==CALCULATOR_KEY_ACTION&&action==CALCULATOR_ACTION_PERCENT&&
		calculator_keyboard_translate(&keyboard,KEY_LEFTSHIFT,0,&action)==CALCULATOR_KEY_NONE,
		"shifted five maps to percentage"
	);
	calculator_test_check(
		calculator_keyboard_translate(&keyboard,KEY_F9,1,&action)==CALCULATOR_KEY_ACTION&&
		action==CALCULATOR_ACTION_SIGN_TOGGLE,
		"function key nine toggles the current sign"
	);
	calculator_test_check(calculator_keyboard_translate(
		&keyboard,KEY_KPASTERISK,2,&action
	)==CALCULATOR_KEY_ACTION&&action==CALCULATOR_ACTION_MULTIPLY&&
		calculator_keyboard_translate(
			&keyboard,KEY_ESC,1,&action
		)==CALCULATOR_KEY_QUIT,
		"keypad repeats and escape expose production host actions");
	keyboard.shift_right=true;
	calculator_keyboard_reset(&keyboard);
	calculator_test_check(!keyboard.shift_left&&!keyboard.shift_right,
		"keyboard reset clears held modifiers after focus loss");
}

/* Taps the key a screen reader knows by name, as its user would. */
static void calculator_test_press(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&calculator_test_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	calculator_test_check(node!=NULL,"every key is published under its name");
	if(!node)return;
	window_fake_accessibility_action(&calculator_test_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	(void)aux_lv_window_dispatch_input(window);
}

/* The readout once LVGL has run what the keys queued. */
static const char*calculator_test_readout(calculator_ui*ui){
	aux_lv_tick(1);
	aux_lv_timer_handler();
	return lv_label_get_text(ui->result);
}

static int calculator_test_key(calculator_ui*ui,uint16_t code){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=1},
	};
	return calculator_ui_event(&event,ui);
}

static void calculator_test_window(void){
	struct aux_lv_window_create options={
		.width=CALCULATOR_TEST_WIDTH,
		.height=CALCULATOR_TEST_HEIGHT,
		.title="Calculator",
		.ops=&window_fake_ops,
		.ops_opaque=&calculator_test_mock,
	};
	static calculator_ui ui;
	aux_lv_window*window;
	lv_obj_t*screen;
	unsigned buttons=0;
	window_fake_init(&calculator_test_mock,CALCULATOR_TEST_WIDTH,CALCULATOR_TEST_HEIGHT);
	calculator_test_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	calculator_test_check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	calculator_test_check(window!=NULL,"open a calculator window");
	if(!window){window_fake_fini(&calculator_test_mock);return;}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	calculator_ui_init(&ui);
	calculator_ui_build(screen,&ui);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	calculator_test_check(
		aux_lv_window_present(window)==0&&calculator_test_mock.accessibility_sets==1&&
		!strcmp(lv_label_get_text(ui.result),"0"),
		"the first frame shows zero and publishes the keypad"
	);
	for(size_t index=0;index<calculator_test_mock.accessibility_count;index++)
		if(calculator_test_mock.accessibility_nodes[index].role==WINDOW_ACCESSIBILITY_ROLE_BUTTON)buttons++;
	calculator_test_check(
		buttons==CALCULATOR_BUTTON_COUNT&&
		window_fake_accessibility_find(&calculator_test_mock,"Toggle sign",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&calculator_test_mock,"Multiply",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&calculator_test_mock,"Backspace",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"keys showing signs are read by what they do"
	);
	calculator_test_press(window,"1");
	calculator_test_press(window,"Add");
	calculator_test_press(window,"2");
	calculator_test_press(window,"Equals");
	calculator_test_check(
		!strcmp(calculator_test_readout(&ui),"3")&&!strcmp(lv_label_get_text(ui.history),"1+2 ="),
		"keys evaluate an addition and the readout shows it"
	);
	calculator_test_press(window,"4");
	calculator_test_press(window,"Multiply");
	calculator_test_press(window,"5");
	calculator_test_check(
		!strcmp(calculator_test_readout(&ui),"4\xC3\x97""5")&&!lv_label_get_text(ui.history)[0],
		"the expression being typed shows operators as the signs on the keys"
	);
	calculator_test_check(
		calculator_test_key(&ui,KEY_ENTER)==AUX_LV_APP_EVENT_NONE&&!strcmp(calculator_test_readout(&ui),"20"),
		"the keyboard evaluates too"
	);
	calculator_test_press(window,"Divide");
	calculator_test_press(window,"0");
	calculator_test_press(window,"Equals");
	calculator_test_check(
		!strcmp(calculator_test_readout(&ui),"Cannot divide by zero"),
		"a division by zero is shown, not crashed on"
	);
	calculator_test_check(calculator_test_key(&ui,KEY_ESC)==AUX_LV_APP_EVENT_QUIT,"escape quits");
	calculator_ui_destroy(&ui);
	calculator_test_check(!ui.model.expression&&!ui.model.history,"the model's storage goes with the window");
	aux_lv_window_destroy(window);
	calculator_test_check(calculator_test_mock.closes==1,"destroy the calculator window cleanly");
	window_fake_fini(&calculator_test_mock);
}

/* Four keys of one width fill each row to both of its edges, in a row nobody sees. */
static void calculator_test_rows(aux_lv_script_ui*ui){
	static const char*const names[][4]={
		{"key_clear","key_sign","key_percent","key_backspace"},
		{"key_7","key_8","key_9","key_divide"},
		{"key_4","key_5","key_6","key_multiply"},
		{"key_1","key_2","key_3","key_subtract"},
		{"key_add","key_0","key_decimal","key_equals"},
	};
	lv_obj_t*readout=aux_lv_script_ui_find(ui,"readout");
	bool even=true,plain=true;
	for(size_t index=0;index<sizeof(names)/sizeof(names[0]);index++){
		lv_obj_t*first=aux_lv_script_ui_find(ui,names[index][0]),*row;
		lv_area_t area,edge[4];
		if(!first){even=false;break;}
		row=lv_obj_get_parent(first);
		lv_obj_update_layout(row);
		lv_obj_get_coords(row,&area);
		for(size_t key=0;key<4U;key++){
			lv_obj_t*object=aux_lv_script_ui_find(ui,names[index][key]);
			if(!object){even=false;continue;}
			lv_obj_get_coords(object,&edge[key]);
			if(LV_ABS(lv_area_get_width(&edge[key])-lv_area_get_width(&edge[0]))>1)even=false;
			if(key&&edge[key].x1<=edge[key-1U].x2)even=false;
		}
		if(edge[0].x1!=area.x1||LV_ABS(edge[3].x2-area.x2)>3||edge[3].x2>area.x2)even=false;
		if(lv_obj_has_flag(row,LV_OBJ_FLAG_SCROLLABLE)||
			lv_obj_get_style_border_width(row,LV_PART_MAIN))plain=false;
	}
	calculator_test_check(even,"four equal keys fill each row of the script view");
	calculator_test_check(plain,"a row of keys has no frame and does not scroll");
	calculator_test_check(readout&&lv_obj_get_style_bg_opa(readout,LV_PART_MAIN)==LV_OPA_COVER&&
		!lv_obj_get_style_border_width(readout,LV_PART_MAIN),"the readout is a filled panel");
}

static void calculator_test_script(void){
	static uint32_t pixels[360U*480U];
	calculator_script app;
	aux_lv_script_ui*ui;
	lv_display_t*display;
	lv_obj_t*button,*display_label,*invalid;
	lv_init();
	display=lv_display_create(360,480);
	calculator_test_check(display!=NULL,"script calculator creates a software display");
	if(!display){lv_deinit();return;}
	lv_display_set_color_format(display,LV_COLOR_FORMAT_ARGB8888);
	lv_display_set_buffers(display,pixels,NULL,sizeof(pixels),LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(display,calculator_test_flush_display);
	calculator_script_init(&app);
	calculator_script_build(lv_display_get_screen_active(display),&app);
	ui=calculator_script_ui(&app);
	calculator_test_check(ui&&!app.failed,"XML, CSS and Lua load into the calculator host");
	if(!ui){calculator_script_cleanup(&app);lv_display_delete(display);lv_deinit();return;}
	display_label=aux_lv_script_ui_find(ui,"display");
	calculator_test_check(display_label&&!
		strcmp(lv_label_get_text(display_label),"0"),"script view starts at zero");
	calculator_test_check(display_label&&lv_obj_get_style_text_align(display_label,LV_PART_MAIN)==
		LV_TEXT_ALIGN_RIGHT,"the script readout stands at the right edge");
	calculator_test_rows(ui);
	button=aux_lv_script_ui_find(ui,"key_1");
	calculator_test_check(button!=NULL,"named XML keys are available to the host");
	if(button){
		lv_area_t key,text;
		lv_obj_update_layout(button);
		lv_obj_get_coords(button,&key);
		lv_obj_get_coords(lv_obj_get_child(button,0),&text);
		calculator_test_check(
			LV_ABS(key.x1+key.x2-text.x1-text.x2)<=2&&LV_ABS(key.y1+key.y2-text.y1-text.y2)<=2,
			"the sign of a key stands in its middle");
		(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
		calculator_test_check(calculator_script_tick(&app)==0&&
			display_label&&!strcmp(lv_label_get_text(display_label),"1"),
			"a scripted key updates the readout");
	}
	button=aux_lv_script_ui_find(ui,"key_add");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	button=aux_lv_script_ui_find(ui,"key_2");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	button=aux_lv_script_ui_find(ui,"key_equals");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	{
		int tick=calculator_script_tick(&app);
		calculator_test_check(tick==0&&display_label&&
			!strcmp(lv_label_get_text(display_label),"3"),
		"script callbacks evaluate a basic expression");
	}
	button=aux_lv_script_ui_find(ui,"key_clear");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	button=aux_lv_script_ui_find(ui,"key_5");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	button=aux_lv_script_ui_find(ui,"key_percent");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	button=aux_lv_script_ui_find(ui,"key_equals");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	calculator_test_check(calculator_script_tick(&app)==0&&display_label&&
		!strcmp(lv_label_get_text(display_label),"0.05"),
		"the XML percent button applies a percentage through its Lua callback");
	button=aux_lv_script_ui_find(ui,"key_divide");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	button=aux_lv_script_ui_find(ui,"key_0");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	button=aux_lv_script_ui_find(ui,"key_equals");
	if(button)(void)lv_obj_send_event(button,LV_EVENT_CLICKED,NULL);
	calculator_test_check(calculator_script_tick(&app)==0&&display_label&&
		!strcmp(lv_label_get_text(display_label),"Cannot divide by zero"),
		"script division by zero reports an error");
	invalid=aux_lv_script_ui_find(ui,"key_invalid");
	if(invalid)(void)lv_obj_send_event(invalid,LV_EVENT_CLICKED,NULL);
	calculator_test_check(calculator_script_tick(&app)==0&&display_label&&
		!strcmp(lv_label_get_text(display_label),"Cannot divide by zero"),
		"an unknown scripted action is ignored safely");
	{
		struct window_event key={
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
			.input={.input_type=EV_KEY,.input_code=KEY_C,.input_value=1},
		};
		calculator_test_check(calculator_script_event(&key,&app)==AUX_LV_APP_EVENT_NONE&&
			calculator_script_tick(&app)==0&&display_label&&
			!strcmp(lv_label_get_text(display_label),"0"),
			"keyboard input reaches the scripted clear action");
	}
	errno=0;
	calculator_test_check(aux_lv_script_ui_find(ui,"missing")==NULL&&errno==ENOENT,
		"a missing XML object is rejected");
	calculator_script_cleanup(&app);
	calculator_test_check(!calculator_script_ui(&app),"script cleanup releases the bridge");
	lv_display_delete(display);
	lv_deinit();
	{
		script bad={.bus=-1};
		calculator_test_check(script_lua.init(&bad)==0,"Lua initializes for a negative load test");
		calculator_test_check(script_lua.eval(&bad,"this is not valid",17,"<bad.lua>",false)<0,
			"malformed calculator script is rejected");
		script_shutdown(&bad);script_lua.destroy(&bad);
	}
}

int main(void){
	calculator_test_model();
	calculator_test_long_model();
	calculator_test_keyboard();
	calculator_test_window();
	calculator_test_script();
	printf(
		"calculator selftest: %u failures\n",calculator_test_failures
	);
	return calculator_test_failures?1:0;
}
