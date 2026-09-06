/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../input-options.h"
#include"../axis-navigation.h"
#include"../desktop-list.h"
#include"../desktop-shortcuts.h"
#include"../keyboard-grid.h"
#include"../desktop-tabs.h"
#include"../launcher-apps.h"
#include"../launcher-page.h"
#include<gui/desktop-shell.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>

typedef struct shell_mock shell_mock;

struct shell_mock{
	uint32_t next_task;
	uint32_t desktop;
	uint32_t task;
	uint32_t closed_window;
	gui_rect damage;
	unsigned launches;
	unsigned task_activations;
	unsigned task_closes;
	unsigned desktop_activations;
	unsigned presents;
	unsigned clock_reads;
	bool fail_launch;
	bool fail_close;
};

static unsigned failures;
static gui_desktop_shell test_shell;
static shell_mock test_mock;
static uint8_t test_pixels[800*480*4];

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int mock_launch(
	void*opaque,const gui_desktop_shell_app*app,uint32_t*task_id
){
	shell_mock*mock=opaque;
	(void)app;
	mock->launches++;
	if(mock->fail_launch){errno=EIO;return -1;}
	*task_id=mock->next_task++;
	return 0;
}

static int mock_activate_task(
	void*opaque,const gui_desktop_shell_task*task
){
	shell_mock*mock=opaque;
	mock->task_activations++,mock->task=task->id;
	return 0;
}

static int mock_close_task(
	void*opaque,const gui_desktop_shell_task*task
){
	shell_mock*mock=opaque;
	mock->task_closes++,mock->closed_window=task->window_id;
	if(mock->fail_close){errno=EIO;return -1;}
	return 0;
}

static int mock_activate_desktop(void*opaque,uint32_t desktop){
	shell_mock*mock=opaque;
	mock->desktop_activations++,mock->desktop=desktop;
	return 0;
}

static int mock_present(void*opaque,const gui_rect*damage){
	shell_mock*mock=opaque;
	mock->presents++,mock->damage=*damage;
	return 0;
}

static int mock_clock(void*opaque,char*buffer,size_t length){
	shell_mock*mock=opaque;
	static const char value[]="12:34:56";
	mock->clock_reads++;
	if(length<sizeof(value)){errno=ENOSPC;return -1;}
	memcpy(buffer,value,sizeof(value));
	return 0;
}

static const gui_desktop_shell_backend mock_backend={
	.launch=mock_launch,
	.activate_task=mock_activate_task,
	.close_task=mock_close_task,
	.activate_desktop=mock_activate_desktop,
	.present=mock_present,
	.clock_text=mock_clock,
};

static void reset_shell(uint32_t width,uint32_t height,gui_desktop_shell_mode mode){
	memset(&test_mock,0,sizeof(test_mock));
	test_mock.next_task=100;
	gui_desktop_shell_destroy(&test_shell);
	gui_desktop_shell_init(&test_shell);
	check(gui_desktop_shell_set_backend(&test_shell,&mock_backend,&test_mock)==0,
		"backend installs");
	check(gui_desktop_shell_configure(&test_shell,width,height,mode)==0,
		"shell configures");
}

static gui_point rect_center(const gui_rect*rect){
	return (gui_point){
		rect->x+(int32_t)(rect->width/2),
		rect->y+(int32_t)(rect->height/2),
	};
}

static int click_rect(const gui_rect*rect){
	gui_point point=rect_center(rect);
	if(gui_desktop_shell_pointer(&test_shell,point,true)<0)return -1;
	return gui_desktop_shell_pointer(&test_shell,point,false);
}

static bool add_numbered_apps(size_t count){
	char name[48],command[64];
	for(size_t index=0;index<count;index++){
		(void)snprintf(name,sizeof(name),"Application %zu",index);
		(void)snprintf(command,sizeof(command),"/bin/application-%zu",index);
		if(gui_desktop_shell_add_app(
			&test_shell,2000U+(uint32_t)index,name,command
		)<0)return false;
	}
	return true;
}

static void test_desktop_model(void){
	static const uint32_t desktops[]={0,1,2,3};
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_AUTO);
	check(test_shell.mode==GUI_DESKTOP_SHELL_MODE_DESKTOP,
		"wide auto layout selects desktop mode");
	check(gui_desktop_shell_set_desktops(&test_shell,desktops,4,0)==0,
		"desktop model accepts virtual desktops");
	check(gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/sh")==0&&
		gui_desktop_shell_add_app(&test_shell,2,"Files","/bin/ls")==0,
		"desktop launcher accepts applications");
	check(!gui_rect_empty(&test_shell.layout.top_panel)&&
		!gui_rect_empty(&test_shell.layout.bottom_panel)&&
		!gui_rect_empty(&test_shell.layout.workspace),
		"desktop layout reserves two panels and a workspace");
	check(!gui_rect_empty(&test_shell.layout.desktop_apps[0])&&
		gui_desktop_shell_hit_test(&test_shell,rect_center(
			&test_shell.layout.desktop_apps[0]
		)).kind==GUI_DESKTOP_SHELL_HIT_APP&&
		gui_desktop_shell_hit_test(&test_shell,rect_center(
			&test_shell.layout.desktop_apps[0]
		)).index==0,
		"desktop workspace lays out clickable application icons");
	check(click_rect(&test_shell.layout.launcher)==0&&test_shell.launcher_open,
		"launcher button opens the application grid");
	check(!gui_rect_empty(&test_shell.layout.apps[0])&&
		click_rect(&test_shell.layout.apps[0])==0&&test_mock.launches==1&&
		test_shell.task_count==1&&test_shell.active_task==0&&!test_shell.launcher_open,
		"application hit launches and activates a tracked task");
	check(gui_desktop_shell_add_task(&test_shell,200,0,"Editor")==0&&
		click_rect(&test_shell.layout.tasks[1])==0&&test_mock.task==200&&
		test_shell.active_task==1,
		"task button activates the selected task");
	check(click_rect(&test_shell.layout.desktops[1])==0&&
		test_mock.desktop==1&&test_shell.active_desktop==1&&
		test_shell.active_task==GUI_DESKTOP_SHELL_NO_INDEX,
		"desktop switch updates backend and active model");
	check(gui_desktop_shell_add_task(&test_shell,201,1,"Monitor")==0&&
		!gui_rect_empty(&test_shell.layout.tasks[2]),
		"task bar only lays out tasks on the active desktop");
	check(gui_desktop_shell_remove_task(&test_shell,201)==0&&
		test_shell.task_count==2,"exited task is removed from the task list");
}

static void test_dynamic_desktop_model(void){
	uint32_t desktops[64];
	size_t page,first;
	struct window_ioctl_window window={
		.version=WINDOW_ABI_VERSION,
		.id=9000,
		.desktop_id=4096,
		.owner_pid=9000,
		.generation=1,
	};
	for(size_t index=0;index<ARRAY_SIZE(desktops);index++)desktops[index]=(uint32_t)index;
	strcpy(window.title,"Dynamic desktop");
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_set_desktops(
		&test_shell,desktops,ARRAY_SIZE(desktops),desktops[63]
	)==0&&test_shell.desktop_count==ARRAY_SIZE(desktops)&&
		test_shell.desktop_capacity>=ARRAY_SIZE(desktops)&&test_shell.active_desktop==63&&
		test_shell.desktops[63]==63&&test_shell.layout.desktops==test_shell.desktop_frames,
		"generic desktop model grows beyond the former eight-desktop limit");
	check(test_shell.desktop_page_count>1&&test_shell.desktop_page>0&&
		!gui_rect_empty(&test_shell.layout.desktops[63])&&
		!gui_rect_empty(&test_shell.layout.desktop_previous)&&
		!gui_rect_empty(&test_shell.layout.desktop_next),
		"generic desktop tabs follow the active desktop and expose page controls");
	page=test_shell.desktop_page;
	check(click_rect(&test_shell.layout.desktop_previous)==0&&
		test_shell.desktop_page+1U==page&&gui_rect_empty(&test_shell.layout.desktops[63]),
		"generic desktop tabs can browse the preceding page without switching desktops");
	first=test_shell.desktop_page*test_shell.desktop_page_size;
	check(first<test_shell.desktop_count&&
		click_rect(&test_shell.layout.desktops[first])==0&&test_shell.active_desktop==first&&
		test_shell.desktop_page==first/test_shell.desktop_page_size,
		"a paged desktop tab activates its global desktop index");
	check(gui_desktop_shell_update_window(&test_shell,&window)==0&&
		test_shell.desktop_count==ARRAY_SIZE(desktops)+1U&&
		test_shell.desktops[ARRAY_SIZE(desktops)]==window.desktop_id,
		"window discovery appends an unknown desktop to dynamic storage");
}

