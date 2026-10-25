/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../settings-private.h"
#include"../preferences.h"
#include"../menu.h"
#include"../live-information.h"
#include"../datetime.h"
#include"../ui.h"
#include"../../gui/tests/window-fake.h"
#include<gui/lvgl-app-host.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<net/if.h>
#include<stdio.h>
#include<string.h>
#include<sys/un.h>
#include<unistd.h>

/* Tall enough that every row of the home page is in view. */
#define MOCK_WIDTH 480U
#define MOCK_HEIGHT 1600U
/* Long enough for a page rebuilt on a timer and its accessibility tree to come due. */
#define MOCK_SETTLE_MS 300

typedef struct settings_preferences_mock settings_preferences_mock;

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
static window_fake window_mock;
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
	)==0&&!strcmp(path,"/desktop/wm/0"),
		"default settings notifications target the primary output manager");
	check(settings_preferences_wm_socket(
		17,NULL,path,sizeof(path)
	)==0&&!strcmp(path,"/desktop/wm/17"),
		"nonzero outputs select their matching window manager");
	check(settings_preferences_wm_socket(
		17,"/test/settings-wm",path,sizeof(path)
	)==0&&!strcmp(path,"/test/settings-wm"),
		"an explicit manager path overrides output-derived routing");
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
	int pin_result=settings_preferences_set_pin(&current,confirmed);
	if(pin_result==0)check(current.lock_enabled&&shell_prefs_pin_matches(&current,confirmed),
		"a confirmed PIN is verified by the secret service");
	else{
		check(!current.lock_enabled&&!current.lock_pin_hash[0],
			"unavailable secret storage leaves PIN preferences unchanged");
		current.lock_enabled=true;strcpy(current.lock_pin_hash,"stored");
	}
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

/* Activates the button a screen reader knows by name, then lets the page it opens come up. */
static bool press(aux_lv_window*window,const char*name){
	const struct window_accessibility_node*node=window_fake_accessibility_find(
		&window_mock,name,WINDOW_ACCESSIBILITY_ROLE_BUTTON
	);
	if(!node)return false;
	window_fake_accessibility_action(&window_mock,node->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
	return aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,MOCK_SETTLE_MS)==0;
}

/* True when a published label holds text. */
static bool label_contains(const char*text){
	size_t length=strlen(text);
	for(size_t index=0;index<window_mock.accessibility_count;index++){
		const struct window_accessibility_node*node=&window_mock.accessibility_nodes[index];
		const char*name=window_mock.accessibility_text+node->name_offset;
		if(node->role!=WINDOW_ACCESSIBILITY_ROLE_LABEL||node->name_length<length)continue;
		for(size_t at=0;at+length<=node->name_length;at++)
			if(!memcmp(name+at,text,length))return true;
	}
	return false;
}

static int window_event_type(uint32_t type,uint16_t code){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.input={.input_type=EV_KEY,.input_code=code,.input_value=1},
	};
	return settings_event(&event,NULL);
}

/* The LVGL window over a mock backend and preference store: pages, choices and going back. */
static void test_window(void){
	struct aux_lv_window_create options={
		.width=MOCK_WIDTH,
		.height=MOCK_HEIGHT,
		.title="Settings",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	shell_prefs prefs;
	settings_ui_config config={
		.backend=&mock_backend,
		.preferences=&mock_preferences_ops,
		.preferences_opaque=&preferences_mock,
		.prefs=&prefs,
	};
	aux_lv_window*window;
	lv_obj_t*screen;
	shell_prefs_init(&prefs);
	prefs.theme=SHELL_PREFS_THEME_DARK;
	memset(&preferences_mock,0,sizeof(preferences_mock));
	window_fake_init(&window_mock,MOCK_WIDTH,MOCK_HEIGHT);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(settings_ui_init(&config)==0,"the settings pages initialize over a mock backend");
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a settings window");
	if(!window){
		settings_ui_destroy();
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	settings_build(screen,NULL);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&window_mock.accessibility_sets==1&&
		window_fake_accessibility_find(&window_mock,"Theme Dark",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"Network",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"About",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"the home page publishes its rows, each named by its headline and value");
	check(press(window,"Theme Dark")&&
		window_fake_accessibility_find(&window_mock,"Light",WINDOW_ACCESSIBILITY_ROLE_BUTTON)&&
		window_fake_accessibility_find(&window_mock,"Back",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"a row opens its page of choices");
	check(press(window,"Light")&&settings_ui_prefs()->theme==SHELL_PREFS_THEME_LIGHT&&
		preferences_mock.saves==1&&preferences_mock.notifications==1&&
		preferences_mock.saved.theme==SHELL_PREFS_THEME_LIGHT,
		"a choice is saved and announced");
	(void)window_event_type(WINDOW_EVENT_KEYBOARD_FOCUS_IN,0);
	check(window_event_type(WINDOW_EVENT_KEYBOARD_KEY,KEY_ESC)==AUX_LV_APP_EVENT_NONE&&
		aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&
		window_fake_accessibility_find(&window_mock,"Theme Light",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"escape goes back home, where the row shows the new choice");
	check(press(window,"Network")&&label_contains("10.0.2.15")&&label_contains("eth0"),
		"the network page shows what the backend reports");
	check(window_event_type(WINDOW_EVENT_KEYBOARD_KEY,KEY_ESC)==AUX_LV_APP_EVENT_NONE&&
		aux_lv_window_poll(window,MOCK_SETTLE_MS)==0&&
		window_event_type(WINDOW_EVENT_KEYBOARD_KEY,KEY_ESC)==AUX_LV_APP_EVENT_QUIT,
		"escape on the home page quits");
	settings_ui_destroy();
	aux_lv_window_destroy(window);
	check(window_mock.closes==1,"the window closes once");
	window_fake_fini(&window_mock);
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
	test_dynamic_menu();
	test_dynamic_information_storage();
	test_preferences_commit();
	test_idle_lock_preferences();
	test_pin_entry();
	test_cutout_entry();
	test_model();
	test_live_information();
	test_window();
	if(failures){
		printf("settings selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("settings selftest: all checks passed\n");
	return 0;
}
