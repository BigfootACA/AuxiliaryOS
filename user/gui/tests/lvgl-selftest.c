/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-window.h>
#include<gui/window-client.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<lvgl.h>
#include<linux/input-event-codes.h>

typedef struct mock_state mock_state;

struct mock_state{
	uint8_t pixels[320*240*4];
	struct window_ioctl_info info;
	bool created;
	unsigned present_count;
	unsigned damage_count;
	unsigned unmap_count;
	struct window_event event;
	bool event_pending;
};

static mock_state mock;
static unsigned failures;
static unsigned button_clicks;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void button_clicked(lv_event_t*event){
	(void)event;
	button_clicks++;
}

static void mock_input_event(const struct window_event*event){
	mock.event=*event;
	mock.event_pending=true;
}

static int mock_open(void*opaque,const char*path,int flags){
	(void)opaque;(void)path;(void)flags;
	return 3;
}

static int mock_close(void*opaque,int fd){
	(void)opaque;(void)fd;
	return 0;
}

static void*mock_map(void*opaque,int fd,size_t length){
	(void)fd;(void)length;
	return ((mock_state*)opaque)->pixels;
}

static int mock_unmap(void*opaque,void*address,size_t length){
	mock_state*state=opaque;
	(void)address;(void)length;
	state->unmap_count++;
	return 0;
}

static ssize_t mock_read(void*opaque,int fd,void*buffer,size_t length){
	mock_state*state=opaque;
	if(state->event_pending&&length>=sizeof(state->event)){
		memcpy(buffer,&state->event,sizeof(state->event));
		state->event_pending=false;
		return sizeof(state->event);
	}
	(void)fd;(void)buffer;(void)length;
	errno=EAGAIN;
	return -1;
}

static int mock_wait(void*opaque,int fd,int timeout_ms){
	mock_state*state=opaque;
	(void)fd;(void)timeout_ms;
	if(state->event_pending)return 1;
	errno=EAGAIN;
	return 0;
}

static int mock_ioctl(void*opaque,int fd,unsigned long action,void*value){
	mock_state*state=opaque;
	(void)fd;
	switch(action){
	case WINDOW_IOC_GET_CAPS:
		*(struct window_ioctl_caps*)value=(struct window_ioctl_caps){
			.version=WINDOW_ABI_VERSION,
			.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
				WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE,
			.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888),
			.width=1024,
			.height=768,
			.preferred_format=WINDOW_FORMAT_ARGB8888,
		};
		return 0;
	case WINDOW_IOC_CREATE:{
		struct window_ioctl_create*request=value;
		state->created=true;
		request->id=42;
		state->info=(struct window_ioctl_info){
			.version=WINDOW_ABI_VERSION,
			.id=42,
			.width=request->width,
			.height=request->height,
			.format=request->format,
			.border_width=request->border_width,
			.stride=(uint64_t)request->width*4,
			.buffer_size=(uint64_t)request->width*request->height*4,
			.map_size=sizeof(state->pixels),
			.opacity=255,
			.generation=1,
		};
		return 0;
	}
	case WINDOW_IOC_GET_INFO:
		*(struct window_ioctl_info*)value=state->info;
		return 0;
	case WINDOW_IOC_SET_TITLE:
		return 0;
	case WINDOW_IOC_DAMAGE:
		state->damage_count++;
		return 0;
	case WINDOW_IOC_PRESENT:
		state->present_count++;
		((struct window_ioctl_present*)value)->frame=state->present_count;
		return 0;
	case WINDOW_IOC_DESTROY:
		state->created=false;
		return 0;
	default:
		errno=ENOTTY;
		return -1;
	}
}

static const gui_window_client_ops mock_ops={
	.open=mock_open,
	.close=mock_close,
	.ioctl=mock_ioctl,
	.map=mock_map,
	.unmap=mock_unmap,
	.read=mock_read,
	.wait=mock_wait,
};

int main(void){
	aux_lv_window*window;
	lv_obj_t*screen;
	lv_obj_t*button;
	struct aux_lv_window_create options={
		.output=0,
		.x=10,
		.y=10,
		.width=320,
		.height=240,
		.title="lvgl-selftest",
		.ops=&mock_ops,
		.ops_opaque=&mock,
	};

	memset(&mock,0,sizeof(mock));
	check(aux_lv_init()==0,"lvgl initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL&&aux_lv_window_id(window)==42&&mock.created&&
		mock.info.border_width==0,
		"aux_lv_window creates a borderless surface");
	screen=aux_lv_window_screen(window);
	check(screen!=NULL,"active LVGL screen is available");
	button=lv_button_create(screen);
	lv_obj_center(button);
	lv_obj_set_size(button,120,40);
	lv_obj_t*label=lv_label_create(button);
	lv_label_set_text(label,"OK");
	lv_obj_center(label);
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&mock.present_count>=1,
		"LVGL flush path damages and presents through window-client");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock.event_pending,
		"LVGL dispatch accepts a pointer press");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_CANCEL,
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock.event_pending,
		"LVGL dispatch accepts a pointer cancellation");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock.event_pending&&button_clicks==0,
		"cancelled pointer presses do not activate a stale LVGL control");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==1,
		"a fresh pointer press still activates the LVGL control");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=4,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=10,.local_y=10,.slot=5,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_CANCEL,
		.input={.local_x=10,.local_y=10,.slot=5,.input_code=BTN_TOUCH},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=160,.local_y=120,.slot=4,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==2,
		"secondary touch slots do not cancel the active LVGL press");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=7,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_MOTION,
		.flags=WINDOW_EVENT_OVERFLOW,
		.input={.local_x=160,.local_y=120,.slot=7},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=160,.local_y=120,.slot=7,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==2,
		"overflow cancels an incomplete LVGL touch press");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=8,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=160,.local_y=120,.slot=8,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==3,
		"a fresh LVGL touch press works after overflow recovery");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_code=KEY_A,.input_value=1},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock.event_pending,
		"LVGL dispatch accepts a keyboard press");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_RESET,
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock.event_pending,
		"LVGL dispatch releases keypad state on keyboard reset");
	mock.event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_DESTROYED,
	};
	mock.event_pending=true;
	check(aux_lv_window_poll(window,50)==0&&!mock.event_pending&&mock.created&&
		!aux_lv_window_client(window)->created,
		"LVGL poll stops cleanly after an external window destroy event");
	aux_lv_window_destroy(window);
	check(mock.unmap_count==1,
		"LVGL destroy releases the mapping after an external destroy event");
	if(failures){
		printf("%u lvgl selftest failure(s)\n",failures);
		return 1;
	}
	puts("gui-lvgl-selftest passed");
	return 0;
}
