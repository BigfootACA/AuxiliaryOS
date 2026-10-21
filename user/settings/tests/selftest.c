/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../settings-private.h"
#include"../preferences.h"
#include"../navigation.h"
#include"../menu.h"
#include"../live-information.h"
#include"../datetime.h"
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<net/if.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/un.h>
#include<unistd.h>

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

static void test_menu_navigation(void){
	const bool selectable[]={false,true,false,true,true,false};
	const bool unavailable[]={false,false,false};
	check(settings_menu_edge(selectable,6,false)==1U&&
		settings_menu_edge(selectable,6,true)==4U,
		"settings menu edge navigation skips informational rows");
	check(settings_menu_move(
		selectable,6,SETTINGS_MENU_NO_SELECTION,true
	)==1U&&settings_menu_move(
		selectable,6,SETTINGS_MENU_NO_SELECTION,false
	)==4U,"settings menu navigation enters at the nearest selectable edge");
	check(settings_menu_move(selectable,6,1U,true)==3U&&
		settings_menu_move(selectable,6,3U,false)==1U,
		"settings menu navigation moves in both directions and skips gaps");
	check(settings_menu_move(selectable,6,4U,true)==1U&&
		settings_menu_move(selectable,6,1U,false)==4U,
		"settings menu navigation wraps at both ends");
	check(settings_menu_move(selectable,6,3U,true)==4U&&
		settings_menu_move(selectable,6,3U,false)==1U,
		"settings menu navigation leaves the current row before selecting another");
	check(settings_menu_edge(unavailable,3,false)==SETTINGS_MENU_NO_SELECTION&&
		settings_menu_move(unavailable,3,0U,true)==SETTINGS_MENU_NO_SELECTION&&
		settings_menu_edge(NULL,3,false)==SETTINGS_MENU_NO_SELECTION&&
		settings_menu_move(selectable,0,0U,true)==SETTINGS_MENU_NO_SELECTION,
		"settings menu navigation reports menus without selectable rows");
}

static void menu_action(void*user){
	(void)user;
}

static void test_dynamic_menu(void){
	settings_menu menu;
	char label[32];
	settings_row_menu_init(&menu);
	for(size_t index=0;index<80U;index++){
		snprintf(label,sizeof(label),"Row %zu",index);
		check(settings_row_menu_add(
			&menu,label,index%3U?menu_action:NULL,(void*)index
		)==0,"settings menu accepts another dynamic row");
	}
	check(menu.count==80U&&menu.capacity>=menu.count&&!strcmp(menu.rows[79].text,"Row 79"),
		"settings menu grows beyond the former sixteen-row limit");
	check(settings_row_menu_normalize(&menu)&&menu.focused==1U,
		"settings menu focuses its first actionable row");
	check(settings_row_menu_edge(&menu,true)&&menu.focused==79U&&
		settings_row_menu_ensure_visible(&menu,8U)&&menu.first_visible==72U,
		"settings menu keeps the keyboard focus inside its visible viewport");
	check(settings_row_menu_scroll(&menu,-5,8U)&&menu.first_visible==67U,
		"settings menu scrolls backward without changing selection");
	settings_row_menu_reset(&menu);
	check(!menu.count&&menu.capacity>=80U&&!menu.rows[0].text,
		"settings menu reset retains allocation while releasing row labels");
	for(size_t index=0;index<80U;index++){
		snprintf(label,sizeof(label),"Again %zu",index);
		check(settings_row_menu_add(
			&menu,label,index%3U?menu_action:NULL,(void*)index
		)==0,"settings menu rebuild accepts another row");
	}
	check(menu.focused==79U&&!strcmp(menu.rows[79].text,"Again 79"),
		"settings menu restores focus by action identity after a rebuild");
	settings_row_menu_destroy(&menu);
	check(!menu.rows&&!menu.count&&!menu.capacity&&menu.focused==SETTINGS_MENU_NO_SELECTION,
		"settings menu destruction releases all dynamic storage");
}

