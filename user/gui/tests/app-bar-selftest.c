/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<gui/lvgl-xml.h>
#include<gui/bus.h>
#include<gui/wm-protocol.h>
#include<lvgl.h>
#include"window-fake.h"
#include<conf.h>
#include<ipcbus.h>
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>

extern int unsetenv(const char*name);

static unsigned failures;
static unsigned action_count;
static window_fake fake;
static bool confd_up;
static pid_t confd_child=-1;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void action_clicked(lv_event_t*event){
	(void)event;
	action_count++;
}

static void confd_ready(int bus,int watch,const ipcbus_message*message,void*userdata){
	(void)bus,(void)watch,(void)userdata;
	if(message->type==IPCBUS_MSG_UP)confd_up=true;
}

static void pump_gui_bus(void){
	for(unsigned index=0;index<20;index++){
		aux_lv_tick(10);
		(void)lv_timer_handler();
		(void)gui_bus_dispatch();
	}
}

static pid_t start_confd(void){
	pid_t child;
	int bus,watch,status;
	if((bus=ipcbus_create())<0)return -1;
	confd_up=false;
	watch=ipcbus_watch_method(bus,"/system/config","Get",confd_ready,NULL);
	child=fork();
	if(child<0){
		if(watch>=0)ipcbus_close(watch);
		ipcbus_destroy(bus);
		return -1;
	}
	if(!child){
		char*const args[]={(char*)"confd",NULL};
		(void)unsetenv("ESYSMGR_STARTUP_FD");
		execv("/usr/bin/confd-test",args);
		_exit(127);
	}
	for(unsigned index=0;index<100&&!confd_up;index++){
		if(waitpid(child,&status,WNOHANG)==child)break;
		(void)ipcbus_poll(bus,100);
	}
	if(watch>=0)ipcbus_close(watch);
	ipcbus_destroy(bus);
	if(confd_up)return child;
	(void)kill(child,SIGTERM);
	(void)waitpid(child,NULL,0);
	return -1;
}

static void stop_confd(pid_t child){
	if(child>0){
		(void)kill(child,SIGTERM);
		(void)waitpid(child,NULL,0);
	}
}

static void build_parent(lv_obj_t*screen,lv_obj_t**parent){
	*parent=lv_obj_create(screen);
	lv_obj_set_size(*parent,LV_PCT(100),LV_PCT(100));
	lv_obj_set_flex_flow(*parent,LV_FLEX_FLOW_COLUMN);
}

static void test_desktop(window_fake*fake){
	struct aux_lv_window_create options={
		.width=480,.height=640,.title="App bar desktop",.decorated=true,
		.ops=&window_fake_ops,.ops_opaque=fake,
	};
	aux_lv_window*window;
	lv_obj_t*parent,*bar,*action;

	fake->caps.form_factor=WINDOW_FORM_FACTOR_DESKTOP;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"desktop app-bar fixture creates its window");
	if(!window)return;
	(void)aux_m3_theme_init(aux_lv_window_display(window),SHELL_PREFS_THEME_DARK);
	build_parent(aux_lv_window_screen(window),&parent);
	bar=aux_m3_app_bar(parent,NULL,"Desktop");
	action=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	check(!lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN)&&
		fake->info.border_width==WM_BORDER_WIDTH&&
		lv_obj_get_parent(action)==lv_obj_get_child(bar,-1),
		"desktop keeps the decorated window and visible app-bar actions");
	aux_lv_window_destroy(window);
}

