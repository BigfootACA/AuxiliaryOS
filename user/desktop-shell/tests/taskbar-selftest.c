/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../taskbar.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static unsigned failures;

static int record_minimize(uint32_t id,void*opaque){
	uint32_t*recorded=opaque;
	if(!recorded||!id)return -1;
	*recorded=id;
	return 0;
}

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static desktop_shell_launcher_app app(const char*id,const char*name,const char*program){
	return (desktop_shell_launcher_app){
		.id=(char*)id,.name=(char*)name,.label=(char*)name,.program=(char*)program,
	};
}

int main(void){
	desktop_shell_launcher_apps apps={0};
	desktop_shell_taskbar bar={0};
	desktop_shell_launcher_app app_items[]={
		app("terminal","Terminal","/bin/terminal"),
		app("editor","Editor","/bin/editor"),
		app("settings","Settings","/bin/settings"),
	};
	struct wm_window_info windows[]={
		{.id=11,.desktop_id=2,.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,
			.title="Editor",.application="editor"},
		{.id=12,.desktop_id=2,.flags=WINDOW_STATE_VISIBLE,.title="Terminal",
			.application="terminal"},
		{.id=13,.desktop_id=1,.flags=WINDOW_STATE_VISIBLE,.title="Settings",
			.application="settings"},
		{.id=14,.desktop_id=2,.flags=WINDOW_STATE_VISIBLE,.title="Monitor"},
		{.id=15,.desktop_id=2,.flags=WINDOW_STATE_VISIBLE},
	};
	apps.items=app_items;
	apps.count=3;
	apps.capacity=3;
	check(desktop_shell_taskbar_build(
		&bar,&apps,3,windows,5,2
	)==0&&bar.count==5&&bar.items[0].app_index==0&&
		bar.items[0].window_index==1&&bar.items[1].app_index==1&&
		bar.items[1].window_index==0&&bar.items[2].app_index==2&&
		bar.items[2].window_index==SIZE_MAX&&bar.items[3].app_index==SIZE_MAX&&
		bar.items[3].window_index==3&&bar.items[4].app_index==SIZE_MAX&&
		bar.items[4].window_index==4,
		"pinned applications stay first and running windows, including untitled ones, follow");
	check(desktop_shell_taskbar_item_active_index(&bar,windows,5,11)==1,
		"the focused running application selects its pinned taskbar item");
	check(desktop_shell_taskbar_action_for(
		&bar.items[1],windows,5,11
	)==DESKTOP_SHELL_TASKBAR_MINIMIZE&&
		desktop_shell_taskbar_action_for(&bar.items[0],windows,5,11)==
		DESKTOP_SHELL_TASKBAR_ACTIVATE&&
		desktop_shell_taskbar_action_for(&bar.items[2],windows,5,11)==
		DESKTOP_SHELL_TASKBAR_LAUNCH,
		"taskbar activation switches windows, minimizes the active one, and launches idle pins");
	{
		size_t stale_index=SIZE_MAX;
		check(!desktop_shell_taskbar_find_window_index(
			windows,5,999,2,&stale_index
		)&&stale_index==SIZE_MAX,
			"a stale taskbar id is rejected without transferring the window list");
	}
	windows[0].flags=WINDOW_STATE_VISIBLE;
	check(desktop_shell_taskbar_item_active_index(&bar,windows,5,11)==SIZE_MAX,
		"a visible but unfocused window leaves no selected taskbar item");
	check(desktop_shell_taskbar_action_for(&bar.items[1],windows,5,11)==
		DESKTOP_SHELL_TASKBAR_ACTIVATE,
		"a stale active id cannot minimize a window that lost focus");
	check(desktop_shell_taskbar_action_for_focus(
		&bar.items[1],windows,5,11,0
	)==DESKTOP_SHELL_TASKBAR_MINIMIZE&&
		desktop_shell_taskbar_action_for_focus(
			&bar.items[1],windows,5,11,12
		)==DESKTOP_SHELL_TASKBAR_ACTIVATE,
		"a taskbar pointer-down focus handoff still minimizes the pressed app");
	{
		uint32_t minimized_id=0;
		bool did_minimize=false;
		check(desktop_shell_taskbar_minimize_if_pressed(
			&bar.items[1],windows,5,11,0,record_minimize,&minimized_id,
			&did_minimize
		)==0&&did_minimize&&minimized_id==11,
			"an end-to-end taskbar click invokes minimize after shell focus handoff");
		minimized_id=0;
		did_minimize=false;
		check(desktop_shell_taskbar_minimize_if_pressed(
			&bar.items[1],windows,5,11,12,record_minimize,&minimized_id,
			&did_minimize
		)==0&&!did_minimize&&!minimized_id,
			"a different current focus prevents an accidental taskbar minimize");
	}
	strcpy(windows[1].title,"Build shell");
	check(desktop_shell_taskbar_build(&bar,&apps,3,windows,5,2)==0&&
		bar.items[0].window_index==1&&bar.count==5,
		"a retitled application stays grouped by its stable identity");
	windows[1].application[0]=0;
	check(desktop_shell_taskbar_build(&bar,&apps,3,windows,5,2)==0&&
		bar.items[0].window_index==SIZE_MAX&&bar.count==6,
		"legacy windows without an identity retain title compatibility");
	errno=0;
	check(desktop_shell_taskbar_build(&bar,&apps,4,windows,5,2)<0&&errno==EINVAL,
		"taskbar rejects a pinned count beyond the application registry");
	desktop_shell_taskbar_clear(&bar);
	desktop_shell_taskbar_test_set_allocation_failure(true);
	errno=0;
	check(desktop_shell_taskbar_build(&bar,&apps,3,windows,5,2)<0&&errno==ENOMEM&&
		!bar.items&&!bar.count&&!bar.capacity,
		"allocation failure clears the taskbar model without leaking items");
	desktop_shell_taskbar_test_set_allocation_failure(false);
	{
		desktop_shell_taskbar_launches launches={0};
		struct wm_window_info launched={.id=21,.owner_pid=42};
		desktop_shell_taskbar_launch_add(&launches,"/bin/editor",42,100);
		check(desktop_shell_taskbar_launch_pending(&launches,"/bin/editor",50)&&
			launches.count==1,"pending launches suppress a duplicate click");
		desktop_shell_taskbar_launch_add(&launches,"/bin/editor",43,100);
		check(launches.count==1,"a second pending launch for one program is rejected");
		desktop_shell_taskbar_launch_reconcile(&launches,&launched,1,60);
		check(!launches.count,"a window appearing for the child clears pending state");
		desktop_shell_taskbar_launch_add(&launches,"/bin/editor",43,100);
		check(!desktop_shell_taskbar_launch_pending(&launches,"/bin/editor",101)&&
			!launches.count,"an expired child does not suppress a later launch");
	}
	errno=0;
	check(desktop_shell_taskbar_build(NULL,&apps,2,windows,5,2)<0&&errno==EINVAL,
		"taskbar rejects a missing model without mutating application data");
	desktop_shell_taskbar_clear(&bar);
	if(failures){
		printf("taskbar selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("taskbar selftest: all checks passed");
	return 0;
}
