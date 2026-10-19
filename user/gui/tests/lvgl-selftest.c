/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-window.h>
#include<gui/lvgl-evdev.h>
#include<gui/wm-protocol.h>
#include<gui/window-client.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<lvgl.h>
#include<linux/input-event-codes.h>
#include<sys/mman.h>

typedef struct mock_state mock_state;

struct mock_state{
	uint8_t pixels[240*(320*4+16)];
	struct window_ioctl_info info;
	bool created;
	unsigned present_count;
	unsigned damage_count;
	unsigned unmap_count;
	int damage_error;
	bool fail_map;
	struct window_event event;
	bool event_pending;
};

static mock_state mock;
static unsigned failures;
static unsigned button_clicks;
static unsigned observed_events;
static uint32_t observed_type;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_direct_evdev_wheel(
	aux_lv_window*window,lv_obj_t*scroll,int32_t expected_step
){
	struct input_event events[]={
		{.type=EV_REL,.code=REL_WHEEL,.value=-1},
		{.type=EV_REL,.code=REL_WHEEL_HI_RES,.value=-120},
		{.type=EV_SYN,.code=SYN_REPORT},
	};
	aux_lv_evdev input={
		.fd=-1,
		.width=320,
		.height=240,
		.pending_x=20,
		.pending_y=20,
		.has_rel=true,
	};
	int pipes[2],flags;
	ssize_t written;

	lv_obj_scroll_to_y(scroll,0,LV_ANIM_OFF);
	aux_lv_window_inject_pointer(window,20,20,false);
	if(pipe(pipes)<0){check(false,"direct evdev wheel test creates an event pipe");return;}
	flags=fcntl(pipes[0],F_GETFL,0);
	if(flags<0||fcntl(pipes[0],F_SETFL,flags|O_NONBLOCK)<0){
		check(false,"direct evdev wheel test configures nonblocking input");
		close(pipes[0]);
		close(pipes[1]);
		return;
	}
	input.fd=pipes[0];
	written=write(pipes[1],events,sizeof(events));
	check(written==(ssize_t)sizeof(events),"direct evdev wheel test queues one input frame");
	check(aux_lv_evdev_poll(&input,window)==(int)(sizeof(events)/sizeof(events[0]))&&
		lv_obj_get_scroll_y(scroll)==expected_step,
		"direct evdev prefers high-resolution wheel data without double scrolling");
	aux_lv_evdev_close(&input);
	close(pipes[1]);
}

static void test_direct_evdev_key(aux_lv_window*window,lv_obj_t*textarea){
	struct input_event events[]={
		{.type=EV_KEY,.code=KEY_X,.value=1},
		{.type=EV_KEY,.code=KEY_X,.value=0},
	};
	aux_lv_evdev input={.fd=-1};
	int pipes[2],flags;
	ssize_t written;

	lv_group_focus_obj(textarea);
	if(pipe(pipes)<0){check(false,"direct evdev key test creates an event pipe");return;}
	flags=fcntl(pipes[0],F_GETFL,0);
	if(flags<0||fcntl(pipes[0],F_SETFL,flags|O_NONBLOCK)<0){
		check(false,"direct evdev key test configures nonblocking input");
		close(pipes[0]);
		close(pipes[1]);
		return;
	}
	input.fd=pipes[0];
	written=write(pipes[1],events,sizeof(events));
	check(written==(ssize_t)sizeof(events),"direct evdev key test queues key events");
	check(aux_lv_evdev_poll(&input,window)==(int)(sizeof(events)/sizeof(events[0]))&&
		strcmp(lv_textarea_get_text(textarea),"ABc!x")==0,
		"direct evdev routes keyboard input when no custom key handler is installed");
	aux_lv_evdev_close(&input);
	close(pipes[1]);
}

static void button_clicked(lv_event_t*event){
	(void)event;
	button_clicks++;
}

static void observe_window_event(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	unsigned*count=opaque;
	(void)window;
	(*count)++;
	observed_type=event->type;
}

static void mock_input_event(const struct window_event*event){
	mock.event=*event;
	mock.event_pending=true;
}

static void dispatch_window_key(aux_lv_window*window,uint16_t code,int32_t value){
	/* As the kernel seat does: Caps Lock presses toggle the lock state every key carries. */
	static uint32_t locks;
	if(code==KEY_CAPSLOCK&&value==1)locks^=WINDOW_LOCK_CAPS;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_code=code,.input_value=value,.locks=locks},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock.event_pending,
		"LVGL dispatch accepts a keyboard event");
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
	mock_state*state=opaque;
	(void)fd;(void)length;
	if(state->fail_map){
		state->fail_map=false;
		errno=ENOMEM;
		return MAP_FAILED;
	}
	return state->pixels;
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
				WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE|
				WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS,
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
			.stride=(uint64_t)request->width*4+16,
			.buffer_size=((uint64_t)request->width*4+16)*request->height,
			.map_size=sizeof(state->pixels),
			.opacity=request->opacity,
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
		if(state->damage_error){
			errno=state->damage_error;
			state->damage_error=0;
			return -1;
		}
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