static void test_dynamic_app_model(void){
	char name[48],command[64];
	gui_desktop_shell_hit hit;
	bool added=true;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	for(size_t index=0;index<64;index++){
		(void)snprintf(name,sizeof(name),"Application %zu",index);
		(void)snprintf(command,sizeof(command),"/bin/application-%zu",index);
		if(gui_desktop_shell_add_app(&test_shell,1000U+(uint32_t)index,name,command)<0){
			added=false;
			break;
		}
	}
	check(added&&test_shell.app_count==64&&test_shell.app_capacity>=64&&
		test_shell.apps!=test_shell.app_storage&&test_shell.apps[63].id==1063,
		"generic application model grows beyond its initial inline capacity");
	if(!added){
		gui_desktop_shell_destroy(&test_shell);
		return;
	}
	hit=gui_desktop_shell_hit_test(
		&test_shell,rect_center(&test_shell.layout.desktop_apps[63])
	);
	check(test_shell.layout.apps==test_shell.app_frames&&
		test_shell.layout.desktop_apps==test_shell.desktop_app_frames&&
		!gui_rect_empty(&test_shell.layout.desktop_apps[63])&&
		hit.kind==GUI_DESKTOP_SHELL_HIT_APP&&hit.index==63,
		"dynamic application frames remain owned and hit-testable after layout rebuilds");
	check(gui_desktop_shell_set_launcher_query(&test_shell,"TiOn 6")==0&&
		test_shell.launcher_match_count==5&&test_shell.launcher_matches[0]==6&&
		test_shell.launcher_matches[4]==63,
		"launcher filtering covers every dynamically stored application");
	errno=0;
	check(gui_desktop_shell_add_app(&test_shell,1063,"Duplicate","/bin/duplicate")==-1&&
		errno==EEXIST&&test_shell.app_count==64,
		"dynamic application registration rejects duplicate identifiers without mutation");
	gui_desktop_shell_destroy(&test_shell);
	check(!test_shell.apps&&!test_shell.app_frames&&!test_shell.desktop_app_frames&&
		!test_shell.launcher_matches&&!test_shell.app_count&&!test_shell.app_capacity,
		"dynamic application model releases every owned array");
}

static void test_task_pressure(void){
	static const size_t task_count=512;
	char title[32];
	bool added=true;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	for(size_t index=0;index<task_count;index++){
		(void)snprintf(title,sizeof(title),"Stress task %zu",index);
		if(gui_desktop_shell_add_task(
			&test_shell,4000U+(uint32_t)index,0,title
		)<0){
			added=false;
			break;
		}
	}
	check(added&&test_shell.task_count==task_count&&
		test_shell.task_capacity>=task_count&&
		!gui_rect_empty(&test_shell.layout.tasks[0])&&
		gui_rect_empty(&test_shell.layout.tasks[task_count-1]),
		"task model grows and keeps the visible page bounded under pressure");
	if(added)for(size_t index=task_count;index;index--)
		check(gui_desktop_shell_remove_task(
			&test_shell,4000U+(uint32_t)(index-1U)
		)==0,"task model removes pressure tasks without losing ownership");
	check(!test_shell.task_count&&test_shell.task_capacity>=task_count,
		"task pressure cleanup leaves reusable capacity and no stale tasks");
}

static void test_complete_app_text(void){
	char name[192],command[384];
	memset(name,'n',sizeof(name)-1U),name[sizeof(name)-1U]=0;
	memset(command,'c',sizeof(command)-1U),command[sizeof(command)-1U]=0;
	memcpy(name,"Long application ",sizeof("Long application ")-1U);
	memcpy(command,"/bin/long-command ",sizeof("/bin/long-command ")-1U);
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_add_app(&test_shell,1,name,command)==0&&
		!strcmp(test_shell.apps[0].name,name)&&!strcmp(test_shell.apps[0].command,command),
		"generic application model preserves complete names and commands");
	check(click_rect(&test_shell.layout.desktop_apps[0])==0&&
		test_shell.task_count==1&&!strcmp(test_shell.tasks[0].title,name),
		"launching an application preserves its complete name as the pending task title");
}

static void test_generic_launcher_pagination(void){
	size_t page_size,first;
	gui_desktop_shell_hit hit;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(add_numbered_apps(64),"desktop pagination fixture installs every application");
	if(test_shell.app_count!=64)return;
	check(gui_desktop_shell_key(&test_shell,KEY_MENU,1)==0&&test_shell.launcher_open&&
		test_shell.launcher_page_count>1&&test_shell.launcher_page==0&&
		!gui_rect_empty(&test_shell.layout.launcher_previous)&&
		!gui_rect_empty(&test_shell.layout.launcher_page_label)&&
		!gui_rect_empty(&test_shell.layout.launcher_next),
		"desktop launcher reserves a bounded page footer for a large registry");
	page_size=test_shell.launcher_page_size;
	check(page_size&&page_size<test_shell.launcher_match_count&&
		!gui_rect_empty(&test_shell.layout.apps[0])&&
		gui_rect_empty(&test_shell.layout.apps[page_size]),
		"desktop launcher assigns frames only to applications on the current page");
	if(!page_size||page_size>=test_shell.launcher_match_count)return;
	hit=gui_desktop_shell_hit_test(
		&test_shell,rect_center(&test_shell.layout.launcher_next)
	);
	check(hit.kind==GUI_DESKTOP_SHELL_HIT_LAUNCHER_NEXT&&
		click_rect(&test_shell.layout.launcher_next)==0&&test_shell.launcher_page==1&&
		test_shell.launcher_selection==page_size&&gui_rect_empty(&test_shell.layout.apps[0])&&
		!gui_rect_empty(&test_shell.layout.apps[page_size]),
		"desktop launcher next control advances selection, layout, and hit-test state together");
	check(gui_desktop_shell_key(&test_shell,KEY_LEFT,1)==0&&
		test_shell.launcher_selection==page_size-1U&&test_shell.launcher_page==0&&
		!gui_rect_empty(&test_shell.layout.apps[page_size-1U]),
		"launcher arrow navigation reveals a selection that crosses the page boundary");
	check(gui_desktop_shell_key(&test_shell,KEY_PAGEDOWN,1)==0&&
		test_shell.launcher_page==1&&gui_desktop_shell_set_launcher_query(
			&test_shell,"Application 6"
		)==0&&test_shell.launcher_page==0&&test_shell.launcher_selection==0,
		"PageDown browses the launcher and a new query returns results to page zero");

	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_MOBILE);
	check(add_numbered_apps(64),"mobile pagination fixture installs every application");
	if(test_shell.app_count!=64)return;
	page_size=test_shell.launcher_page_size;
	check(test_shell.launcher_page_count>1&&page_size&&
		!gui_rect_empty(&test_shell.layout.apps[0])&&
		gui_rect_empty(&test_shell.layout.apps[page_size])&&
		click_rect(&test_shell.layout.launcher_next)==0&&test_shell.launcher_page==1,
		"mobile home launcher paginates without compressing the complete registry");
	if(!page_size||page_size>=test_shell.launcher_match_count)return;
	first=test_shell.launcher_page*test_shell.launcher_page_size;
	hit=gui_desktop_shell_hit_test(&test_shell,rect_center(&test_shell.layout.apps[first]));
	check(hit.kind==GUI_DESKTOP_SHELL_HIT_APP&&hit.index==first&&
		click_rect(&test_shell.layout.apps[first])==0&&test_mock.launches==1&&
		!strcmp(test_shell.tasks[0].title,test_shell.apps[first].name),
		"mobile page frames preserve global application indices through pointer activation");
}