static void test_handheld(window_fake*fake){
	struct aux_lv_window_create options={
		.width=480,.height=640,.title="App bar handheld",.decorated=true,
		.ops=&window_fake_ops,.ops_opaque=fake,
	};
	aux_lv_window*window;
	lv_obj_t*parent,*bar,*title_bar,*title,*action,*navigation,*panel,*overflow=NULL,*content,*top;
	lv_obj_t*first,*second,*third;
	bool hidden_controls, shown_controls, desktop_controls;
	lv_obj_t*title_overflow=NULL;
	lv_obj_t*hit;
	gui_window_client*client;
	lv_group_t*group;
	lv_group_t*other_group;
	lv_area_t area;
	lv_point_t point;
	lv_display_t*display;
	int user_data_marker,bus;
	shell_prefs saved,prefs,verify;

	/* Shipped preferences are AUTO and the output firmware may omit formFactor. */
	fake->caps.form_factor=WINDOW_FORM_FACTOR_UNKNOWN;
	fake->caps.features|=WINDOW_FEATURE_PHYSICAL_SIZE;
	fake->caps.width_mm=160,fake->caps.height_mm=90;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"handheld app-bar fixture creates its window");
	if(!window)return;
	client=aux_lv_window_client(window);
	group = lv_group_get_default();
	check(client->caps.form_factor==WINDOW_FORM_FACTOR_UNKNOWN,
		"handheld fixture starts without a firmware form factor");
	check(confd_child>0,"start the configuration service for live app-bar updates");
	(void)aux_m3_theme_init(aux_lv_window_display(window),SHELL_PREFS_THEME_DARK);
	build_parent(aux_lv_window_screen(window),&parent);
	bar=aux_m3_app_bar(parent,LV_SYMBOL_LEFT,"Handheld");
	lv_obj_set_user_data(bar,&user_data_marker);
	navigation=aux_m3_app_bar_navigation(bar);
	title=aux_m3_app_bar_title(bar);
	first=aux_m3_button(bar,AUX_M3_BUTTON_ICON,LV_SYMBOL_UP,NULL);
	second=aux_m3_button(bar,AUX_M3_BUTTON_ICON,LV_SYMBOL_RIGHT,NULL);
	third=aux_m3_button(bar,AUX_M3_BUTTON_ICON,LV_SYMBOL_DOWN,NULL);
	lv_obj_move_to_index(first,1);
	lv_obj_move_to_index(second,2);
	lv_obj_move_to_index(third,3);
	action=aux_m3_app_bar_action(bar,LV_SYMBOL_REFRESH,NULL);
	lv_obj_add_event_cb(action,action_clicked,LV_EVENT_CLICKED,NULL);
	aux_m3_app_bar_remove_focus(action);
	content=lv_obj_create(parent);
	lv_obj_set_width(content,LV_PCT(100));
	lv_obj_set_flex_grow(content,1);
	lv_obj_set_style_bg_opa(content,LV_OPA_COVER,0);
	lv_obj_remove_flag(content,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
	display=aux_lv_window_display(window);
	top=lv_display_get_layer_top(display);
	title_bar=aux_m3_app_bar(parent,NULL,"Title only");
	for(int32_t index=0;index<lv_obj_get_child_count(top);index++){
		lv_obj_t*child=lv_obj_get_child(top,index);
		if(lv_obj_check_type(child,&lv_button_class)&&
			lv_obj_has_flag(child,LV_OBJ_FLAG_HIDDEN)){
			title_overflow=child;
			break;
		}
	}
	check(title_bar&&title_overflow,
		"handheld title-only app bars hide their empty overflow tray");
	panel=lv_obj_get_parent(navigation);
	check(lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN)&&panel!=bar&&
		lv_obj_get_parent(lv_obj_get_parent(action))==panel&&
		lv_obj_get_parent(panel)==top&&lv_obj_has_flag(panel,LV_OBJ_FLAG_HIDDEN),
		"handheld hides the title bar and keeps actions in overflow");
	hidden_controls = lv_obj_get_group(navigation) != group &&
		lv_obj_get_group(action) != group && lv_obj_get_group(first) != group &&
		lv_obj_get_group(second) != group && lv_obj_get_group(third) != group;
	check(hidden_controls,
		"handheld removes hidden app-bar controls from keyboard focus");
	check(lv_obj_get_user_data(bar)==&user_data_marker&&title&&navigation,
		"app-bar state stays private from caller user data");
	check(lv_obj_get_index(first)<lv_obj_get_index(second)&&
		lv_obj_get_index(second)<lv_obj_get_index(third),
		"handheld overflow preserves directly added action order");
	for(int32_t index=0;index<lv_obj_get_child_count(top);index++){
		lv_obj_t*child=lv_obj_get_child(top,index);
		if(lv_obj_check_type(child,&lv_button_class)&&child!=navigation&&child!=action){
			overflow=child;
			break;
		}
	}
	check(overflow!=NULL&&lv_obj_get_parent(content)==parent,
		"handheld app-bar overflow stays above later app content");
	if(overflow){
		other_group = lv_group_create();
		check(other_group != NULL,
			"inactive app-bar focus fixture creates a second group");
		if(other_group){
			lv_group_set_default(other_group);
			(void)aux_m3_app_bar_navigation(bar);
			check(lv_obj_get_group(overflow) == group,
				"inactive app-bar updates keep overflow in its own focus group");
			lv_group_set_default(group);
			lv_group_delete(other_group);
		}
		lv_obj_update_layout(parent);
		lv_obj_update_layout(top);
		lv_obj_get_coords(overflow,&area);
		point.x=(area.x1+area.x2)/2,point.y=(area.y1+area.y2)/2;
		hit=lv_indev_search_obj(top,&point);
		check(hit==overflow,"handheld overflow remains hit-testable above app content");
		lv_obj_send_event(overflow,LV_EVENT_CLICKED,NULL);
		check(!lv_obj_has_flag(panel,LV_OBJ_FLAG_HIDDEN),
			"handheld overflow opens the preserved action tray");
		shown_controls = lv_obj_get_group(navigation) == group &&
			lv_obj_get_group(action) != group && lv_obj_get_group(first) == group &&
			lv_obj_get_group(second) == group && lv_obj_get_group(third) == group;
		check(shown_controls,
			"shown handheld app-bar controls rejoin their window focus group");
		lv_obj_update_layout(panel);
		lv_obj_get_coords(action,&area);
		point.x=(area.x1+area.x2)/2,point.y=(area.y1+area.y2)/2;
		hit=lv_indev_search_obj(top,&point);
		check(hit==action,"handheld overflow actions remain hit-testable");
		lv_obj_send_event(action,LV_EVENT_CLICKED,NULL);
		check(action_count==1,"handheld overflow action still dispatches its callback");
	}
	shell_prefs_init(&saved);
	check(shell_prefs_load(&saved,NULL)==0&&saved.mode==SHELL_PREFS_MODE_AUTO,
		"read shipped auto mode before live app-bar updates");
	prefs=saved,prefs.mode=SHELL_PREFS_MODE_DESKTOP;
	client->caps.width=1920,client->caps.height=1080;
	client->caps.width_mm=530,client->caps.height_mm=300;
	check(shell_prefs_save(&prefs,NULL)==0,
		"write desktop mode for live app-bar updates");
	shell_prefs_init(&verify);
	check(shell_prefs_load(&verify,NULL)==0&&verify.mode==SHELL_PREFS_MODE_DESKTOP,
		"read back desktop mode after the live update");
	pump_gui_bus();
	check(!lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN)&&
		lv_obj_get_parent(lv_obj_get_parent(action))==bar,
		"app bars restore their controls when output mode changes to desktop");
	desktop_controls = lv_obj_get_group(navigation) == group &&
		lv_obj_get_group(action) != group && lv_obj_get_group(first) == group &&
		lv_obj_get_group(second) == group && lv_obj_get_group(third) == group;
	check(desktop_controls,
		"desktop app-bar controls stay in their window focus group");
	check(lv_obj_get_index(first)<lv_obj_get_index(second)&&
		lv_obj_get_index(second)<lv_obj_get_index(third)&&
		lv_obj_get_index(third)<lv_obj_get_index(title)&&
		lv_obj_get_index(title)<lv_obj_get_index(lv_obj_get_parent(action)),
		"desktop restoration keeps direct controls before the title and actions");
	prefs.mode=SHELL_PREFS_MODE_HANDHELD;
	client->caps.width=1024,client->caps.height=768;
	client->caps.width_mm=160,client->caps.height_mm=90;
	check(shell_prefs_save(&prefs,NULL)==0,
		"write handheld mode for live app-bar updates");
	pump_gui_bus();
	check(lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN)&&
		lv_obj_get_parent(lv_obj_get_parent(action))==panel,
		"app bars move their controls back to overflow at runtime");
	(void)shell_prefs_save(&saved,NULL);
	pump_gui_bus();
	client->caps.width=1920,client->caps.height=1080;
	client->caps.width_mm=530,client->caps.height_mm=300;
	pump_gui_bus();
	check(lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN),
		"app bars wait for a preference event before changing their layout");
	/* A reload reports "/" alone, not the keys that changed. */
	bus=ipcbus_create();
	check(bus>=0&&conf_load(bus,CONF_NAMESPACE_SYSTEM,"/kifs/etc/confd",NULL,true)==0,
		"reload the shipped configuration");
	if(bus>=0)ipcbus_destroy(bus);
	pump_gui_bus();
	check(!lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN),
		"app bars follow a reload of the whole configuration");
	aux_lv_window_destroy(window);
}