static void test_transparent_window(void){
	struct aux_lv_window_create options={
		.output=0,
		.x=10,
		.y=10,
		.width=320,
		.height=240,
		.title="lvgl-transparent-selftest",
		.disable_keypad=true,
		.start_hidden=true,
		.transparent=true,
		.ops=&mock_ops,
		.ops_opaque=&mock,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	bool clear=true;

	memset(&mock,0,sizeof(mock));
	memset(mock.pixels,0xff,sizeof(mock.pixels));
	window=aux_lv_window_create(&options);
	if(window)for(size_t index=0;index<(size_t)mock.info.buffer_size;index++)
		if(mock.pixels[index]){clear=false;break;}
	check(window&&mock.info.opacity==UINT8_MAX-1U&&clear&&!mock.present_count,
		"transparent LVGL windows preserve pixel alpha before their first frame");
	if(window){
		screen=aux_lv_window_screen(window);
		lv_obj_set_style_bg_opa(screen,LV_OPA_TRANSP,0);
		memset(mock.pixels,0xff,sizeof(mock.pixels));
		mock.info.generation++;
		mock_input_event(&(struct window_event){
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_CONFIGURE,
			.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
			.width=mock.info.width,
			.height=mock.info.height,
		});
		clear=aux_lv_window_dispatch_input(window)==0;
		for(size_t index=0;clear&&index<(size_t)mock.info.buffer_size;index++)
			if(mock.pixels[index])clear=false;
		check(clear,"transparent LVGL windows clear replacement mappings before redraw");
	}
	aux_lv_window_destroy(window);
}

static __attribute__((noinline)) void test_external_resize_recovery(
	aux_lv_window*window,lv_obj_t*screen
){
	lv_display_t*display=lv_obj_get_display(screen);
	lv_timer_t*refresh=lv_display_get_refr_timer(display);
	unsigned presents=mock.present_count;
	if(refresh)lv_timer_pause(refresh);
	mock.info.height=170;
	mock.info.buffer_size=mock.info.stride*mock.info.height;
	mock.info.generation++;
	mock.damage_error=EINVAL;
	check(aux_lv_window_refresh_rect(
		window,&(gui_rect){0,0,1,1}
	)==0&&aux_lv_window_client(window)->mapping_stale&&
		mock.present_count==presents,
		"LVGL retains a frame when damage discovers an external resize");
	check(aux_lv_window_poll(window,0)==0&&
		!aux_lv_window_client(window)->mapping_stale&&
		mock.unmap_count==4&&mock.present_count==presents+1,
		"LVGL remaps and redraws while its refresh timer is paused");
}

static __attribute__((noinline)) void test_configure_lifecycle(
	aux_lv_window*window,lv_obj_t*screen,const struct aux_lv_window_create*options
){
	mock.info.x=28;
	mock.info.y=36;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.x=28,
		.y=36,
		.width=320,
		.height=240,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmap_count==0,
		"move-only configure preserves the active LVGL mapping");
	mock.info.border_width=4;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.x=28,
		.y=36,
		.width=320,
		.height=240,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmap_count==0,
		"border and state configure preserves the active LVGL mapping");
	mock.info.width=300;
	mock.info.height=200;
	mock.info.stride=300U*sizeof(uint32_t)+16U;
	mock.info.buffer_size=mock.info.stride*mock.info.height;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.width=300,
		.height=200,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmap_count==1,
		"LVGL configure commits a validated replacement mapping");
	aux_lv_window_inject_pointer(window,1000,1000,false);
	{
		int32_t x=0,y=0;
		aux_lv_window_get_pointer(window,&x,&y,NULL);
		check(x==299&&y==199,"LVGL configure commits the new input bounds");
	}
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.width=300,
		.height=200,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmap_count==2,
		"same-size configure still remaps a replaced staging buffer");
	mock.info.width=280;
	mock.info.height=180;
	mock.info.stride=280U*sizeof(uint32_t)+16U;
	mock.info.buffer_size=mock.info.stride*mock.info.height;
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.width=300,
		.height=200,
	});
	check(aux_lv_window_dispatch_input(window)==0&&mock.unmap_count==3,
		"LVGL configure uses authoritative geometry when queued dimensions are stale");
	aux_lv_window_inject_pointer(window,1000,1000,false);
	{
		int32_t x=0,y=0;
		aux_lv_window_get_pointer(window,&x,&y,NULL);
		check(x==279&&y==179,"authoritative configure geometry updates input bounds");
	}
	test_external_resize_recovery(window,screen);
	mock.event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_DESTROYED,
	};
	mock.event_pending=true;
	check(aux_lv_window_poll(window,50)==0&&!mock.event_pending&&mock.created&&
		!aux_lv_window_client(window)->created,
		"LVGL poll stops cleanly after an external window destroy event");
	aux_lv_window_destroy(window);
	check(mock.unmap_count==5,
		"LVGL destroy releases the mapping after an external destroy event");
	memset(&mock,0,sizeof(mock));
	window=aux_lv_window_create(options);
	check(window!=NULL,"LVGL creates a second window for configure failure coverage");
	if(window){
		mock.info.width=280;
		mock.info.height=180;
		mock.info.stride=280U*sizeof(uint32_t)+16U;
		mock.info.buffer_size=mock.info.stride*mock.info.height;
		mock.fail_map=true;
		mock_input_event(&(struct window_event){
			.version=WINDOW_ABI_VERSION,
			.type=WINDOW_EVENT_CONFIGURE,
			.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
			.width=280,
			.height=180,
		});
		errno=0;
		check(aux_lv_window_dispatch_input(window)<0&&errno==ENOMEM&&mock.unmap_count==1,
			"LVGL configure propagates a replacement mapping failure");
		check(aux_lv_window_present(window)<0&&errno==EINVAL,
			"LVGL disables rendering after a failed configure transaction");
		aux_lv_window_destroy(window);
		check(mock.unmap_count==1,"LVGL does not reuse the invalidated mapping after failure");
	}
}