static void test_mobile_model(void){
	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_AUTO);
	check(test_shell.mode==GUI_DESKTOP_SHELL_MODE_MOBILE,
		"narrow auto layout selects mobile mode");
	check(gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/sh")==0&&
		!gui_rect_empty(&test_shell.layout.apps[0]),
		"mobile home screen lays out applications");
	check(click_rect(&test_shell.layout.apps[0])==0&&
		test_shell.mobile_view==GUI_DESKTOP_SHELL_MOBILE_APP,
		"mobile launcher enters the full-screen application view");
	check(click_rect(&test_shell.layout.nav_tasks)==0&&
		test_shell.mobile_view==GUI_DESKTOP_SHELL_MOBILE_TASKS&&
		!gui_rect_empty(&test_shell.layout.tasks[0]),
		"mobile task navigation opens the application switcher");
	check(click_rect(&test_shell.layout.tasks[0])==0&&
		test_shell.mobile_view==GUI_DESKTOP_SHELL_MOBILE_APP,
		"mobile switcher returns to the selected application");
	check(click_rect(&test_shell.layout.nav_home)==0&&
		test_shell.mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME,
		"mobile home navigation returns to the application grid");
	check(click_rect(&test_shell.layout.nav_back)==0,
		"mobile back navigation is safe at the home screen");
}

static void test_launcher_search(void){
	char long_query[257];
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/terminal")==0&&
		gui_desktop_shell_add_app(&test_shell,2,"Files","/bin/file-manager")==0&&
		gui_desktop_shell_add_app(&test_shell,3,"Settings","/bin/settings")==0&&
		gui_desktop_shell_add_app(&test_shell,4,"System Monitor","/bin/system-monitor")==0,
		"launcher search fixture accepts applications");
	check(gui_desktop_shell_key(&test_shell,KEY_MENU,1)==0&&test_shell.launcher_open,
		"keyboard opens the searchable launcher");
	check(gui_desktop_shell_set_launcher_query(&test_shell,"MON")==0&&
		test_shell.launcher_match_count==1&&test_shell.launcher_matches[0]==3,
		"launcher filtering is ASCII case insensitive");
	check(gui_desktop_shell_set_launcher_query(&test_shell,"missing")==0&&
		!test_shell.launcher_match_count&&
		test_shell.launcher_selection==GUI_DESKTOP_SHELL_NO_INDEX,
		"launcher exposes an empty no-match result");
	check(gui_desktop_shell_key(&test_shell,KEY_ENTER,1)==0&&!test_mock.launches,
		"Enter is inert when launcher search has no matches");
	errno=0;
	check(gui_desktop_shell_set_launcher_query(&test_shell,"\xc3\xa9")==-1&&
		errno==EILSEQ&&!strcmp(test_shell.launcher_query,"missing"),
		"launcher rejects unsupported UTF-8 without changing its query");
	memset(long_query,'a',sizeof(long_query)-1U),long_query[sizeof(long_query)-1U]=0;
	check(gui_desktop_shell_set_launcher_query(&test_shell,long_query)==0&&
		test_shell.launcher_query_length==sizeof(long_query)-1U&&
		test_shell.launcher_query_capacity>=sizeof(long_query)&&
		!strcmp(test_shell.launcher_query,long_query),
		"launcher retains a query beyond the former fixed storage bound");
	check(gui_desktop_shell_key(&test_shell,KEY_BACKSPACE,1)==0&&
		test_shell.launcher_query_length==sizeof(long_query)-2U&&
		test_shell.launcher_query[sizeof(long_query)-2U]==0,
		"launcher backspace edits a dynamically grown query");
	check(gui_desktop_shell_activate(
		&test_shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER,0}
	)==0&&!test_shell.launcher_open&&!test_shell.launcher_query_length&&
		test_shell.launcher_match_count==4&&test_shell.launcher_selection==0,
		"closing the launcher clears search and restores every application");
	check(gui_desktop_shell_activate(
		&test_shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER,0}
	)==0&&test_shell.launcher_open&&!test_shell.launcher_query_length,
		"reopening the launcher starts with an empty search");
	for(size_t index=0;index<96;index++)
		check(gui_desktop_shell_key(&test_shell,KEY_A,1)==0,
			"launcher keyboard input grows search storage");
	check(test_shell.launcher_query_length==96&&test_shell.launcher_query_capacity>=97&&
		strlen(test_shell.launcher_query)==96,
		"launcher keyboard editing crosses the former query limit without truncation");
	check(gui_desktop_shell_set_launcher_query(&test_shell,"")==0,
		"launcher clears a keyboard-grown query");
	check(gui_desktop_shell_key(&test_shell,KEY_DOWN,1)==0&&
		test_shell.launcher_selection==3&&
		gui_desktop_shell_key(&test_shell,KEY_UP,1)==0&&
		test_shell.launcher_selection==0,
		"vertical launcher navigation follows the computed grid columns");
	check(gui_desktop_shell_key(&test_shell,KEY_S,1)==0&&
		!strcmp(test_shell.launcher_query,"s")&&test_shell.launcher_match_count==3,
		"printable keyboard input filters the launcher");
	check(gui_desktop_shell_key(&test_shell,KEY_RIGHT,1)==0&&test_shell.launcher_selection==1&&
		gui_desktop_shell_key(&test_shell,KEY_ENTER,1)==0&&test_mock.launches==1&&
		test_shell.tasks[0].owner_pid==100&&!strcmp(test_shell.tasks[0].title,"Settings"),
		"arrow navigation and Enter launch the selected filtered application");
	check(!test_shell.launcher_open&&!test_shell.launcher_query_length,
		"launching resets and closes desktop search");
	check(gui_desktop_shell_key(&test_shell,KEY_MENU,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_LEFTSHIFT,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_S,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_LEFTSHIFT,0)==0&&
		gui_desktop_shell_key(&test_shell,KEY_Y,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_S,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_T,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_E,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_M,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_SPACE,1)==0&&
		gui_desktop_shell_key(&test_shell,KEY_M,1)==0&&
		!strcmp(test_shell.launcher_query,"System m")&&test_shell.launcher_match_count==1,
		"launcher keyboard search accepts shifted letters and spaces");
	check(gui_desktop_shell_key(&test_shell,KEY_BACKSPACE,1)==0&&
		!strcmp(test_shell.launcher_query,"System ")&&
		gui_desktop_shell_key(&test_shell,KEY_ESC,1)==0&&
		!test_shell.launcher_query_length&&test_shell.launcher_open&&
		gui_desktop_shell_key(&test_shell,KEY_ESC,1)==0&&!test_shell.launcher_open,
		"Backspace edits search while Escape resets then closes it");
	check(gui_desktop_shell_set_launcher_query(&test_shell,long_query)==0,
		"launcher allocates query storage before destruction");
	gui_desktop_shell_destroy(&test_shell);
	check(!test_shell.launcher_query&&!test_shell.launcher_query_length&&
		!test_shell.launcher_query_capacity,
		"launcher destruction releases and resets dynamic query storage");
}

static void send_event(
	gui_desktop_shell_input*input,uint16_t type,uint16_t code,int32_t value
){
	struct input_event event={.type=type,.code=code,.value=value};
	check(gui_desktop_shell_handle_evdev(&test_shell,input,&event)==0,
		"evdev event is accepted");
}

