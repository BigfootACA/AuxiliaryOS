/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../taskbar.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static desktop_shell_launcher_app app(const char*name,const char*program){
	return (desktop_shell_launcher_app){
		.name=(char*)name,.label=(char*)name,.program=(char*)program,
	};
}

int main(void){
	desktop_shell_launcher_apps apps={0};
	desktop_shell_taskbar bar={0};
	desktop_shell_launcher_app app_items[]={
		app("Terminal","/bin/terminal"),
		app("Editor","/bin/editor"),
		app("Settings","/bin/settings"),
	};
	struct wm_window_info windows[]={
		{.id=11,.desktop_id=2,.flags=WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED,
			.title="Editor"},
		{.id=12,.desktop_id=2,.flags=WINDOW_STATE_VISIBLE,.title="Terminal"},
		{.id=13,.desktop_id=1,.flags=WINDOW_STATE_VISIBLE,.title="Settings"},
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
	windows[0].flags=0;
	check(desktop_shell_taskbar_item_active_index(&bar,windows,5,11)==SIZE_MAX,
		"a hidden focus leaves no selected taskbar item");
	errno=0;
	check(desktop_shell_taskbar_build(&bar,&apps,4,windows,5,2)<0&&errno==EINVAL,
		"taskbar rejects a pinned count beyond the application registry");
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
