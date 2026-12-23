/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-principal.h>
#include<errno.h>
#include<gui/desktop-entry.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/window.h>
#include<unistd.h>

void gui_session_app_ids(uid_t*uid,gid_t*gid){
	*uid=WINDOW_SESSION_APP_UID;
	*gid=WINDOW_GUI_CLIENT_GID;
}

bool gui_session_app_uid(uid_t uid){
	return uid==WINDOW_SESSION_APP_UID;
}

static int app_capset(uint64_t granted){
	struct __user_cap_header_struct header={.version=_LINUX_CAPABILITY_VERSION_3};
	struct __user_cap_data_struct data[2]={0};
	data[0].effective=data[0].permitted=data[0].inheritable=(uint32_t)granted;
	data[1].effective=data[1].permitted=data[1].inheritable=(uint32_t)(granted>>32);
	return capset(&header,data);
}

int gui_session_app_principal(uint64_t granted,uint32_t groups){
	uint32_t ids[GUI_DESKTOP_ENTRY_GROUPS_MAX];
	gid_t list[GUI_DESKTOP_ENTRY_GROUPS_MAX];
	uid_t uid;
	gid_t gid;
	size_t count=gui_desktop_entry_group_ids(groups,ids,GUI_DESKTOP_ENTRY_GROUPS_MAX);
	if(count>GUI_DESKTOP_ENTRY_GROUPS_MAX){
		errno=E2BIG;
		return -1;
	}
	for(size_t index=0;index<count;index++)
		list[index]=(gid_t)ids[index];
	gui_session_app_ids(&uid,&gid);
	if(prctl(PR_AUX_SET_APP_IDENTITY,0,0,0,0)<0||
		setgroups(count,count?list:NULL)<0||
		prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)<0||
		prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_CLEAR_ALL,0,0,0)<0||
		prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0)<0)
		return -1;
	/* Granted capabilities survive the change of user only with KEEPCAPS. */
	if(granted&&prctl(PR_SET_KEEPCAPS,1,0,0,0)<0)
		return -1;
	if(setresgid(gid,gid,gid)<0||setresuid(uid,uid,uid)<0||app_capset(granted)<0)
		return -1;
	/* Ambient bits carry the grant across this one exec; libc clears them. */
	for(unsigned cap=0;cap<64;cap++)
		if((granted>>cap&1U)&&
			prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_RAISE,cap,0,0)<0)
			return -1;
	if(granted&&prctl(PR_SET_KEEPCAPS,0,0,0,0)<0)
		return -1;
	return 0;
}