static void test_filtered_touch(void){
	gui_desktop_shell_input input;
	gui_point target;
	int32_t raw_x,raw_y;
	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_MOBILE);
	gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/terminal");
	gui_desktop_shell_add_app(&test_shell,2,"Files","/bin/file-manager");
	gui_desktop_shell_add_app(&test_shell,3,"Settings","/bin/settings");
	check(gui_desktop_shell_set_launcher_query(&test_shell,"fi")==0&&
		gui_rect_empty(&test_shell.layout.apps[0])&&
		!gui_rect_empty(&test_shell.layout.apps[1]),
		"mobile filtered layout retains original application indices");
	gui_desktop_shell_input_init(&input,test_shell.width,test_shell.height);
	gui_desktop_shell_input_set_absolute(&input,0,1000,0,1000);
	target=rect_center(&test_shell.layout.apps[1]);
	raw_x=(int32_t)(((int64_t)target.x*1000)/(test_shell.width-1));
	raw_y=(int32_t)(((int64_t)target.y*1000)/(test_shell.height-1));
	send_event(&input,EV_ABS,ABS_MT_POSITION_X,raw_x);
	send_event(&input,EV_ABS,ABS_MT_POSITION_Y,raw_y);
	send_event(&input,EV_ABS,ABS_MT_TRACKING_ID,4);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	send_event(&input,EV_ABS,ABS_MT_TRACKING_ID,-1);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	check(test_mock.launches==1&&!strcmp(test_shell.tasks[0].title,"Files"),
		"touch activates the application represented by a filtered frame");
}

static void test_evdev_input(void){
	static const uint32_t desktops[]={0,1};
	gui_desktop_shell_input input;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	gui_desktop_shell_set_desktops(&test_shell,desktops,2,0);
	gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/sh");
	gui_desktop_shell_input_init(&input,test_shell.width,test_shell.height);
	send_event(&input,EV_KEY,KEY_MENU,1);
	check(test_shell.launcher_open,"keyboard menu key toggles the desktop launcher");
	send_event(&input,EV_KEY,KEY_F2,1);
	check(test_shell.active_desktop==1&&test_mock.desktop==1,
		"function key switches a virtual desktop");
	send_event(&input,EV_REL,REL_X,INT32_MAX);
	send_event(&input,EV_REL,REL_Y,INT32_MAX);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	check(test_shell.pointer.x==(int32_t)test_shell.width-1&&
		test_shell.pointer.y==(int32_t)test_shell.height-1,
		"relative pointer input clamps to display bounds");
	check(gui_desktop_shell_input_set_absolute(&input,0,1000,0,1000)==0,
		"absolute input calibration is accepted");
	send_event(&input,EV_ABS,ABS_X,0);
	send_event(&input,EV_ABS,ABS_Y,1000);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	check(test_shell.pointer.x==0&&test_shell.pointer.y==(int32_t)test_shell.height-1,
		"touch coordinates map through the evdev absolute range");
	send_event(&input,EV_KEY,KEY_LEFTCTRL,1);
	send_event(&input,EV_KEY,KEY_LEFTALT,1);
	send_event(&input,EV_KEY,KEY_Q,1);
	check(!test_shell.running,"keyboard exit chord requests graceful shutdown");
}

static void test_touch_input(void){
	gui_desktop_shell_input input;
	gui_point target;
	int32_t raw_x,raw_y;
	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_MOBILE);
	gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/sh");
	gui_desktop_shell_input_init(&input,test_shell.width,test_shell.height);
	gui_desktop_shell_input_set_absolute(&input,0,1000,0,1000);
	target=rect_center(&test_shell.layout.apps[0]);
	raw_x=(int32_t)(((int64_t)target.x*1000)/(test_shell.width-1));
	raw_y=(int32_t)(((int64_t)target.y*1000)/(test_shell.height-1));
	send_event(&input,EV_ABS,ABS_MT_SLOT,3);
	send_event(&input,EV_ABS,ABS_MT_POSITION_X,raw_x);
	send_event(&input,EV_ABS,ABS_MT_POSITION_Y,raw_y);
	send_event(&input,EV_ABS,ABS_MT_TRACKING_ID,7);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	send_event(&input,EV_ABS,ABS_MT_SLOT,4);
	send_event(&input,EV_ABS,ABS_MT_POSITION_X,0);
	send_event(&input,EV_ABS,ABS_MT_POSITION_Y,0);
	send_event(&input,EV_ABS,ABS_MT_TRACKING_ID,8);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	send_event(&input,EV_ABS,ABS_MT_TRACKING_ID,-1);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	check(input.touch_active&&test_shell.pointer_pressed&&!test_mock.launches,
		"a secondary evdev touch slot cannot move or release the captured contact");
	send_event(&input,EV_ABS,ABS_MT_SLOT,3);
	send_event(&input,EV_ABS,ABS_MT_TRACKING_ID,-1);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	check(test_mock.launches==1&&test_shell.task_count==1&&
		test_shell.mobile_view==GUI_DESKTOP_SHELL_MOBILE_APP,
		"multitouch tracking events launch the touched home-screen app");
}

static struct window_event shell_window_event(
	uint32_t type,int64_t x,int64_t y,uint16_t code,int32_t value
){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=type,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=1,
		.input={
			.local_x=x,
			.local_y=y,
			.input_type=type==WINDOW_EVENT_POINTER_AXIS?EV_REL:0,
			.input_code=code,
			.input_value=value,
		},
	};
}

static void test_axis_navigation(void){
	static const uint32_t desktops[]={0,1,2,3};
	int64_t vertical=0,horizontal=0;
	gui_desktop_shell_input input;
	struct window_event event;
	gui_point target;
	check(desktop_shell_axis_steps(&vertical,&horizontal,REL_WHEEL_HI_RES,60)==0&&
		vertical==60,"partial high-resolution wheel input remains below one navigation step");
	check(desktop_shell_axis_steps(&vertical,&horizontal,REL_WHEEL_HI_RES,60)==-1&&
		!vertical,"high-resolution vertical wheel input emits one previous-page step at 120 units");
	check(desktop_shell_axis_steps(&vertical,&horizontal,REL_HWHEEL_HI_RES,240)==2&&
		!horizontal,"high-resolution horizontal wheel input preserves forward direction and magnitude");
	check(desktop_shell_axis_steps(&vertical,&horizontal,REL_WHEEL,-3)==3,
		"legacy vertical wheel detents map directly to forward page steps");
	check(desktop_shell_axis_page(1,4,20)==3&&desktop_shell_axis_page(2,4,-20)==0,
		"page navigation clamps oversized steps at both collection boundaries");
	check(desktop_shell_axis_wrap(0,4,-1)==3&&desktop_shell_axis_wrap(3,4,2)==1,
		"desktop navigation wraps in both directions without overflow");

	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(add_numbered_apps(64),"axis navigation fixture installs a paginated launcher");
	check(gui_desktop_shell_key(&test_shell,KEY_MENU,1)==0&&test_shell.launcher_page_count>1,
		"axis navigation fixture opens the desktop launcher");
	gui_desktop_shell_input_init(&input,test_shell.width,test_shell.height);
	send_event(&input,EV_REL,REL_WHEEL,-1);
	send_event(&input,EV_REL,REL_WHEEL_HI_RES,-60);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	check(test_shell.launcher_page==0,
		"evdev frame prefers partial high-resolution wheel data over its legacy companion");
	send_event(&input,EV_REL,REL_WHEEL_HI_RES,-60);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	check(test_shell.launcher_page==1,
		"evdev high-resolution wheel remainder advances the launcher exactly once");
	send_event(&input,EV_REL,REL_WHEEL,1);
	send_event(&input,EV_SYN,SYN_REPORT,0);
	check(test_shell.launcher_page==0,"legacy wheel input navigates back one launcher page");
	event=shell_window_event(WINDOW_EVENT_POINTER_AXIS,100,100,REL_WHEEL_HI_RES,-120);
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		test_shell.launcher_page==1,"window high-resolution wheel events navigate the launcher");
	event.input.input_type=EV_ABS,event.input.input_value=120;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		test_shell.launcher_page==1,"non-relative window axis events do not change shell navigation");

	check(gui_desktop_shell_key(&test_shell,KEY_ESC,1)==0&&!test_shell.launcher_open,
		"axis navigation fixture closes the launcher");
	check(gui_desktop_shell_set_desktops(&test_shell,desktops,ARRAY_SIZE(desktops),0)==0,
		"axis navigation fixture installs multiple desktops");
	target=rect_center(&test_shell.layout.desktops[0]);
	event=shell_window_event(WINDOW_EVENT_POINTER_AXIS,target.x,target.y,REL_WHEEL,-1);
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		test_shell.active_desktop==1&&test_mock.desktop==1,
		"wheel input over desktop tabs activates the adjacent desktop");
	event.input.input_value=1;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		test_shell.active_desktop==0,"reverse wheel input returns to the previous desktop");
	for(size_t index=0;index<80;index++){
		char title[32];
		(void)snprintf(title,sizeof(title),"Task %zu",index);
		check(gui_desktop_shell_add_task(&test_shell,5000U+(uint32_t)index,0,title)==0,
			"axis navigation fixture installs a task");
	}
	check(test_shell.task_page_count>1,"axis navigation fixture creates a paginated task bar");
	target=rect_center(&test_shell.layout.tasks[0]);
	event=shell_window_event(WINDOW_EVENT_POINTER_AXIS,target.x,target.y,REL_WHEEL,-1);
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		test_shell.task_page==1,"wheel input over the task bar advances its page");
	event.input.input_value=1;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		!test_shell.task_page,"reverse wheel input returns the task bar to its first page");
}

