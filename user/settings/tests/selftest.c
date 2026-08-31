/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../settings-private.h"
#include"../preferences.h"
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<net/if.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/un.h>

#define MOCK_WINDOW_FD 70
#define MOCK_WIDTH 800U
#define MOCK_HEIGHT 600U

typedef struct settings_window_mock settings_window_mock;
typedef struct settings_preferences_mock settings_preferences_mock;

struct settings_window_mock{
	struct window_ioctl_caps caps;
	struct window_ioctl_info info;
	uint8_t pixels[MOCK_WIDTH*MOCK_HEIGHT*4];
	unsigned opens;
	unsigned closes;
	unsigned creates;
	unsigned destroys;
	unsigned maps;
	unsigned unmaps;
	unsigned damages;
	unsigned presents;
};

struct settings_preferences_mock{
	shell_prefs saved;
	unsigned saves;
	unsigned notifications;
	int save_error;
	int notify_error;
};

static unsigned failures;
static unsigned network_calls;
static unsigned system_calls;
static settings_window_mock window_mock;
static settings_preferences_mock preferences_mock;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int mock_preferences_save(void*opaque,const shell_prefs*prefs){
	settings_preferences_mock*state=opaque;
	state->saves++;
	if(state->save_error){errno=state->save_error;return -1;}
	state->saved=*prefs;
	return 0;
}

static int mock_preferences_notify(void*opaque){
	settings_preferences_mock*state=opaque;
	state->notifications++;
	if(state->notify_error){errno=state->notify_error;return -1;}
	return 0;
}

static const settings_preferences_ops mock_preferences_ops={
	.save=mock_preferences_save,
	.notify=mock_preferences_notify,
};

static void test_preferences_wm_socket(void){
	char path[UNIX_PATH_MAX],long_path[UNIX_PATH_MAX+1];
	check(settings_preferences_wm_socket(
		0,NULL,path,sizeof(path)
	)==0&&!strcmp(path,"/tmp/wm.sock"),
		"default settings notifications target the primary output manager");
	check(settings_preferences_wm_socket(
		17,NULL,path,sizeof(path)
	)==0&&!strcmp(path,"/tmp/wm.sock.17"),
		"nonzero outputs select their matching window-manager socket");
	check(settings_preferences_wm_socket(
		17,"/run/custom-settings.sock",path,sizeof(path)
	)==0&&!strcmp(path,"/run/custom-settings.sock"),
		"an explicit settings socket overrides output-derived routing");
	errno=0;
	check(settings_preferences_wm_socket(
		0,"",path,sizeof(path)
	)<0&&errno==EINVAL,"empty explicit settings sockets are rejected");
	memset(long_path,'x',sizeof(long_path)-1),long_path[sizeof(long_path)-1]=0;
	errno=0;
	check(settings_preferences_wm_socket(
		0,long_path,path,sizeof(path)
	)<0&&errno==ENAMETOOLONG,"settings socket paths cannot exceed the UNIX ABI limit");
}

static void test_preferences_commit(void){
	shell_prefs current,previous;
	char status[128];
	check(settings_preferences_step_dpi(75,false)==72&&
		settings_preferences_step_dpi(475,true)==480&&
		settings_preferences_step_dpi(72,false)==72&&
		settings_preferences_step_dpi(480,true)==480,
		"DPI steps clamp irregular and boundary values to the valid range");
	shell_prefs_init(&previous);
	current=previous,current.theme=SHELL_PREFS_THEME_LIGHT;
	memset(&preferences_mock,0,sizeof(preferences_mock));
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)==0&&current.theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.saved.theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.saves==1&&preferences_mock.notifications==1&&
		!strcmp(status,"Saved"),"preference commit saves and notifies once");
	current.theme=SHELL_PREFS_THEME_HIGH_CONTRAST;
	preferences_mock.save_error=EROFS;
	errno=0;
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)<0&&errno==EROFS&&current.theme==previous.theme&&
		preferences_mock.notifications==1&&strstr(status,"Save failed"),
		"preference save failure rolls the visible value back");
	current.theme=SHELL_PREFS_THEME_LIGHT;
	preferences_mock.save_error=0,preferences_mock.notify_error=ENOENT;
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)==1&&current.theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.saved.theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.notifications==2&&strstr(status,"reload failed"),
		"notification failure keeps the value already saved on disk");
}