static void test_dynamic_information_storage(void){
	settings_network_info info={0};
	check(settings_network_info_reserve(&info,80U)==0&&info.capacity>=80U,
		"settings network storage grows beyond the former sixteen-interface limit");
	info.count=80U;
	for(size_t index=0;index<info.count;index++)info.interfaces[index].index=(unsigned)index+1U;
	settings_network_info_reset(&info);
	check(!info.count&&info.capacity>=80U&&!info.interfaces[79].index,
		"settings network reset retains capacity and clears previous records");
	settings_network_info_destroy(&info);
	check(!info.interfaces&&!info.count&&!info.capacity,
		"settings network destruction releases dynamic records");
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

static void test_idle_lock_preferences(void){
	static const struct{
		uint32_t seconds;
		const char*label;
	}expected[]={
		{0U,"Never"},
		{15U,"15 seconds"},
		{30U,"30 seconds"},
		{60U,"1 minute"},
		{300U,"5 minutes"},
		{900U,"15 minutes"},
	};
	shell_prefs current,previous;
	char status[128];
	check(settings_preferences_idle_lock_option_count()==
		sizeof(expected)/sizeof(expected[0]),
		"idle lock settings expose every supported timeout choice");
	for(size_t index=0;index<sizeof(expected)/sizeof(expected[0]);index++){
		const settings_idle_lock_option*option=
			settings_preferences_idle_lock_option_at(index);
		check(option&&option->seconds==expected[index].seconds&&
			!strcmp(option->label,expected[index].label)&&
			settings_preferences_idle_lock_option_for_seconds(option->seconds)==option,
			"idle lock timeout choices preserve their seconds and display labels");
	}
	check(!settings_preferences_idle_lock_option_at(
		settings_preferences_idle_lock_option_count()
	)&&!settings_preferences_idle_lock_option_for_seconds(61U),
		"idle lock timeout lookups reject unsupported choices");
	shell_prefs_init(&previous);
	current=previous,current.idle_lock_sec=300U;
	memset(&preferences_mock,0,sizeof(preferences_mock));
	preferences_mock.save_error=EROFS;
	errno=0;
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)<0&&errno==EROFS&&current.idle_lock_sec==previous.idle_lock_sec&&
		preferences_mock.saves==1&&!preferences_mock.notifications,
		"a failed idle lock timeout save restores the previous timeout");
}

static bool enter_pin_digits(settings_pin_entry*entry,const char*digits){
	for(;*digits;digits++)if(settings_pin_entry_digit(
		entry,(unsigned)(*digits-'0')
	)<0)return false;
	return true;
}

static void test_pin_entry(void){
	settings_pin_entry entry={0};
	shell_prefs current,previous;
	char confirmed[SETTINGS_PIN_MAX_LENGTH+1U]={0};
	char status[128];
	settings_pin_entry_begin(&entry);
	check(settings_pin_entry_active(&entry)&&entry.stage==SETTINGS_PIN_STAGE_ENTER,
		"starting PIN entry clears old state and requests the first PIN");
	check(settings_pin_entry_wants_ime(&entry,true,true)&&
		!settings_pin_entry_wants_ime(&entry,false,true)&&
		!settings_pin_entry_wants_ime(&entry,true,false),
		"PIN input requests the input method only for a focused live window");
	check(enter_pin_digits(&entry,"123")&&settings_pin_entry_submit(
		&entry,confirmed,sizeof(confirmed)
	)==SETTINGS_PIN_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_PIN_FEEDBACK_TOO_SHORT&&
		entry.stage==SETTINGS_PIN_STAGE_ENTER,
		"short PINs remain in the first entry stage");
	check(settings_pin_entry_digit(&entry,4)==1&&settings_pin_entry_submit(
		&entry,confirmed,sizeof(confirmed)
	)==SETTINGS_PIN_SUBMIT_CONFIRM&&entry.stage==SETTINGS_PIN_STAGE_CONFIRM&&
		!strcmp(entry.first,"1234")&&!entry.input[0],
		"valid first PIN entry advances to an empty confirmation stage");
	check(enter_pin_digits(&entry,"1243")&&settings_pin_entry_submit(
		&entry,confirmed,sizeof(confirmed)
	)==SETTINGS_PIN_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_PIN_FEEDBACK_MISMATCH&&
		entry.stage==SETTINGS_PIN_STAGE_CONFIRM&&!entry.input[0],
		"mismatched confirmation keeps the original PIN and clears only the retry");
	check(enter_pin_digits(&entry,"1234")&&settings_pin_entry_backspace(&entry)==1&&
		settings_pin_entry_digit(&entry,4)==1&&settings_pin_entry_submit(
			&entry,confirmed,sizeof(confirmed)
		)==SETTINGS_PIN_SUBMIT_COMPLETE&&!strcmp(confirmed,"1234")&&
		!settings_pin_entry_active(&entry)&&!entry.first[0]&&!entry.input[0],
		"matching confirmation returns the PIN and erases editor state");
	shell_prefs_init(&previous);
	current=previous;
	errno=0;
	check(settings_preferences_set_pin(&current,"12a4")<0&&errno==EINVAL&&
		!current.lock_enabled&&!current.lock_pin_hash[0],
		"PIN preferences reject non-digit input without changing settings");
	check(settings_preferences_set_pin(&current,confirmed)==0&&current.lock_enabled&&
		shell_prefs_pin_matches(&current,confirmed),
		"a confirmed PIN is hashed and enables locking");
	memset(&preferences_mock,0,sizeof(preferences_mock));
	preferences_mock.save_error=EROFS;
	check(settings_preferences_commit(
		&current,&previous,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)<0&&errno==EROFS&&!current.lock_enabled&&!current.lock_pin_hash[0]&&
		preferences_mock.saves==1&&!preferences_mock.notifications,
		"a failed PIN save restores the complete previous lock preference");
	settings_pin_entry_begin(&entry);
	settings_pin_entry_cancel(&entry);
	check(!settings_pin_entry_active(&entry)&&!entry.first[0]&&!entry.input[0],
		"cancelling PIN entry erases all staged digits");
	check(!settings_pin_entry_wants_ime(&entry,true,true),
		"completed or cancelled PIN input releases the input method");
	memset(confirmed,0,sizeof(confirmed));
}

