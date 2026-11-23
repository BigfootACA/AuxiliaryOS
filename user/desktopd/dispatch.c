/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../multicall.h"

int desktop_session_main(int argc,char**argv);
int desktop_tasks_main(int argc,char**argv);
int window_manager_main(int argc,char**argv);
int screenshot_main(int argc,char**argv);
int desktop_shell_main(int argc,char**argv);
int notificationd_main(int argc,char**argv);
int notify_send_main(int argc,char**argv);
int portal_main(int argc,char**argv);
int file_activity_main(int argc,char**argv);
int input_activity_main(int argc,char**argv);
int message_activity_main(int argc,char**argv);
int imaged_main(int argc,char**argv);
int wallpaperd_main(int argc,char**argv);
int assistive_applet_main(int argc,char**argv);
int open_main(int argc,char**argv);
int app_registry_main(int argc,char**argv);
int live_wallpaperd_main(int argc,char**argv);

static const multicall_applet applets[]={
	{"desktop-session",desktop_session_main},
	{"tasks",desktop_tasks_main},
	{"window-manager",window_manager_main},
	{"screenshot",screenshot_main},
	{"desktop-shell",desktop_shell_main},
	{"notificationd",notificationd_main},
	{"notify-send",notify_send_main},
	{"portald",portal_main},
	{"file-chooser-activity",file_activity_main},
	{"input-activity",input_activity_main},
	{"message-activity",message_activity_main},
	{"imaged",imaged_main},
	{"wallpaperd",wallpaperd_main},
	{"assistive",assistive_applet_main},
	{"open",open_main},
	{"app-registry",app_registry_main},
	{"live-wallpaperd",live_wallpaperd_main},
	{NULL,NULL},
};

int main(int argc,char**argv){
	return multicall_main("desktopd","desktop-session",argc,argv,applets);
}