static int mock_network(void*opaque,settings_network_info*info){
	(void)opaque;
	network_calls++;
	*info=(settings_network_info){
		.count=1,
		.interfaces[0]={
			.index=2,
			.flags=IFF_UP|IFF_RUNNING,
			.mtu=1500,
			.name="eth0",
			.ipv4="10.0.2.15",
			.netmask="255.255.255.0",
			.mac={0x52,0x55,0x0a,0x00,0x02,0x0f},
			.address_valid=true,
			.mac_valid=true,
		},
	};
	return 0;
}

static int mock_system(void*opaque,settings_system_info*info){
	(void)opaque;
	system_calls++;
	*info=(settings_system_info){
		.sysname="AuxiliaryOS",
		.nodename="settings-test",
		.release="1.0",
		.version="test",
		.machine="aarch64",
		.cpu_name="QEMU Virtual CPU",
		.memory_total_kib=1024*1024,
		.memory_free_kib=512*1024,
		.memory_available_kib=768*1024,
		.cpu_count=4,
	};
	return 0;
}

static const settings_backend_ops mock_backend={
	.network=mock_network,
	.system=mock_system,
};

static void mock_window_reset(void){
	memset(&window_mock,0,sizeof(window_mock));
	window_mock.caps=(struct window_ioctl_caps){
		.version=WINDOW_ABI_VERSION,
		.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
			WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT,
		.output_index=0,
		.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888),
		.width=MOCK_WIDTH,
		.height=MOCK_HEIGHT,
		.preferred_format=WINDOW_FORMAT_ARGB8888,
		.output_generation=1,
	};
}

static int mock_window_open(void*opaque,const char*path,int flags){
	settings_window_mock*state=opaque;
	if(strcmp(path,"/dev/window0")||(flags&(O_RDWR|O_CLOEXEC))!=(O_RDWR|O_CLOEXEC)){
		errno=EINVAL;
		return -1;
	}
	state->opens++;
	return MOCK_WINDOW_FD;
}

static int mock_window_close(void*opaque,int fd){
	settings_window_mock*state=opaque;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	state->closes++;
	return 0;
}

static int mock_window_create(
	settings_window_mock*state,struct window_ioctl_create*request
){
	request->id=23;
	state->info=(struct window_ioctl_info){
		.version=WINDOW_ABI_VERSION,
		.flags=request->flags,
		.id=request->id,
		.desktop_id=request->desktop_id,
		.x=request->x,
		.y=request->y,
		.width=request->width,
		.height=request->height,
		.frame_width=request->width+request->border_width*2,
		.frame_height=request->height+request->border_width*2,
		.border_width=request->border_width,
		.format=request->format,
		.border_argb=request->border_argb,
		.opacity=request->opacity,
		.stride=(uint64_t)request->width*4,
		.buffer_size=(uint64_t)request->width*request->height*4,
		.map_size=(uint64_t)request->width*request->height*4,
		.generation=1,
	};
	state->creates++;
	return 0;
}

static int mock_window_ioctl(
	void*opaque,int fd,unsigned long action,void*value
){
	settings_window_mock*state=opaque;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	switch(action){
	case WINDOW_IOC_GET_CAPS:*(struct window_ioctl_caps*)value=state->caps;return 0;
	case WINDOW_IOC_CREATE:return mock_window_create(state,value);
	case WINDOW_IOC_GET_INFO:*(struct window_ioctl_info*)value=state->info;return 0;
	case WINDOW_IOC_DAMAGE:state->damages++;return 0;
	case WINDOW_IOC_PRESENT:
		state->presents++;
		((struct window_ioctl_present*)value)->frame=state->presents;
		return 0;
	case WINDOW_IOC_DESTROY:state->destroys++;return 0;
	default:errno=ENOTTY;return -1;
	}
}

static void*mock_window_map(void*opaque,int fd,size_t length){
	settings_window_mock*state=opaque;
	if(fd!=MOCK_WINDOW_FD||length>sizeof(state->pixels)){errno=ENOMEM;return MAP_FAILED;}
	state->maps++;
	return state->pixels;
}

static int mock_window_unmap(void*opaque,void*address,size_t length){
	settings_window_mock*state=opaque;
	(void)length;
	if(address!=state->pixels){errno=EINVAL;return -1;}
	state->unmaps++;
	return 0;
}