static bool enter_cutout_digits(settings_cutout_entry*entry,const char*digits){
	for(;*digits;digits++)if(settings_cutout_entry_digit(
		entry,(unsigned)(*digits-'0')
	)<0)return false;
	return true;
}

static void test_cutout_entry(void){
	settings_cutout_entry entry={0};
	shell_prefs prefs,original,applied;
	char status[128];
	shell_prefs_init(&prefs);
	prefs.cutout_x=-10,prefs.cutout_y=20,prefs.cutout_w=80,prefs.cutout_h=32;
	original=prefs;
	settings_cutout_entry_begin(&entry,&prefs);
	check(settings_cutout_entry_active(&entry)&&
		entry.stage==SETTINGS_CUTOUT_STAGE_X&&!strcmp(entry.input,"-10")&&
		entry.replace_input&&settings_cutout_entry_signed(&entry),
		"cutout editing begins with the current signed X value selected");
	check(settings_cutout_entry_wants_ime(&entry,true,true)&&
		!settings_cutout_entry_wants_ime(&entry,false,true)&&
		!settings_cutout_entry_wants_ime(&entry,true,false),
		"cutout editing requests the input method only for a focused live window");
	check(settings_cutout_entry_digit(&entry,1)==1&&!strcmp(entry.input,"1")&&
		settings_cutout_entry_toggle_sign(&entry)==1&&!strcmp(entry.input,"-1")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		entry.stage==SETTINGS_CUTOUT_STAGE_Y&&!strcmp(entry.input,"20")&&
		prefs.cutout_x==original.cutout_x,
		"the first digit replaces the selected value and intermediate fields stay staged");
	check(settings_cutout_entry_backspace(&entry)==1&&!entry.input[0]&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_CUTOUT_FEEDBACK_REQUIRED&&prefs.cutout_y==original.cutout_y,
		"empty cutout fields are rejected without changing preferences");
	check(enter_cutout_digits(&entry,"30")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		entry.stage==SETTINGS_CUTOUT_STAGE_WIDTH&&!strcmp(entry.input,"80"),
		"a valid Y coordinate advances to the width field");
	errno=0;
	check(settings_cutout_entry_toggle_sign(&entry)<0&&errno==EINVAL&&
		settings_cutout_entry_digit(&entry,9)==1&&!strcmp(entry.input,"9")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		entry.stage==SETTINGS_CUTOUT_STAGE_HEIGHT,
		"unsigned cutout sizes reject sign changes and accept replacement digits");
	check(settings_cutout_entry_digit(&entry,6)==1&&
		settings_cutout_entry_digit(&entry,4)==1&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_COMPLETE&&
		!settings_cutout_entry_active(&entry)&&prefs.cutout_x==-1&&
		prefs.cutout_y==30&&prefs.cutout_w==9&&prefs.cutout_h==64,
		"the final valid height atomically applies all four staged cutout fields");
	applied=prefs;
	settings_cutout_entry_begin(&entry,&prefs);
	check(settings_cutout_entry_backspace(&entry)==1&&
		enter_cutout_digits(&entry,"2147483648")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_CUTOUT_FEEDBACK_RANGE&&
		prefs.cutout_x==applied.cutout_x,
		"coordinates outside int32 remain staged and do not change preferences");
	settings_cutout_entry_cancel(&entry);
	settings_cutout_entry_begin(&entry,&prefs);
	check(settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_NEXT&&
		settings_cutout_entry_backspace(&entry)==1&&
		enter_cutout_digits(&entry,"100001")&&
		settings_cutout_entry_submit(&entry,&prefs)==SETTINGS_CUTOUT_SUBMIT_REJECTED&&
		entry.feedback==SETTINGS_CUTOUT_FEEDBACK_RANGE&&
		prefs.cutout_h==applied.cutout_h,
		"cutout dimensions above the persisted format limit are rejected");
	settings_cutout_entry_cancel(&entry);
	check(!settings_cutout_entry_active(&entry)&&
		!settings_cutout_entry_wants_ime(&entry,true,true)&&!entry.input[0],
		"cancelling cutout editing releases the input method and clears staged text");
	memset(&preferences_mock,0,sizeof(preferences_mock));
	preferences_mock.save_error=EROFS;
	check(settings_preferences_commit(
		&prefs,&original,&mock_preferences_ops,&preferences_mock,
		status,sizeof(status)
	)<0&&errno==EROFS&&prefs.cutout_x==original.cutout_x&&
		prefs.cutout_y==original.cutout_y&&prefs.cutout_w==original.cutout_w&&
		prefs.cutout_h==original.cutout_h&&!preferences_mock.notifications,
		"a failed cutout save restores all four previous geometry fields");
}