static void test_window_input(void){
	gui_desktop_shell_input input;
	struct window_event event;
	gui_point target;
	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_MOBILE);
	gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/sh");
	gui_desktop_shell_input_init(&input,test_shell.width,test_shell.height);
	target=rect_center(&test_shell.layout.apps[0]);
	event=shell_window_event(WINDOW_EVENT_TOUCH_DOWN,target.x,target.y,BTN_TOUCH,1);
	event.input.slot=3;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		test_shell.pointer_pressed&&input.touch_active,"window touch down starts one routed contact");
	event.type=WINDOW_EVENT_TOUCH_CANCEL,event.input.slot=4,event.input.input_value=0;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		input.touch_active&&test_shell.pointer_pressed,
		"a different window touch slot cannot cancel the captured contact");
	event.type=WINDOW_EVENT_TOUCH_MOTION,event.flags|=WINDOW_EVENT_OVERFLOW;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		!input.touch_active&&!test_shell.pointer_pressed,
		"window event overflow clears stale shell input capture");
	event=shell_window_event(WINDOW_EVENT_TOUCH_DOWN,target.x,target.y,BTN_TOUCH,1);
	event.input.slot=3;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0,
		"window touch capture restarts after overflow recovery");
	event.type=WINDOW_EVENT_TOUCH_UP,event.input.input_value=0;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		!test_shell.pointer_pressed&&!input.touch_active&&test_mock.launches==1,
		"window touch release activates the hit application");
	event=shell_window_event(WINDOW_EVENT_KEYBOARD_KEY,0,0,KEY_LEFTCTRL,1);
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		test_shell.ctrl_pressed,"window keyboard events update modifier state");
	event.type=WINDOW_EVENT_KEYBOARD_FOCUS_OUT;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)==0&&
		!test_shell.ctrl_pressed,"window focus loss releases shell input state");
	event.version++;
	errno=0;
	check(gui_desktop_shell_handle_window_event(&test_shell,&input,&event)<0&&errno==EPROTO,
		"window input rejects an incompatible ABI version");
}

static void test_managed_windows(void){
	static const uint32_t desktops[]={0,1};
	struct window_ioctl_window window={
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,
		.id=77,
		.desktop_id=0,
		.owner_pid=500,
		.width=640,
		.height=400,
		.generation=5,
	};
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_set_desktops(&test_shell,desktops,2,0)==0&&
		gui_desktop_shell_add_task(&test_shell,500,0,"Launching") ==0,
		"manager model accepts a pending launched process");
	strcpy(window.title,"Terminal");
	check(gui_desktop_shell_update_window(&test_shell,&window)==0&&
		test_shell.task_count==1&&test_shell.tasks[0].id==500&&
		test_shell.tasks[0].window_id==77&&test_shell.tasks[0].owner_pid==500&&
		test_shell.active_task==0&&!strcmp(test_shell.tasks[0].title,"Terminal"),
		"manager enumeration binds a child PID to its directed window id");
	window.flags=WINDOW_STATE_VISIBLE;
	for(uint32_t index=0;index<80;index++){
		window.id=1000+index,window.owner_pid=(int32_t)(1000+index);
		(void)snprintf(window.title,sizeof(window.title),"Window %u",index);
		check(gui_desktop_shell_update_window(&test_shell,&window)==0,
			"dynamic manager window inserts without a fixed task limit");
	}
	check(test_shell.task_count==81&&
		test_shell.task_capacity>GUI_DESKTOP_SHELL_INITIAL_TASKS,
		"task storage grows beyond the historical fixed-capacity limit");
	check(test_shell.task_page_count>1&&test_shell.task_page_size>0&&
		!gui_rect_empty(&test_shell.layout.task_next),
		"large desktop task sets expose bounded pagination controls");
	for(size_t index=0;index<test_shell.task_count;index++)if(!gui_rect_empty(&test_shell.layout.tasks[index]))
		check(test_shell.layout.tasks[index].width>0&&test_shell.layout.tasks[index].height>0,
			"every visible paged task keeps a nonzero stable frame");
	check(click_rect(&test_shell.layout.task_next)==0&&test_shell.task_page==1&&
		gui_rect_empty(&test_shell.layout.tasks[0]),
		"task pagination reaches windows beyond the first bounded page");
	check(click_rect(&test_shell.layout.task_previous)==0&&test_shell.task_page==0,
		"task pagination returns to the preceding page");
	check(gui_desktop_shell_set_active_window(&test_shell,1079)==0&&
		test_shell.active_task==80&&test_shell.task_page>0&&
		!gui_rect_empty(&test_shell.layout.tasks[80]),
		"focusing a paged window reveals its task on the matching page");
	check(gui_desktop_shell_clear_active_window(&test_shell,1000)==0&&
		test_shell.active_task==80,
		"a stale focus-out event cannot clear a newer active window");
	check(gui_desktop_shell_clear_active_window(&test_shell,1079)==0&&
		test_shell.active_task==GUI_DESKTOP_SHELL_NO_INDEX&&test_shell.task_page==0,
		"focus loss clears the matching active window and resets pagination");
	check(gui_desktop_shell_remove_window(&test_shell,1000)==0&&
		test_shell.task_count==80,"manager removal drops exactly one directed window");
	check(gui_desktop_shell_remove_owner(&test_shell,500)==0&&
		test_shell.task_count==80,"child reaping preserves manager-owned windows");
	check(gui_desktop_shell_remove_window(&test_shell,77)==0&&
		test_shell.task_count==79,"manager removal event removes the bound window");
}