static ssize_t mock_window_read(
	void*opaque,int fd,void*buffer,size_t length
){
	(void)opaque,(void)buffer,(void)length;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	errno=EAGAIN;
	return -1;
}

static int mock_window_wait(void*opaque,int fd,int timeout_ms){
	(void)opaque,(void)timeout_ms;
	if(fd!=MOCK_WINDOW_FD){errno=EBADF;return -1;}
	return 0;
}

static const gui_window_client_ops mock_window_ops={
	.open=mock_window_open,
	.close=mock_window_close,
	.ioctl=mock_window_ioctl,
	.map=mock_window_map,
	.unmap=mock_window_unmap,
	.read=mock_window_read,
	.wait=mock_window_wait,
};

static void test_model(void){
	settings_model model;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_EVENT_HAS_SOURCE,
		.type=WINDOW_EVENT_POINTER_MOTION,
		.input={
			.timestamp_ms=12,
			.sequence=3,
			.source_kind=WINDOW_INPUT_SOURCE_MOUSE,
			.source_bustype=3,
			.source_vendor=0x1234,
			.source_product=0x5678,
			.source_version=1,
		},
	};
	check(settings_model_init(
		&model,&mock_backend,NULL,SETTINGS_THEME_DARK,GUI_THEME_DESKTOP
	)==0,"settings model initializes");
	check(settings_model_set_theme(&model,SETTINGS_THEME_LIGHT)==1&&
		model.theme.background.red>200,"light theme updates session appearance");
	check(settings_model_set_density(&model,GUI_THEME_TOUCH)==1&&
		model.theme.control_height==44,"touch density updates control metrics");
	check(settings_model_refresh(&model,SETTINGS_PAGE_NETWORK)==0&&
		model.network_valid&&model.network.count==1&&network_calls==1,
		"network refresh uses the read-only backend");
	check(settings_model_refresh(&model,SETTINGS_PAGE_SYSTEM)==0&&
		model.system_valid&&model.system.cpu_count==4&&system_calls==1,
		"system refresh uses the read-only backend");
	check(settings_model_observe_input(&model,&event)==1&&
		model.input_source_count==1&&model.input_sources[0].events==1,
		"directed input source is recorded");
	event.input.sequence=4,event.input.timestamp_ms=18;
	check(settings_model_observe_input(&model,&event)==1&&
		model.input_source_count==1&&model.input_sources[0].events==2,
		"repeated source updates instead of duplicating");
	event.version=WINDOW_ABI_VERSION+1;
	errno=0;
	check(settings_model_observe_input(&model,&event)<0&&errno==EINVAL,
		"foreign window ABI versions are rejected");
}

static void test_layout_and_events(void){
	static settings_app app;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_POINTER_BUTTON,
		.input={.input_code=BTN_LEFT,.input_value=1},
	};
	memset(&app,0,sizeof(app));
	check(settings_model_init(
		&app.model,&mock_backend,NULL,SETTINGS_THEME_DARK,GUI_THEME_DESKTOP
	)==0&&settings_layout_compute(
		&app.layout,800,600,&app.model.theme
	)==0,"desktop settings layout computes");
	app.hover_hit=SETTINGS_HIT_NONE,app.pressed_hit=SETTINGS_HIT_NONE;
	app.model.page=SETTINGS_PAGE_DISPLAY,app.model.focused=true;
	event.input.local_x=app.layout.page_buttons[2].x+2;
	event.input.local_y=app.layout.page_buttons[2].y+2;
	check(settings_layout_hit(
		&app.layout,(gui_point){(int32_t)event.input.local_x,(int32_t)event.input.local_y}
	)==SETTINGS_HIT_PAGE_BASE+2,"navigation hit testing selects network page");
	check(settings_handle_event(&app,&event)==1&&app.pressed_hit==SETTINGS_HIT_PAGE_BASE+2,
		"pointer press captures a settings action");
	event.input.input_value=0;
	check(settings_handle_event(&app,&event)==1&&app.model.page==SETTINGS_PAGE_NETWORK,
		"pointer release activates the selected page");
	check(settings_layout_compute(
		&app.layout,360,640,&app.model.theme
	)==0&&app.layout.narrow,"narrow layout switches navigation to a horizontal row");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=KEY_1,.input_value=1},
	};
	check(settings_handle_event(&app,&event)==1&&
		app.model.page==SETTINGS_PAGE_DISPLAY,"keyboard page shortcut changes page");
}

