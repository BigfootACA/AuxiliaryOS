/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../calculator-private.h"
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<sys/mman.h>
#include<stdio.h>
#include<string.h>

#define CALCULATOR_TEST_FD 61
#define CALCULATOR_TEST_WIDTH 480U
#define CALCULATOR_TEST_HEIGHT 640U
#define CALCULATOR_TEST_LONG_TERMS 257U

typedef struct calculator_window_mock calculator_window_mock;

struct calculator_window_mock{
	struct window_ioctl_caps caps;
	struct window_ioctl_info info;
	uint8_t pixels[CALCULATOR_TEST_WIDTH*CALCULATOR_TEST_HEIGHT*4];
	unsigned opens;
	unsigned closes;
	unsigned creates;
	unsigned destroys;
	unsigned maps;
	unsigned unmaps;
	unsigned remaps;
	unsigned damages;
	unsigned presents;
	bool title_before_create;
	char title[WINDOW_TITLE_MAX];
};

static unsigned calculator_test_failures;
static calculator_window_mock calculator_test_mock;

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

static void calculator_test_layout(void){
	calculator_layout layout;
	gui_theme theme;
	gui_theme_default(&theme);
	calculator_test_check(
		calculator_layout_compute(&layout,480,640,&theme)==0&&
		layout.buttons[CALCULATOR_BUTTON_COUNT-1].width>0&&
		calculator_buttons[1].action==CALCULATOR_ACTION_SIGN_TOGGLE&&
		calculator_buttons[2].action==CALCULATOR_ACTION_PERCENT,
		"compute a desktop keypad layout"
	);
	calculator_test_check(
		calculator_layout_compute(&layout,240,320,&theme)==0&&layout.compact&&
		layout.buttons[0].height>0,
		"compute a compact layout for a small window"
	);
	calculator_test_check(
		calculator_layout_hit(&layout,(gui_point){
			layout.buttons[0].x+1,layout.buttons[0].y+1
		})==0,
		"hit test the first button"
	);
}

static void calculator_test_output_indices(void){
	calculator_config config={.output=WINDOW_OUTPUT_INDEX_MAX};
	static calculator_app app;

	calculator_test_check(
		calculator_app_init(&app,&config)==0&&app.output==WINDOW_OUTPUT_INDEX_MAX,
		"accept the maximum usable output index"
	);
	calculator_test_check(calculator_app_destroy(&app)==0,"destroy an unopen calculator application");
	config.output=UINT32_MAX;
	errno=0;
	calculator_test_check(
		calculator_app_init(&app,&config)<0&&errno==EINVAL,
		"reject the reserved output index sentinel"
	);
}

static void calculator_test_window_reset(calculator_window_mock*mock){
	memset(mock,0,sizeof(*mock));
	mock->caps=(struct window_ioctl_caps){
		.version=WINDOW_ABI_VERSION,
		.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
			WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE|
			WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS,
		.output_index=0,
		.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888),
		.width=CALCULATOR_TEST_WIDTH,
		.height=CALCULATOR_TEST_HEIGHT,
		.preferred_format=WINDOW_FORMAT_ARGB8888,
		.output_generation=1,
	};
}

static int calculator_test_window_open(void*opaque,const char*path,int flags){
	calculator_window_mock*mock=opaque;
	if(strcmp(path,"/dev/window0")||!(flags&O_RDWR)){errno=EINVAL;return -1;}
	mock->opens++;
	return CALCULATOR_TEST_FD;
}

static int calculator_test_window_close(void*opaque,int fd){
	calculator_window_mock*mock=opaque;
	if(fd!=CALCULATOR_TEST_FD){errno=EBADF;return -1;}
	mock->closes++;
	return 0;
}