static void test_task_close(void){
	gui_desktop_shell_backend without_close=mock_backend;
	struct window_ioctl_window window={
		.version=WINDOW_ABI_VERSION,
		.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,
		.id=77,
		.desktop_id=0,
		.owner_pid=500,
		.width=640,
		.height=400,
		.generation=5,
	};
	gui_desktop_shell_hit hit;
	strcpy(window.title,"Terminal");
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_update_window(&test_shell,&window)==0&&
		!gui_rect_empty(&test_shell.layout.task_closes[0]),
		"manager task receives a distinct close control");
	hit=gui_desktop_shell_hit_test(&test_shell,rect_center(&test_shell.layout.task_closes[0]));
	check(hit.kind==GUI_DESKTOP_SHELL_HIT_TASK_CLOSE&&hit.index==0,
		"task close hit target takes precedence over task activation");
	check(click_rect(&test_shell.layout.task_closes[0])==0&&
		test_mock.task_closes==1&&test_mock.closed_window==77&&
		test_shell.task_count==1&&test_shell.tasks[0].close_requested,
		"close requests reach the backend without removing manager state");
	errno=0;
	check(click_rect(&test_shell.layout.task_closes[0])==-1&&errno==EALREADY&&
		test_shell.task_count==1,
		"duplicate task close requests are rejected while removal is pending");
	errno=0;
	check(gui_desktop_shell_activate(
		&test_shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK,0}
	)==-1&&errno==EBUSY,"a close-pending task cannot be reactivated");
	window.generation++;
	check(gui_desktop_shell_update_window(&test_shell,&window)==0&&
		test_shell.tasks[0].close_requested,
		"manager updates preserve the close-pending state");
	check(gui_desktop_shell_remove_window(&test_shell,77)==0&&!test_shell.task_count,
		"only manager removal completes task closure");

	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	window.id=88,window.generation++;
	check(gui_desktop_shell_update_window(&test_shell,&window)==0,
		"close failure fixture creates a managed task");
	test_mock.fail_close=true,errno=0;
	check(gui_desktop_shell_close_task(&test_shell,0)==-1&&errno==EIO&&
		test_mock.task_closes==1&&!test_shell.tasks[0].close_requested&&
		test_shell.task_count==1,
		"backend close failure leaves the task available for retry");
	without_close.close_task=NULL;
	check(gui_desktop_shell_set_backend(&test_shell,&without_close,&test_mock)==0,
		"task close test can disable backend support");
	errno=0;
	check(gui_desktop_shell_close_task(&test_shell,0)==-1&&errno==ENOSYS,
		"missing backend close support reports ENOSYS");
	errno=0;
	check(gui_desktop_shell_close_task(&test_shell,2)==-1&&errno==ENOENT,
		"stale task indices report ENOENT");

	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	check(gui_desktop_shell_add_task(&test_shell,900,0,"Launching")==0,
		"pending close fixture creates an unbound task");
	check(gui_desktop_shell_close_task(&test_shell,0)==0&&
		test_shell.tasks[0].close_requested&&test_mock.task_closes==1&&
		test_mock.closed_window==WINDOW_UAPI_ID_AUTO,
		"unbound launched tasks request process termination through the backend");

	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_MOBILE);
	window.id=99,window.generation++;
	check(gui_desktop_shell_update_window(&test_shell,&window)==0&&
		gui_desktop_shell_activate(
			&test_shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_TASKS,0}
		)==0&&!gui_rect_empty(&test_shell.layout.task_closes[0])&&
		click_rect(&test_shell.layout.task_closes[0])==0&&test_mock.closed_window==99,
		"mobile task switcher exposes the same close request control");

	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	window.id=100,window.generation++;
	check(gui_desktop_shell_update_window(&test_shell,&window)==0&&
		gui_desktop_shell_global_key(&test_shell,KEY_LEFTMETA,1)==0&&
		gui_desktop_shell_global_key(&test_shell,KEY_Q,1)==0&&
		test_mock.task_closes==1&&test_mock.closed_window==100&&
		test_shell.tasks[0].close_requested,
		"Meta-Q deliberately requests closure of the active managed task");
}

static void test_global_shortcuts(void){
	static const uint32_t desktops[]={0,1};
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	gui_desktop_shell_set_desktops(&test_shell,desktops,2,0);
	gui_desktop_shell_add_task(&test_shell,200,0,"Editor");
	check(gui_desktop_shell_global_key(&test_shell,KEY_F2,1)==0&&
		test_shell.active_desktop==0,"global input leaves unmodified application function keys alone");
	check(gui_desktop_shell_global_key(&test_shell,KEY_LEFTMETA,1)==0&&
		gui_desktop_shell_global_key(&test_shell,KEY_2,1)==0&&
		test_shell.active_desktop==1&&test_mock.desktop==1,
		"global Meta-number shortcut switches the requested desktop");
	check(gui_desktop_shell_global_key(&test_shell,KEY_1,1)==0&&
		test_shell.active_desktop==0,"global shortcut can return to a task's desktop");
	gui_desktop_shell_global_key(&test_shell,KEY_LEFTMETA,0);
	gui_desktop_shell_global_key(&test_shell,KEY_LEFTALT,1);
	check(gui_desktop_shell_global_key(&test_shell,KEY_TAB,1)==0&&
		test_mock.task_activations==1,"global Alt-Tab activates a tracked task");
	gui_desktop_shell_global_reset(&test_shell);
	check(!test_shell.alt_pressed&&!test_shell.ctrl_pressed&&!test_shell.meta_pressed,
		"global input reset releases manager shortcut modifiers");
	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_MOBILE);
	gui_desktop_shell_add_task(&test_shell,300,0,"Terminal");
	test_shell.mobile_view=GUI_DESKTOP_SHELL_MOBILE_APP;
	check(gui_desktop_shell_global_key(&test_shell,KEY_MENU,1)==0&&
		test_shell.mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME,
		"global mobile menu input returns to the visible home view");
}

static void test_render_theme_and_clock(void){
	gui_canvas canvas;
	gui_color pixel;
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/sh");
	check(gui_desktop_shell_set_theme(
		&test_shell,GUI_DESKTOP_SHELL_THEME_LIGHT
	)==0&&test_shell.theme.background.red>200,
		"light theme installs a distinct palette");
	check(gui_desktop_shell_tick(&test_shell)==1&&
		!strcmp(test_shell.clock,"12:34:56")&&test_mock.clock_reads==1,
		"clock backend updates visible shell state");
	memset(test_pixels,0,sizeof(test_pixels));
	check(gui_canvas_init(
		&canvas,test_pixels,sizeof(test_pixels),800,480,800*4,GUI_PIXEL_ARGB8888
	)==0,"render canvas initializes");
	check(gui_desktop_shell_flush(&test_shell,&canvas)==1&&
		test_mock.presents==1&&test_mock.damage.width==800&&
		test_mock.damage.height==480,
		"flush renders and presents complete damage");
	check(gui_canvas_get_pixel(&canvas,0,0,&pixel)==0&&pixel.alpha==255,
		"shell renderer produces visible pixels");
	check(gui_desktop_shell_flush(&test_shell,&canvas)==0&&test_mock.presents==1,
		"clean shell skips redundant presentation");
	check(gui_desktop_shell_set_theme(
		&test_shell,GUI_DESKTOP_SHELL_THEME_HIGH_CONTRAST
	)==0&&test_shell.theme.high_contrast&&test_shell.dirty,
		"high-contrast theme marks the display dirty");
}

static void test_error_paths(void){
	struct window_ioctl_window window={
		.version=WINDOW_ABI_VERSION,
		.id=100,
		.desktop_id=0,
		.owner_pid=500,
		.generation=1,
	};
	reset_shell(320,480,GUI_DESKTOP_SHELL_MODE_MOBILE);
	gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/sh");
	test_mock.fail_launch=true;
	errno=0;
	check(gui_desktop_shell_activate(
		&test_shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_APP,0}
	)<0&&errno==EIO&&test_shell.last_error==EIO&&test_shell.task_count==0,
		"launcher preserves backend failure without adding a task");
	errno=0;
	check(gui_desktop_shell_configure(
		&test_shell,32,32,GUI_DESKTOP_SHELL_MODE_AUTO
	)<0&&errno==ERANGE,"invalid display dimensions are rejected");
	reset_shell(800,480,GUI_DESKTOP_SHELL_MODE_DESKTOP);
	strcpy(window.title,"Existing");
	check(gui_desktop_shell_update_window(&test_shell,&window)==0&&
		gui_desktop_shell_add_app(&test_shell,1,"Terminal","/bin/terminal")==0,
		"task ID collision fixture creates an existing managed window");
	test_mock.next_task=100;
	check(gui_desktop_shell_activate(
		&test_shell,(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_APP,0}
	)==0&&test_shell.task_count==2&&test_shell.tasks[1].id!=100&&
		test_shell.tasks[1].owner_pid==100,
		"launcher keeps a child tracked when its process ID collides with a window task ID");
	test_shell.task_count=SIZE_MAX;
	errno=0;
	check(gui_desktop_shell_add_task(&test_shell,600,0,"Overflow")==-1&&
		errno==EOVERFLOW,"task insertion rejects a wrapped task count");
	test_shell.task_count=2;
}