static int mock_network(void*opaque,settings_network_info*info){
	settings_network_interface*item;
	(void)opaque;
	network_calls++;
	settings_network_info_reset(info);
	if(settings_network_info_reserve(info,1U)<0)return -1;
	item=&info->interfaces[info->count++];
	*item=(settings_network_interface){
		.index=2,
		.flags=IFF_UP|IFF_RUNNING,
		.mtu=1500,
		.name="eth0",
		.ipv4="10.0.2.15",
		.netmask="255.255.255.0",
		.mac={0x52,0x55,0x0a,0x00,0x02,0x0f},
		.address_valid=true,
		.mac_valid=true,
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

static void mock_live_reset(void*opaque){
	settings_row_menu_reset(opaque);
}

static void mock_live_back(void*opaque){
	(void)opaque;
}

static void test_live_information(void){
	settings_live_information information;
	settings_menu menu;
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_EVENT_HAS_SOURCE,
		.type=WINDOW_EVENT_POINTER_MOTION,
		.input={
			.source_kind=WINDOW_INPUT_SOURCE_MOUSE,
			.source_bustype=3,
			.source_vendor=0x1234,
			.source_product=0x5678,
		},
	};
	settings_row_menu_init(&menu);
	check(settings_live_information_init(
		&information,&menu,&mock_backend,mock_live_reset,&menu,mock_live_back,NULL
	)==0,"live settings information initializes with an owned dynamic model");
	settings_live_information_show_network(&information);
	check(information.model.network_valid&&information.model.network.count==1&&
		menu.count==4U&&strstr(menu.rows[2].text,"eth0")&&strstr(menu.rows[3].text,"10.0.2.15"),
		"published settings network page shows complete interface details");
	settings_live_information_show_system(&information);
	check(information.model.system_valid&&menu.count==9U&&
		strstr(menu.rows[2].text,"AuxiliaryOS")&&strstr(menu.rows[8].text,"Memory"),
		"published settings system page shows operating system and resource details");
	settings_live_information_show_input(&information);
	check(menu.count==4U&&settings_live_information_observe(&information,&event)==1&&
		information.model.input_source_count==1U&&menu.count==5U&&
		strstr(menu.rows[3].text,"Mouse"),
		"published settings input page grows when a new directed source appears");
	settings_live_information_destroy(&information);
	settings_row_menu_destroy(&menu);
	check(!information.model.input_sources&&!menu.rows,
		"published settings information releases model and menu storage");
}

static void mock_window_reset(void){
	memset(&window_mock,0,sizeof(window_mock));
	window_mock.caps=(struct window_ioctl_caps){
		.version=WINDOW_ABI_VERSION,
		.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|
			WINDOW_FEATURE_EVENTS|WINDOW_FEATURE_INPUT|
			WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS,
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
	for(unsigned index=0;index<64U;index++){
		event.input.source_product=(uint16_t)(index+1U);
		check(settings_model_observe_input(&model,&event)==1,
			"settings model accepts another directed input source");
	}
	check(model.input_source_count==65U&&
		model.input_source_capacity>=model.input_source_count,
		"settings model grows beyond the former sixteen-source limit");
	event.version=WINDOW_ABI_VERSION+1;
	errno=0;
	check(settings_model_observe_input(&model,&event)<0&&errno==EINVAL,
		"foreign window ABI versions are rejected");
	settings_model_destroy(&model);
	check(!model.input_sources&&!model.input_source_count&&!model.network.interfaces,
		"settings model destruction releases dynamic source and network storage");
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
	settings_model_destroy(&app.model);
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
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
	};
	check(settings_handle_event(&app,&event)==0&&window_mock.unmaps==0&&
		window_mock.maps==1,"state-only configure preserves the settings canvas mapping");
	window_mock.info.width=700,window_mock.info.height=500;
	window_mock.info.stride=700*4;
	window_mock.info.buffer_size=(uint64_t)700*500*4;
	window_mock.info.map_size=window_mock.info.buffer_size;
	window_mock.info.generation++;
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
	};
	check(settings_handle_event(&app,&event)==1&&window_mock.unmaps==1&&
		window_mock.maps==2&&app.canvas.width==700&&app.canvas.height==500&&
		settings_render(&app)==1,"configure remaps and redraws the resized canvas");
	check(settings_app_destroy(&app)==0&&window_mock.destroys==1&&
		window_mock.unmaps==2&&window_mock.closes==1,
		"settings window lifecycle releases every resource once");
}