int main(void){
	aux_lv_window*window;
	lv_obj_t*screen;
	lv_obj_t*button;
	lv_obj_t*textarea;
	lv_obj_t*scroll;
	lv_obj_t*scroll_content;
	lv_group_t*group;
	int32_t wheel_step=0;
	struct aux_lv_window_create options={
		.output=0,
		.x=10,
		.y=10,
		.width=320,
		.height=240,
		.title="lvgl-selftest",
		.decorated=true,
		.ops=&mock_ops,
		.ops_opaque=&mock,
		.event_observer=observe_window_event,
		.event_opaque=&observed_events,
	};

	memset(&mock,0,sizeof(mock));
	check(aux_lv_init()==0,"lvgl initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL&&aux_lv_window_id(window)==42&&mock.created&&
		mock.info.border_width==WM_BORDER_WIDTH,
		"aux_lv_window creates the requested standard decoration border");
	screen=aux_lv_window_screen(window);
	check(screen!=NULL,"active LVGL screen is available");
	button=lv_button_create(screen);
	lv_obj_center(button);
	lv_obj_set_size(button,120,40);
	lv_obj_t*label=lv_label_create(button);
	lv_label_set_text(label,"OK");
	lv_obj_center(label);
	lv_obj_add_event_cb(button,button_clicked,LV_EVENT_CLICKED,NULL);
	textarea=lv_textarea_create(screen);
	lv_obj_set_pos(textarea,150,8);
	lv_obj_set_size(textarea,150,70);
	scroll=lv_obj_create(screen);
	lv_obj_set_pos(scroll,8,8);
	lv_obj_set_size(scroll,120,100);
	lv_obj_set_scroll_dir(scroll,LV_DIR_ALL);
	scroll_content=lv_obj_create(scroll);
	lv_obj_set_size(scroll_content,360,360);
	lv_obj_update_layout(screen);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&mock.present_count>=1,
		"LVGL flush path damages and presents through window-client");
	if(window){
		bool padding_clean=true;
		size_t stride=(size_t)(mock.info.stride/sizeof(uint32_t));
		const uint32_t*pixels=(const uint32_t*)mock.pixels;
		for(size_t row=0;row<mock.info.height;row++)
			if(pixels[row*stride+mock.info.width]!=0xff1e2430U)
				padding_clean=false;
		check(padding_clean,"LVGL partial flush preserves padded framebuffer columns");
	}
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={.node_id=7,.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE},
	});
	check(aux_lv_window_dispatch_input(window)==0&&observed_events==1&&
		observed_type==WINDOW_EVENT_ACCESSIBILITY_ACTION,
		"LVGL exposes non-input window events to the application observer");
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
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_LEAVE,
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.local_x=160,.local_y=120,.input_code=BTN_LEFT,.input_value=0},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==1,
		"pointer leave cancels a pressed LVGL control without activation");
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
		.type=WINDOW_EVENT_TOUCH_DOWN,
		.input={.local_x=160,.local_y=120,.slot=9,.input_code=BTN_TOUCH,.input_value=1},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_CANCEL,
		.input={.local_x=160,.local_y=120,.slot=9,.input_code=BTN_TOUCH},
	});
	(void)aux_lv_window_dispatch_input(window);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_TOUCH_UP,
		.input={.local_x=160,.local_y=120,.slot=9,.input_code=BTN_TOUCH},
	});
	check(aux_lv_window_dispatch_input(window)==0&&button_clicks==3,
		"touch cancellation suppresses activation from the matching slot");
	group=lv_obj_get_group(button);
	check(group&&lv_obj_get_group(textarea)==group,
		"interactive LVGL controls join the window input group");
	lv_group_focus_obj(button);
	dispatch_window_key(window,KEY_ENTER,1);
	dispatch_window_key(window,KEY_ENTER,0);
	check(button_clicks==4,"keyboard Enter activates the focused LVGL button");
	dispatch_window_key(window,KEY_ENTER,1);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_RESET,
	});
	(void)aux_lv_window_dispatch_input(window);
	dispatch_window_key(window,KEY_ENTER,0);
	check(button_clicks==4,"keyboard reset cancels a held Enter without activation");
	dispatch_window_key(window,KEY_TAB,1);
	dispatch_window_key(window,KEY_TAB,0);
	check(lv_group_get_focused(group)==textarea,"Tab focuses the next LVGL control");
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	dispatch_window_key(window,KEY_TAB,1);
	dispatch_window_key(window,KEY_TAB,0);
	dispatch_window_key(window,KEY_LEFTSHIFT,0);
	check(lv_group_get_focused(group)==button,"Shift+Tab focuses the previous LVGL control");
	lv_group_focus_obj(textarea);
	lv_textarea_set_text(textarea,"");
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	dispatch_window_key(window,KEY_A,1);
	dispatch_window_key(window,KEY_A,0);
	dispatch_window_key(window,KEY_LEFTSHIFT,0);
	dispatch_window_key(window,KEY_CAPSLOCK,1);
	dispatch_window_key(window,KEY_CAPSLOCK,0);
	dispatch_window_key(window,KEY_B,1);
	dispatch_window_key(window,KEY_B,0);
	dispatch_window_key(window,KEY_RIGHTSHIFT,1);
	dispatch_window_key(window,KEY_C,1);
	dispatch_window_key(window,KEY_C,0);
	dispatch_window_key(window,KEY_RIGHTSHIFT,0);
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	dispatch_window_key(window,KEY_1,1);
	dispatch_window_key(window,KEY_1,0);
	dispatch_window_key(window,KEY_LEFTSHIFT,0);
	check(strcmp(lv_textarea_get_text(textarea),"ABc!")==0,
		"Linux QWERTY mapping applies Shift, Caps Lock, and shifted punctuation");
	dispatch_window_key(window,KEY_CAPSLOCK,1);
	dispatch_window_key(window,KEY_CAPSLOCK,0);
	test_direct_evdev_key(window,textarea);
	dispatch_window_key(window,KEY_LEFTSHIFT,1);
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_RESET,
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock.event_pending,
		"LVGL dispatch releases keypad modifiers on keyboard reset");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_AXIS,
		.input={
			.local_x=20,.local_y=20,.input_type=EV_REL,
			.input_code=REL_WHEEL,.input_value=-1,
		},
	});
	check(aux_lv_window_dispatch_input(window)==0&&!mock.event_pending&&
		(wheel_step=lv_obj_get_scroll_y(scroll))>0,
		"window pointer wheel scrolls the LVGL object under the pointer");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_AXIS,
		.input={
			.local_x=20,.local_y=20,.input_type=EV_REL,
			.input_code=REL_WHEEL_HI_RES,.input_value=120,
		},
	});
	check(aux_lv_window_dispatch_input(window)==0&&lv_obj_get_scroll_y(scroll)==0,
		"high-resolution window wheel input uses Linux 120-unit detents");
	mock_input_event(&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_AXIS,
		.input={
			.local_x=20,.local_y=20,.input_type=EV_REL,
			.input_code=REL_HWHEEL,.input_value=-1,
		},
	});
	check(aux_lv_window_dispatch_input(window)==0&&lv_obj_get_scroll_x(scroll)>0,
		"horizontal window wheel input scrolls the LVGL object under the pointer");
	test_direct_evdev_wheel(window,scroll,wheel_step);
	test_configure_lifecycle(window,screen,&options);
	test_transparent_window();
	if(failures){
		printf("%u lvgl selftest failure(s)\n",failures);
		return 1;
	}
	puts("gui-lvgl-selftest passed");
	return 0;
}