static void test_input_options(void){
	desktop_shell_input_specs specs={0};
	char paths[64][32];
	for(size_t index=0;index<64;index++){
		unsigned output=index==63U?49U:(unsigned)index;
		(void)snprintf(paths[index],sizeof(paths[index]),"/dev/input/event%zu",index);
		check(desktop_shell_input_specs_add(
			&specs,paths[index],output,index%2U!=0
		)==0,"input configuration grows beyond the former 32-device limit");
	}
	check(specs.count==64&&specs.capacity>=specs.count&&
		!strcmp(specs.items[0].path,"/dev/input/event0")&&
		!specs.items[0].output_bound&&specs.items[0].output==0&&
		specs.items[63].output_bound&&specs.items[63].output==49,
		"dynamic input configuration preserves paths and output bindings");
	errno=0;
	check(desktop_shell_input_specs_add(
		&specs,"/dev/input/invalid",UINT32_MAX,true
	)<0&&errno==EINVAL&&specs.count==64,
		"input configuration rejects the reserved all-ones output index");
	desktop_shell_input_specs_clear(&specs);
	check(!specs.items&&!specs.count&&!specs.capacity,
		"input configuration cleanup releases all dynamic storage");
}

static void test_desktop_list(void){
	desktop_shell_desktop_list list={0};
	for(uint32_t id=64;id;id--)
		check(desktop_shell_desktop_list_append(&list,id)==0,
			"desktop registry grows beyond the former eight-desktop limit");
	check(desktop_shell_desktop_list_append(&list,32)==0&&list.count==65,
		"desktop registry appends desktop identifiers in constant time");
	desktop_shell_desktop_list_sort(&list);
	check(list.count==64&&list.capacity>=list.count&&list.items[0]==1&&list.items[63]==64,
		"desktop registry sorts and deduplicates every dynamically stored identifier");
	check(desktop_shell_desktop_list_find(&list,37)==36&&
		desktop_shell_desktop_list_find(&list,100)==SIZE_MAX,
		"desktop registry finds present identifiers and rejects missing identifiers");
	desktop_shell_desktop_list_clear(&list);
	check(!list.items&&!list.count&&!list.capacity,
		"desktop registry cleanup releases all dynamic storage");
}

static void test_desktop_tabs(void){
	desktop_shell_tab_layout layout=desktop_shell_tab_layout_make(800,64,7);
	desktop_shell_tab_hit hit;
	check(layout.paged&&layout.capacity==8&&layout.first==56&&layout.shown==8&&
		layout.page==7&&layout.page_count==8&&layout.end_x==432&&
		layout.right_reserve==144,
		"desktop tab layout paginates a large registry without consuming the task bar");
	hit=desktop_shell_tab_layout_hit(&layout,layout.x+layout.stride+4,10);
	check(hit.kind==DESKTOP_SHELL_TAB_HIT_DESKTOP&&hit.index==57,
		"desktop tab hit testing maps the current page to global desktop indices");
	check(desktop_shell_tab_layout_hit(&layout,layout.previous_x+4,10).kind==
		DESKTOP_SHELL_TAB_HIT_PREVIOUS&&
		desktop_shell_tab_layout_hit(&layout,layout.next_x+4,10).kind==
		DESKTOP_SHELL_TAB_HIT_NEXT,
		"desktop tab page controls are independently pointer accessible");
	layout=desktop_shell_tab_layout_make(320,64,SIZE_MAX);
	check(layout.paged&&layout.capacity==2&&layout.page==31&&layout.first==62&&
		layout.shown==2&&layout.end_x<=240&&layout.right_reserve==80,
		"narrow desktop panels clamp the requested page and preserve the clock reserve");
	layout=desktop_shell_tab_layout_make(800,4,9);
	check(!layout.paged&&layout.capacity==4&&layout.page==0&&layout.shown==4&&layout.end_x==232,
		"small desktop registries keep direct unpaged tabs");
}

static void test_launcher_apps(void){
	desktop_shell_launcher_apps apps={0};
	char name[32],program[48];
	for(size_t index=0;index<64;index++){
		(void)snprintf(name,sizeof(name),"Application %zu",index);
		(void)snprintf(program,sizeof(program),"/bin/application-%zu",index);
		check(desktop_shell_launcher_apps_add(&apps,name,program)==0,
			"launcher registry grows beyond the former sixteen-application limit");
	}
	check(apps.count==64&&apps.capacity>=apps.count&&
		!strcmp(apps.items[63].name,"Application 63"),
		"dynamic launcher registry preserves every application entry");
	check(desktop_shell_launcher_apps_add_spec(
		&apps,"Application 63=/bin/replacement"
	)==0&&apps.count==64&&!strcmp(apps.items[63].program,"/bin/replacement"),
		"launcher application specifications replace matching names deterministically");
	desktop_shell_launcher_apps_filter(&apps,"TiOn 6");
	check(apps.filtered_count==5&&apps.filtered[0]==6&&apps.filtered[4]==63,
		"launcher search filters the complete dynamic application registry");
	errno=0;
	check(desktop_shell_launcher_apps_add_spec(&apps,"invalid")==-1&&
		errno==EINVAL&&apps.count==64,
		"launcher registry rejects malformed application specifications without mutation");
	desktop_shell_launcher_apps_clear(&apps);
	check(!apps.items&&!apps.filtered&&!apps.count&&!apps.capacity,
		"launcher registry cleanup releases all owned application state");
}

static void test_launcher_pages(void){
	desktop_shell_launcher_page page=desktop_shell_launcher_page_make(64,9,4);
	check(page.paged&&page.capacity==9&&page.page==4&&page.page_count==8&&
		page.first==36&&page.shown==9,
		"launcher pagination exposes a bounded middle page from a large registry");
	page=desktop_shell_launcher_page_make(64,9,SIZE_MAX);
	check(page.paged&&page.page==7&&page.first==63&&page.shown==1,
		"launcher pagination clamps an out-of-range request to the final partial page");
	page=desktop_shell_launcher_page_make(3,0,2);
	check(page.capacity==1&&page.page_count==3&&page.page==2&&page.first==2&&page.shown==1,
		"launcher pagination normalizes a zero geometry capacity without hiding entries");
	page=desktop_shell_launcher_page_make(0,6,SIZE_MAX);
	check(!page.paged&&page.capacity==6&&page.page==0&&page.page_count==1&&
		!page.first&&!page.shown,
		"launcher pagination keeps an empty registry on one stable empty page");
}