static void test_output_indices(void){
	settings_config config={
		.backend=&mock_backend,
		.theme=SETTINGS_THEME_DARK,
		.density=GUI_THEME_DESKTOP,
		.output=WINDOW_OUTPUT_INDEX_MAX,
	};
	static settings_app app;

	check(
		settings_app_init(&app,&config)==0&&app.output==WINDOW_OUTPUT_INDEX_MAX,
		"settings accepts the maximum usable output index"
	);
	check(settings_app_destroy(&app)==0,"unopen settings app destroys after output validation");
	config.output=UINT32_MAX;
	errno=0;
	check(
		settings_app_init(&app,&config)<0&&errno==EINVAL,
		"settings rejects the reserved output index sentinel"
	);
}

static void test_window_lifecycle(void){
	settings_config config={
		.backend=&mock_backend,
		.window_ops=&mock_window_ops,
		.window_opaque=&window_mock,
		.theme=SETTINGS_THEME_DARK,
		.density=GUI_THEME_DESKTOP,
	};
	static settings_app app;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=KEY_2,.input_value=1},
	};
	mock_window_reset();
	memset(&app,0,sizeof(app));
	check(settings_app_init(&app,&config)==0&&settings_app_open(&app)==0,
		"settings app opens, maps, collects data, and presents");
	check(window_mock.opens==1&&window_mock.creates==1&&window_mock.maps==1&&
		window_mock.damages==1&&window_mock.presents==1&&app.model.display_valid&&
		app.model.network_valid&&app.model.system_valid,
		"initial window and read-only information state are complete");
	check(settings_accessibility_build(&app)==0&&
		(gui_accessibility_find(&app.accessibility_tree,
			SETTINGS_ACCESSIBILITY_PAGE_BASE+SETTINGS_PAGE_DISPLAY)->state&
			GUI_ACCESSIBILITY_STATE_SELECTED)&&
		(gui_accessibility_find(&app.accessibility_tree,
			SETTINGS_ACCESSIBILITY_REFRESH_ID)->state&GUI_ACCESSIBILITY_STATE_HIDDEN),
		"settings semantics expose the selected page and hide inactive controls");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={
			.node_id=SETTINGS_ACCESSIBILITY_PAGE_BASE+SETTINGS_PAGE_NETWORK,
			.action=WINDOW_ACCESSIBILITY_ACTION_FOCUS,
		},
	};
	check(settings_handle_event(&app,&event)==1&&
		app.accessibility_focused_hit==SETTINGS_HIT_PAGE_BASE+SETTINGS_PAGE_NETWORK,
		"accessibility focus selects a settings navigation control");
	event.accessibility.action=WINDOW_ACCESSIBILITY_ACTION_ACTIVATE;
	check(settings_handle_event(&app,&event)==1&&app.model.page==SETTINGS_PAGE_NETWORK,
		"accessibility activation changes the selected settings page");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_KEYBOARD_KEY,
		.input={.input_type=EV_KEY,.input_code=KEY_2,.input_value=1},
	};
	check(settings_handle_event(&app,&event)==1&&settings_render(&app)==1&&
		app.model.page==SETTINGS_PAGE_INPUT&&window_mock.presents==2,
		"directed keyboard navigation redraws the selected page");
	window_mock.info.width=700,window_mock.info.height=500;
	window_mock.info.stride=700*4;
	window_mock.info.buffer_size=(uint64_t)700*500*4;
	window_mock.info.map_size=window_mock.info.buffer_size;
	window_mock.info.generation++;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
	};
	check(settings_handle_event(&app,&event)==1&&window_mock.unmaps==1&&
		window_mock.maps==2&&app.canvas.width==700&&app.canvas.height==500&&
		settings_render(&app)==1,"configure remaps and redraws the resized canvas");
	check(settings_app_destroy(&app)==0&&window_mock.destroys==1&&
		window_mock.unmaps==2&&window_mock.closes==1,
		"settings window lifecycle releases every resource once");
}

int main(void){
	test_preferences_wm_socket();
	test_preferences_commit();
	test_model();
	test_layout_and_events();
	test_output_indices();
	test_window_lifecycle();
	if(failures){
		printf("settings selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("settings selftest: all checks passed\n");
	return 0;
}