static int calculator_test_window_ioctl(void*opaque,int fd,unsigned long action,void*value){
	calculator_window_mock*mock=opaque;
	if(fd!=CALCULATOR_TEST_FD){errno=EBADF;return -1;}
	switch(action){
	case WINDOW_IOC_GET_CAPS:*(struct window_ioctl_caps*)value=mock->caps;return 0;
	case WINDOW_IOC_CREATE:{
		struct window_ioctl_create*request=value;
		mock->title_before_create=mock->title[0]!=0;
		request->id=17;
		mock->info=(struct window_ioctl_info){
			.version=WINDOW_ABI_VERSION,
			.flags=request->flags,
			.id=request->id,
			.desktop_id=request->desktop_id,
			.width=request->width,
			.height=request->height,
			.frame_width=request->width+2,
			.frame_height=request->height+2,
			.border_width=request->border_width,
			.format=request->format,
			.stride=(uint64_t)request->width*4,
			.buffer_size=(uint64_t)request->width*request->height*4,
			.map_size=(uint64_t)request->width*request->height*4,
			.generation=1,
		};
		mock->creates++;
		return 0;
	}
	case WINDOW_IOC_GET_INFO:*(struct window_ioctl_info*)value=mock->info;return 0;
	case WINDOW_IOC_SET_TITLE:strlcpy(mock->title,((struct window_ioctl_title*)value)->title,sizeof(mock->title));return 0;
	case WINDOW_IOC_DAMAGE:mock->damages++;return 0;
	case WINDOW_IOC_PRESENT:mock->presents++;((struct window_ioctl_present*)value)->frame=mock->presents;return 0;
	case WINDOW_IOC_DESTROY:mock->destroys++;return 0;
	default:errno=ENOTTY;return -1;
	}
}

static void*calculator_test_window_map(void*opaque,int fd,size_t length){
	calculator_window_mock*mock=opaque;
	if(fd!=CALCULATOR_TEST_FD||length>sizeof(mock->pixels)){errno=ENOMEM;return MAP_FAILED;}
	mock->maps++;
	return mock->pixels;
}

static int calculator_test_window_unmap(void*opaque,void*address,size_t length){
	calculator_window_mock*mock=opaque;
	(void)length;
	if(address!=mock->pixels){errno=EINVAL;return -1;}
	mock->unmaps++;
	return 0;
}

static ssize_t calculator_test_window_read(void*opaque,int fd,void*buffer,size_t length){
	(void)opaque,(void)buffer,(void)length;
	if(fd!=CALCULATOR_TEST_FD){errno=EBADF;return -1;}
	errno=EAGAIN;
	return -1;
}

static int calculator_test_window_wait(void*opaque,int fd,int timeout_ms){
	(void)opaque,(void)timeout_ms;
	if(fd!=CALCULATOR_TEST_FD){errno=EBADF;return -1;}
	return 0;
}

static const gui_window_client_ops calculator_test_window_ops={
	.open=calculator_test_window_open,
	.close=calculator_test_window_close,
	.ioctl=calculator_test_window_ioctl,
	.map=calculator_test_window_map,
	.unmap=calculator_test_window_unmap,
	.read=calculator_test_window_read,
	.wait=calculator_test_window_wait,
};