static void test_datetime(void){
	char text[32];
	bool sorted=true,utc=false;
	int fd;
	ssize_t length;
	check(settings_datetime_zone_tz(480,text,sizeof(text))==0&&!strcmp(text,"<+08>-8"),
		"a zone east of UTC is west-negative in TZ");
	check(settings_datetime_zone_tz(-210,text,sizeof(text))==0&&!strcmp(text,"<-0330>+3:30"),
		"a half-hour zone keeps its minutes");
	check(settings_datetime_zone_tz(0,text,sizeof(text))==0&&!strcmp(text,"UTC0"),"UTC is named UTC");
	check(settings_datetime_zone_tz(25*60,text,sizeof(text))<0&&errno==EINVAL,"an offset past a day is rejected");
	settings_datetime_zone_label(345,text,sizeof(text));
	check(!strcmp(text,"UTC+05:45"),"the label shows hours and minutes");
	settings_datetime_zone_label(-600,text,sizeof(text));
	check(!strcmp(text,"UTC-10:00"),"the label shows a zone west of UTC");
	for(size_t index=0;index<settings_datetime_zone_count();index++){
		if(index&&settings_datetime_zone_at(index)<=settings_datetime_zone_at(index-1))sorted=false;
		if(!settings_datetime_zone_at(index))utc=true;
	}
	check(sorted&&utc,"the zones run west to east and include UTC");
	unlink("/tmp/settings-selftest-TZ");
	check(settings_datetime_set_zone("/tmp/settings-selftest-TZ",330)==0,"a zone is stored");
	fd=open("/tmp/settings-selftest-TZ",O_RDONLY|O_CLOEXEC);
	length=fd>=0?read(fd,text,sizeof(text)-1):-1;
	if(fd>=0)close(fd);
	if(length>=0)text[length]=0;
	check(length>0&&!strcmp(text,"<+0530>-5:30\n"),"the stored zone is one TZ line");
	unlink("/tmp/settings-selftest-TZ");
}

int main(void){
	test_datetime();
	test_preferences_wm_socket();
	test_menu_navigation();
	test_dynamic_menu();
	test_dynamic_information_storage();
	test_preferences_commit();
	test_idle_lock_preferences();
	test_pin_entry();
	test_cutout_entry();
	test_model();
	test_live_information();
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