static int xml_clicked(void*opaque,const char*callback,lv_obj_t*target,
	const char*trigger,const char*user_data){
	(void)target,(void)trigger;
	if(!strcmp(callback,"act"))snprintf(opaque,16,"%s",user_data?user_data:"");
	return 0;
}

static lv_obj_t*find_overflow(lv_display_t*display){
	lv_obj_t*top=lv_display_get_layer_top(display);
	for(uint32_t index=0;index<lv_obj_get_child_count(top);index++){
		lv_obj_t*child=lv_obj_get_child(top,(int32_t)index);
		if(lv_obj_check_type(child,&lv_button_class))return child;
	}
	return NULL;
}

/* The m3_button children of an m3_app_bar are its actions, on a desktop and in the menu. */
static void test_xml(window_fake*fake,bool handheld){
	static const char xml[]=
		"<component><view extends=\"lv_obj\" name=\"root\" flex_flow=\"column\">"
		"<m3_app_bar name=\"bar\" navigation_icon=\"&lt;\" title=\"Files\">"
		"<lv_event-call_function trigger=\"clicked\" callback=\"act\" user_data=\"back\"/>"
		"<m3_button name=\"save\" kind=\"tonal\" label=\"Save\" class=\"mark\">"
		"<lv_event-call_function trigger=\"clicked\" callback=\"act\" user_data=\"save\"/></m3_button>"
		"<m3_button name=\"find\" kind=\"icon\" icon=\"*\" label=\"Find\" disabled=\"true\"/>"
		"</m3_app_bar></view></component>";
	static const char css[]=".mark{border-width:3px}";
	struct aux_lv_window_create options={
		.width=480,.height=640,.title="App bar XML",.decorated=true,
		.ops=&window_fake_ops,.ops_opaque=fake,
	};
	struct aux_lv_xml_options xml_options={.event=xml_clicked};
	char seen[16]="";
	aux_css_diag css_diag;
	aux_css_sheet*sheet;
	aux_lv_window*window;
	aux_lv_xml_doc*doc;
	lv_obj_t*bar,*save,*find,*overflow,*actions,*navigation;

	if(handheld){
		fake->caps.form_factor=WINDOW_FORM_FACTOR_UNKNOWN;
		fake->caps.features|=WINDOW_FEATURE_PHYSICAL_SIZE;
		fake->caps.width_mm=160,fake->caps.height_mm=90;
	}else fake->caps.form_factor=WINDOW_FORM_FACTOR_DESKTOP;
	window=aux_lv_window_create(&options);
	check(window!=NULL,"XML app-bar fixture creates its window");
	if(!window)return;
	(void)aux_m3_theme_init(aux_lv_window_display(window),SHELL_PREFS_THEME_DARK);
	sheet=aux_css_parse(css,strlen(css),"<app-bar.css>",&css_diag);
	xml_options.css=sheet;
	xml_options.event_opaque=seen;
	doc=aux_lv_xml_load(aux_lv_window_screen(window),xml,strlen(xml),"<app-bar.xml>",&xml_options,NULL);
	check(sheet&&doc,"load a view with app-bar buttons");
	if(!doc)goto out;
	bar=aux_lv_xml_find(doc,"bar");
	save=aux_lv_xml_find(doc,"save");
	find=aux_lv_xml_find(doc,"find");
	navigation=aux_lv_xml_control(doc,bar);
	overflow=find_overflow(aux_lv_window_display(window));
	actions=lv_obj_get_parent(save);
	check(actions!=bar&&lv_obj_get_parent(find)==actions&&lv_obj_get_parent(navigation)!=actions&&
		lv_obj_get_index(save)<lv_obj_get_index(find),
		"XML app-bar buttons are actions in their order, and the navigation is not");
	check(lv_obj_get_style_border_width(save,0)==3,"a style sheet reaches an app-bar action");
	check(overflow&&lv_obj_has_flag(overflow,LV_OBJ_FLAG_HIDDEN)!=handheld,
		"only a handheld bar has an overflow button");
	if(handheld&&overflow){
		lv_obj_send_event(overflow,LV_EVENT_CLICKED,NULL);
		check(!lv_obj_has_flag(lv_obj_get_parent(actions),LV_OBJ_FLAG_HIDDEN)&&
			lv_obj_get_child_count(find)==2U&&
			!strcmp(lv_label_get_text(lv_obj_get_child(find,1)),"Find"),
			"the overflow menu shows the label of an icon action");
	}else check(!lv_obj_has_flag(bar,LV_OBJ_FLAG_HIDDEN)&&lv_obj_get_parent(actions)==bar,
		"a desktop bar keeps its actions");
	check(aux_lv_xml_find(doc,"save")==save&&lv_obj_has_state(find,LV_STATE_DISABLED)&&
		!strcmp(lv_label_get_text(aux_m3_button_label(find)),"*"),
		"an action keeps its name, state and icon");
	lv_label_set_text(aux_m3_button_label(save),"Store");
	lv_obj_add_flag(find,LV_OBJ_FLAG_HIDDEN);
	lv_obj_send_event(save,LV_EVENT_CLICKED,NULL);
	check(!strcmp(seen,"save"),"an action calls its XML callback");
	lv_obj_send_event(navigation,LV_EVENT_CLICKED,NULL);
	check(!strcmp(seen,"back"),"the navigation button calls the callback of the bar");
	if(handheld&&overflow)lv_obj_send_event(overflow,LV_EVENT_CLICKED,NULL);
	check(!strcmp(lv_label_get_text(aux_m3_button_label(save)),"Store")&&
		lv_obj_has_flag(find,LV_OBJ_FLAG_HIDDEN)&&!lv_obj_has_flag(save,LV_OBJ_FLAG_HIDDEN),
		"the text and visibility of an action stay as they were set");
	check(!aux_lv_xml_clear(doc,bar)&&!aux_lv_xml_find(doc,"save")&&!aux_lv_xml_find(doc,"find")&&
		aux_lv_xml_control(doc,bar)==navigation&&
		!strcmp(lv_label_get_text(aux_lv_xml_label(doc,bar)),"Files"),
		"clearing a bar removes its actions and keeps its title and navigation");
	save=aux_lv_xml_create_child(doc,bar,"m3_button","again");
	check(save&&lv_obj_get_parent(save)==actions,"a button created on a bar is an action too");
out:
	aux_lv_xml_close(doc);
	aux_css_free(sheet);
	aux_lv_window_destroy(window);
}

int main(void){
	window_fake_init(&fake,1024,768);
	check(aux_lv_init()==0,"LVGL initializes for app-bar policy testing");
	if(!failures){
		confd_child=start_confd();
		check(confd_child>0,"start the configuration service for live app-bar updates");
	}
	if(!failures){
		test_desktop(&fake);
		window_fake_fini(&fake);
		window_fake_init(&fake,1024,768);
		test_xml(&fake,false);
		window_fake_fini(&fake);
		window_fake_init(&fake,1024,768);
		test_xml(&fake,true);
		window_fake_fini(&fake);
		window_fake_init(&fake,1024,768);
		test_handheld(&fake);
	}
	window_fake_fini(&fake);
	stop_confd(confd_child);
	printf("gui-app-bar-selftest: %s\n",failures?"failed":"passed");
	return failures?1:0;
}