static void calculator_test_events(void){
	calculator_config config={
		.window_ops=&calculator_test_window_ops,
		.window_opaque=&calculator_test_mock,
	};
	static calculator_app app;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.input_code=BTN_LEFT,.input_value=1},
	};
	calculator_test_window_reset(&calculator_test_mock);
	calculator_test_check(
		calculator_app_init(&app,&config)==0&&calculator_app_open(&app)==0,
		"open and render a calculator window"
	);
	calculator_test_check(
		calculator_test_mock.opens==1&&calculator_test_mock.creates==1&&
		calculator_test_mock.maps==1&&calculator_test_mock.presents==1&&
		calculator_test_mock.title_before_create&&
		!strcmp(calculator_test_mock.title,"Calculator"),
		"configure title before creation and present the initial frame"
	);
	calculator_test_check(
		calculator_accessibility_build(&app)==0&&app.accessibility_tree.count==
		CALCULATOR_ACCESSIBILITY_NODE_COUNT&&
		gui_accessibility_find(&app.accessibility_tree,
			CALCULATOR_ACCESSIBILITY_BUTTON_BASE+12)->role==GUI_ACCESSIBILITY_ROLE_BUTTON&&
		!strcmp(gui_accessibility_find(&app.accessibility_tree,
			CALCULATOR_ACCESSIBILITY_BUTTON_BASE+1)->name,"Toggle sign")&&
		!strcmp(gui_accessibility_find(&app.accessibility_tree,
			CALCULATOR_ACCESSIBILITY_BUTTON_BASE+2)->name,"Percentage"),
		"build a semantic tree for the calculator window"
	);
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=CALCULATOR_ACCESSIBILITY_BUTTON_BASE+12,
			.action=WINDOW_ACCESSIBILITY_ACTION_FOCUS,
		},
	};
	calculator_test_check(
		calculator_handle_event(&app,&event)==1&&
		app.accessibility_focused_button==12,
		"focus a keypad button from an accessibility action"
	);
	calculator_test_check(
		calculator_accessibility_build(&app)==0&&
		(gui_accessibility_find(&app.accessibility_tree,
			CALCULATOR_ACCESSIBILITY_BUTTON_BASE+12)->state&
			GUI_ACCESSIBILITY_STATE_FOCUSED),
		"publish the focused keypad button in the semantic tree"
	);
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE;
	calculator_test_check(
		calculator_handle_event(&app,&event)==1&&!strcmp(calculator_model_expression(&app.model),"1"),
		"activate a keypad button from an accessibility action"
	);
	calculator_model_apply(&app.model,CALCULATOR_ACTION_CLEAR);
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={
			.local_x=app.layout.buttons[12].x+1,
			.local_y=app.layout.buttons[12].y+1,
			.input_code=BTN_LEFT,
			.input_value=1,
		},
	};
	calculator_test_check(calculator_handle_event(&app,&event)==1,"press a keypad button");
	event.input.input_value=0;
	calculator_test_check(
		calculator_handle_event(&app,&event)==1&&!strcmp(calculator_model_expression(&app.model),"1"),
		"release a keypad digit and apply its action"
	);
	event.input.input_value=1;
	event.input.local_x=app.layout.buttons[19].x+1;
	event.input.local_y=app.layout.buttons[19].y+1;
	calculator_handle_event(&app,&event);
	event.input.input_value=0;
	calculator_test_check(
		calculator_handle_event(&app,&event)==1&&!strcmp(calculator_model_expression(&app.model),"1+"),
		"release an operator button after a digit"
	);
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=KEY_1,.input_value=1},
	};
	calculator_test_check(calculator_handle_event(&app,&event)==1,"accept a focused keyboard digit");
	event.input.input_code=KEY_ENTER;
	calculator_test_check(
		calculator_handle_event(&app,&event)==1&&app.model.display[0],
		"evaluate from the keyboard"
	);
	event=(struct window_event){.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_CONFIGURE};
	calculator_test_check(
		calculator_handle_event(&app,&event)==0&&calculator_test_mock.unmaps==0&&
		calculator_test_mock.maps==1,
		"state-only configure preserves the calculator canvas mapping"
	);
	calculator_test_mock.info.width=240;
	calculator_test_mock.info.height=320;
	calculator_test_mock.info.frame_width=242;
	calculator_test_mock.info.frame_height=322;
	calculator_test_mock.info.stride=240*4;
	calculator_test_mock.info.buffer_size=240*320*4;
	calculator_test_mock.info.map_size=240*320*4;
	calculator_test_mock.info.generation++;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
	};
	calculator_test_check(
		calculator_handle_event(&app,&event)==1&&calculator_test_mock.unmaps==1&&
		calculator_test_mock.maps==2&&app.canvas.width==240&&app.canvas.height==320,
		"remap the canvas to authoritative configure dimensions"
	);
	calculator_test_check(
		calculator_render(&app)==1&&app.layout.compact&&
		app.layout.buttons[CALCULATOR_BUTTON_COUNT-1].y+
		(int32_t)app.layout.buttons[CALCULATOR_BUTTON_COUNT-1].height<=320,
		"recompute a bounded compact layout after resize"
	);
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.slot=2,.local_x=app.layout.buttons[0].x+1,.local_y=app.layout.buttons[0].y+1},
	};
	calculator_test_check(calculator_handle_event(&app,&event)==1,"accept a touch press");
	event.type=WINDOW_EVENT_TOUCH_UP;
	calculator_test_check(calculator_handle_event(&app,&event)==1,"accept a touch release");
	calculator_test_check(
		calculator_app_destroy(&app)==0&&calculator_test_mock.destroys==1&&
		calculator_test_mock.closes==1&&!app.model.expression&&!app.model.history,
		"destroy calculator window cleanly");
}

int main(void){
	calculator_test_model();
	calculator_test_long_model();
	calculator_test_keyboard();
	calculator_test_layout();
	calculator_test_output_indices();
	calculator_test_events();
	printf(
		"calculator selftest: %u failures\n",calculator_test_failures
	);
	return calculator_test_failures?1:0;
}