static void test_desktop_shortcuts(void){
	desktop_shell_shortcut_layout layout=desktop_shell_shortcut_layout_make(
		0,40,800,440,64,0
	);
	desktop_shell_shortcut_rect first,vertical,column,final;
	desktop_shell_shortcut_hit hit;
	check(!layout.compact&&layout.page.paged&&layout.columns==7&&layout.rows==3&&
		layout.page.capacity==21&&layout.page.page_count==4&&layout.page.shown==21,
		"production desktop shortcuts reserve a footer and bounded visible capacity");
	first=desktop_shell_shortcut_layout_rect(&layout,0);
	vertical=desktop_shell_shortcut_layout_rect(&layout,1);
	column=desktop_shell_shortcut_layout_rect(&layout,layout.rows);
	check(first.width&&first.height&&vertical.x==first.x&&vertical.y>first.y&&
		column.x>first.x&&column.y==first.y&&
		(int64_t)column.x+column.width<=
			(int64_t)layout.workspace.x+layout.workspace.width,
		"desktop shortcut rectangles fill columns vertically and remain in the workspace");
	hit=desktop_shell_shortcut_layout_hit(
		&layout,first.x+(int32_t)(first.width/2U),first.y+(int32_t)(first.height/2U)
	);
	check(hit.kind==DESKTOP_SHELL_SHORTCUT_HIT_APPLICATION&&hit.index==0&&
		desktop_shell_shortcut_layout_hit(
			&layout,layout.next.x+1,layout.next.y+1
		).kind==DESKTOP_SHELL_SHORTCUT_HIT_NEXT,
		"desktop shortcut hit testing distinguishes global applications and page controls");
	layout=desktop_shell_shortcut_layout_make(0,40,800,440,64,1);
	first=desktop_shell_shortcut_layout_rect(&layout,layout.page.first);
	hit=desktop_shell_shortcut_layout_hit(
		&layout,first.x+(int32_t)(first.width/2U),first.y+(int32_t)(first.height/2U)
	);
	check(layout.page.first==21&&hit.kind==DESKTOP_SHELL_SHORTCUT_HIT_APPLICATION&&
		hit.index==21&&!desktop_shell_shortcut_layout_rect(&layout,0).width,
		"shortcut page hit testing preserves application indices across pages");
	layout=desktop_shell_shortcut_layout_make(0,40,800,440,64,SIZE_MAX);
	final=desktop_shell_shortcut_layout_rect(&layout,63);
	check(layout.page.page==3&&layout.page.first==63&&layout.page.shown==1&&
		final.width&&final.height,
		"shortcut layout clamps an excessive request to the final partial page");
	check(desktop_shell_shortcut_workarea_bottom(&layout,480)==0,
		"an ordinary paged shortcut grid does not reserve dock work-area space");
	layout=desktop_shell_shortcut_layout_make(5,9,120,180,64,SIZE_MAX);
	final=desktop_shell_shortcut_layout_rect(&layout,63);
	check(!layout.compact&&layout.columns==1&&layout.rows==1&&layout.page.page==63&&
		final.x>=layout.workspace.x&&final.y>=layout.workspace.y&&
		(int64_t)final.x+final.width<=
			(int64_t)layout.workspace.x+layout.workspace.width&&
		(int64_t)layout.next.x+layout.next.width<=
			(int64_t)layout.workspace.x+layout.workspace.width,
		"narrow desktop shortcut geometry remains bounded and keeps reachable pagination");
	layout=desktop_shell_shortcut_layout_make(0,40,800,440,7,4);
	check(layout.compact&&!layout.page.paged&&!layout.page.page&&
		!layout.previous.width&&!layout.indicator.width&&!layout.next.width&&
		desktop_shell_shortcut_workarea_bottom(&layout,480)==104,
		"a small desktop registry publishes the compact dock's real work-area inset");
	check(desktop_shell_shortcut_workarea_bottom(NULL,480)==0,
		"missing and ordinary shortcut grids do not reserve dock space");
}

static void test_keyboard_grid(void){
	struct key_case{
		char value;
		uint32_t keycode;
		bool shift;
	};
	static const struct key_case key_cases[]={
		{'a',KEY_A,false},{'b',KEY_B,false},{'f',KEY_F,false},
		{'l',KEY_L,false},{'s',KEY_S,false},{'t',KEY_T,false},
		{'z',KEY_Z,false},{'Q',KEY_Q,true},
		{'0',KEY_0,false},{'7',KEY_7,false},{'_',KEY_MINUS,true},
		{':',KEY_SEMICOLON,true},{'?',KEY_SLASH,true},{'\\',KEY_BACKSLASH,false},
	};
	size_t selection=DESKTOP_SHELL_KEYBOARD_NO_INDEX;
	uint32_t keycode=0;
	char value=0;
	bool shift=false;
	for(size_t index=0;index<sizeof(key_cases)/sizeof(key_cases[0]);index++){
		const struct key_case*test=&key_cases[index];
		check(
			desktop_shell_keyboard_key_for_char(test->value,&keycode,&shift)&&
			keycode==test->keycode&&shift==test->shift,
			"on-screen keyboard maps ASCII labels to Linux evdev keycodes"
		);
		check(
			desktop_shell_keyboard_char_for_key(test->keycode,test->shift,&value)&&
			value==test->value,
			"Linux evdev keycodes map back to the requested ASCII character"
		);
	}
	check(!desktop_shell_keyboard_key_for_char('\x01',&keycode,&shift),
		"on-screen keyboard rejects unsupported control characters");
	check(!desktop_shell_keyboard_char_for_key(KEY_ESC,false,&value),
		"non-printable Linux evdev keys are rejected");
	check(desktop_shell_keyboard_key_for_label("l",&keycode,&shift)&&
		keycode==KEY_L&&!shift,
		"on-screen keyboard accepts a single-character key label");
	check(!desktop_shell_keyboard_key_for_label("1#",&keycode,&shift)&&
		!desktop_shell_keyboard_key_for_label("ABC",&keycode,&shift)&&
		!desktop_shell_keyboard_key_for_label("abc",&keycode,&shift),
		"on-screen keyboard rejects layout selector labels");
	selection=desktop_shell_keyboard_grid_move(
		selection,10,3,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_RIGHT
	);
	check(selection==0,"row-major keyboard navigation selects the first item on forward entry");
	selection=desktop_shell_keyboard_grid_move(
		selection,10,3,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_LEFT
	);
	check(selection==9,"row-major keyboard navigation wraps horizontal movement");
	selection=desktop_shell_keyboard_grid_move(
		1,10,3,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_UP
	);
	check(selection==7,"row-major keyboard navigation preserves columns across an incomplete final row");
	selection=desktop_shell_keyboard_grid_move(
		7,10,3,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_DOWN
	);
	check(selection==1,"row-major keyboard navigation wraps vertical movement to the first row");
	selection=desktop_shell_keyboard_grid_move(
		0,10,3,DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_UP
	);
	check(selection==9,"column-major keyboard navigation wraps movement in storage order");
	selection=desktop_shell_keyboard_grid_move(
		1,10,3,DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_RIGHT
	);
	check(selection==4,"column-major keyboard navigation preserves rows across columns");
	selection=desktop_shell_keyboard_grid_move(
		7,10,3,DESKTOP_SHELL_KEYBOARD_GRID_COLUMN_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_RIGHT
	);
	check(selection==1,"column-major keyboard navigation wraps across an incomplete final column");
	selection=desktop_shell_keyboard_grid_move(
		0,0,0,DESKTOP_SHELL_KEYBOARD_GRID_ROW_MAJOR,
		DESKTOP_SHELL_KEYBOARD_GRID_DOWN
	);
	check(selection==DESKTOP_SHELL_KEYBOARD_NO_INDEX,
		"keyboard navigation keeps an empty grid unselected");
}

int main(void){
	test_desktop_model();
	test_dynamic_desktop_model();
	test_dynamic_app_model();
	test_task_pressure();
	test_complete_app_text();
	test_generic_launcher_pagination();
	test_mobile_model();
	test_launcher_search();
	test_evdev_input();
	test_filtered_touch();
	test_touch_input();
	test_window_input();
	test_axis_navigation();
	test_managed_windows();
	test_task_close();
	test_global_shortcuts();
	test_render_theme_and_clock();
	test_error_paths();
	test_input_options();
	test_desktop_list();
	test_desktop_tabs();
	test_launcher_apps();
	test_launcher_pages();
	test_desktop_shortcuts();
	test_keyboard_grid();
	gui_desktop_shell_destroy(&test_shell);
	if(failures){
		printf("desktop-shell selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("desktop-shell selftest: all checks passed");
	return 0;
}
