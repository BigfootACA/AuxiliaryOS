/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>
#include<fcntl.h>
#include<kernel/task/task.h>
#include<limits.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/pidfd.h>
#include<unistd.h>

#define WM_CGROUP_ROOT "/sys/fs/cgroup"
/* esysmgr starts each application in a group of its own, apps/<instance>, under its display. */
#define WM_SESSION_GROUP "/system/desktop-session/"
#define WM_APP_DIRECTORY_BUFFER 2048U

/* The target libc exposes Linux getdents64, but has no POSIX dirent stream. */
typedef struct wm_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}wm_dirent64;

int wm_app_lookup(pid_t pid,uint64_t*instance){
	char path[64],line[256],*group,*apps;
	FILE*file;
	*instance=0;
	snprintf(path,sizeof(path),"/proc/%d/cgroup",(int)pid);
	if(!(file=fopen(path,"re")))return -1;
	group=fgets(line,sizeof(line),file);
	(void)fclose(file);
	if(!group){errno=ESRCH;return -1;}
	line[strcspn(line,"\n")]=0;
	if(strncmp(line,"0::" WM_SESSION_GROUP,sizeof("0::" WM_SESSION_GROUP)-1)||
		!(apps=strstr(line,"/apps/")))return 0;
	*instance=strtoull(apps+sizeof("/apps/")-1,NULL,10);
	return 0;
}

static void wm_app_list_directory(
	const char*path,uint64_t above,uint64_t*instances,size_t capacity,size_t*count,uint64_t*left
){
	char buffer[WM_APP_DIRECTORY_BUFFER];
	uint64_t instance,out;
	ssize_t length;
	int fd;
	if((fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return;
	while((length=getdents64(fd,buffer,sizeof(buffer)))>0){
		for(size_t offset=0;offset+offsetof(wm_dirent64,name)+1U<=(size_t)length;){
			wm_dirent64*app=(void*)(buffer+offset);
			size_t minimum=offsetof(wm_dirent64,name)+1U;
			if(app->record_length<minimum||app->record_length>(size_t)length-offset||
				!memchr(app->name,0,app->record_length-offsetof(wm_dirent64,name)))break;
			offset+=app->record_length;
			if((instance=strtoull(app->name,NULL,10))<=above)continue;
			if(*count<capacity){
				instances[(*count)++]=instance;
				continue;
			}
			out=instance;
			if(capacity){
				size_t lowest=0;
				for(size_t index=1;index<*count;index++)
					if(instances[index]<instances[lowest])lowest=index;
				if(instances[lowest]<instance)out=instances[lowest],instances[lowest]=instance;
			}
			if(out>*left)*left=out;
		}
	}
	(void)close(fd);
}

size_t wm_app_list(uint64_t above,uint64_t*instances,size_t capacity,uint64_t*left){
	static const char root[]=WM_CGROUP_ROOT WM_SESSION_GROUP;
	char path[sizeof(root)+NAME_MAX+sizeof("/apps")];
	char buffer[WM_APP_DIRECTORY_BUFFER];
	ssize_t length;
	int fd;
	size_t count=0;
	*left=0;
	if((fd=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return 0;
	while((length=getdents64(fd,buffer,sizeof(buffer)))>0){
		for(size_t offset=0;offset+offsetof(wm_dirent64,name)+1U<=(size_t)length;){
			wm_dirent64*display=(void*)(buffer+offset);
			size_t minimum=offsetof(wm_dirent64,name)+1U;
			if(display->record_length<minimum||display->record_length>(size_t)length-offset||
				!memchr(display->name,0,display->record_length-offsetof(wm_dirent64,name)))break;
			offset+=display->record_length;
			if(display->name[0]=='.')continue;
			if((size_t)snprintf(path,sizeof(path),"%s%s/apps",root,display->name)>=sizeof(path))continue;
			wm_app_list_directory(path,above,instances,capacity,&count,left);
		}
	}
	(void)close(fd);
	return count;
}

bool wm_owner_matches(const ipcbus_message*message,const gui_window_manager_window*window){
	return message&&window&&window->birth&&message->bus&&message->tgid>0&&
		window->owner_uid==message->uid&&
		window->owner_tgid==message->tgid&&window->owner_bus==message->bus;
}

bool wm_pidfd_alive(int fd){
	struct pollfd watched={.fd=fd,.events=POLLIN};
	return fd>=0&&poll(&watched,1,0)==0;
}

void wm_trust_init(wm_state*state){
	/* What already runs, as after a restart of the manager, is not launching. */
	(void)wm_app_list(0,NULL,0,&state->launch_focus.floor);
	state->trust.supervisor_fd=state->trust.shell_fd=state->trust.touchpad_fd=-1;
	state->trust.supervisor_tgid=getppid();
	if(state->trust.supervisor_tgid>1)
		state->trust.supervisor_fd=pidfd_open(state->trust.supervisor_tgid,0);
}

static void wm_trust_clear_shell(wm_state*state){
	wm_trust*trust=&state->trust;
	if(trust->shell_fd>=0)close(trust->shell_fd);
	trust->shell_fd=-1;
	trust->shell_tgid=0;
	trust->shell_bus=trust->shell_birth=0;
	trust->shell_id=0;
}

static void wm_trust_clear_touchpad(wm_state*state){
	wm_trust*trust=&state->trust;
	if(trust->touchpad_fd>=0)close(trust->touchpad_fd);
	trust->touchpad_fd=-1;
	trust->touchpad_tgid=0;
	trust->touchpad_bus=0;
}

void wm_trust_fini(wm_state*state){
	wm_trust_clear_shell(state);
	wm_trust_clear_touchpad(state);
	if(state->trust.supervisor_fd>=0)close(state->trust.supervisor_fd);
	state->trust.supervisor_fd=-1;
}

int wm_trust_delegate(wm_state*state,pid_t session){
	if(getppid()!=1||session<=1){errno=EINVAL;return -1;}
	if((state->trust.supervisor_fd=pidfd_open(session,0))<0)return -1;
	state->trust.supervisor_tgid=session;
	state->trust.delegated=true;
	return 0;
}

/* in_session: the caller's process is in the desktop-session unit's own group. */
bool wm_trust_supervisor_identity(const wm_trust*trust,const ipcbus_message*message,bool in_session){
	bool session=in_session&&message->role==AUX_ROLE_SERVICE;
	/* A delegated WM is esysmgr's child: only the session process it was given supervises it. */
	if(trust->delegated)return session&&message->tgid==trust->supervisor_tgid;
	return session||(message->uid==0&&message->tgid==trust->supervisor_tgid);
}

static bool wm_trust_supervisor(int bus,const wm_trust*trust,const ipcbus_message*message){
	if(!message||!message->bus||
		(trust->supervisor_bus&&message->bus!=trust->supervisor_bus)||
		!wm_pidfd_alive(trust->supervisor_fd))return false;
	return wm_trust_supervisor_identity(trust,message,
		message->role==AUX_ROLE_SERVICE&&ipcbus_peer_in_unit(bus,message,"desktop-session"));
}

int32_t wm_on_authorize_shell(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	wm_trust*trust=&state->trust;
	int64_t tgid;
	int fd;
	(void)bus,(void)call;
	if(!wm_trust_supervisor(bus,trust,message))return -EPERM;
	if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_MAP||ipcbus_view_count(message->value)!=2||
		!ipcbus_view_int(ipcbus_view_get(message->value,"tgid"),&tgid)||tgid<=1||tgid>INT32_MAX)
		return -EINVAL;
	if((fd=ipcbus_view_fd(ipcbus_view_get(message->value,"process")))<0)return -EINVAL;
	if(!wm_pidfd_alive(fd))return -ESTALE;
	if(trust->shell_tgid==tgid&&wm_pidfd_alive(trust->shell_fd))return 0;
	fd=ipcbus_view_take_fd(ipcbus_view_get(message->value,"process"));
	if(fd<0)return -EINVAL;
	wm_trust_clear_shell(state);
	trust->supervisor_bus=message->bus;
	trust->shell_tgid=(pid_t)tgid;
	trust->shell_fd=fd;
	return 0;
}

int32_t wm_on_authorize_touchpad(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	wm_trust*trust=&state->trust;
	int64_t tgid;
	int fd;
	(void)bus,(void)call;
	if(!wm_trust_supervisor(bus,trust,message))return -EPERM;
	if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_MAP||ipcbus_view_count(message->value)!=2||
		!ipcbus_view_int(ipcbus_view_get(message->value,"tgid"),&tgid)||tgid<=1||tgid>INT32_MAX)
		return -EINVAL;
	if((fd=ipcbus_view_fd(ipcbus_view_get(message->value,"process")))<0)return -EINVAL;
	if(!wm_pidfd_alive(fd))return -ESTALE;
	if(trust->touchpad_tgid==tgid&&wm_pidfd_alive(trust->touchpad_fd)){
		return 0;
	}
	fd=ipcbus_view_take_fd(ipcbus_view_get(message->value,"process"));
	if(fd<0)return -EINVAL;
	wm_trust_clear_touchpad(state);
	trust->supervisor_bus=message->bus;
	trust->touchpad_tgid=(pid_t)tgid;
	trust->touchpad_bus=message->bus;
	trust->touchpad_fd=fd;
	return 0;
}

int32_t wm_on_attach_shell(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	wm_state*state=userdata;
	wm_trust*trust=&state->trust;
	gui_window_manager_window window;
	ipcbus_view ref=ipcbus_view_get(message->value,"surface");
	int64_t id,birth;
	(void)bus,(void)call;
	if(!message->bus||message->tgid!=trust->shell_tgid||
		(trust->shell_bus&&message->bus!=trust->shell_bus)||
		!wm_pidfd_alive(trust->shell_fd)||!wm_pidfd_alive(trust->supervisor_fd))return -EPERM;
	if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_MAP||ipcbus_view_count(message->value)!=1||
		ipcbus_view_type(ref)!=IPCBUS_TYPE_MAP||ipcbus_view_count(ref)!=2||
		!ipcbus_view_int(ipcbus_view_get(ref,"id"),&id)||id<=0||id>UINT32_MAX||
		!ipcbus_view_int(ipcbus_view_get(ref,"birth"),&birth)||birth<=0)return -EINVAL;
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,(uint32_t)id,0,&window)<0)return -errno;
	if(!wm_owner_matches(message,&window)||strcmp(window.title,"Desktop Shell"))return -EPERM;
	if(window.birth!=(uint64_t)birth||(trust->shell_id&&(trust->shell_id!=id||trust->shell_birth!=window.birth)))return -ESTALE;
	trust->shell_uid=message->uid;
	trust->shell_gid=message->gid;
	trust->shell_bus=message->bus;
	trust->shell_id=window.id;
	trust->shell_birth=window.birth;
	trust->shell_doubts=0;
	return 0;
}

/*
 * A shell that is gone or another's loses its trust at once. One that cannot be
 * looked up keeps it for a few more looks: each of its requests is checked anyway.
 */
void wm_trust_check_shell(wm_state*state){
	wm_trust*trust=&state->trust;
	ipcbus_message shell={
		.uid=trust->shell_uid,.gid=trust->shell_gid,.tgid=trust->shell_tgid,.bus=trust->shell_bus,
	};
	if(!trust->shell_id)return;
	if(wm_trust_shell(state,&shell))trust->shell_doubts=0;
	else if(errno==EPERM||errno==ENOENT||errno==ESTALE||++trust->shell_doubts>=WM_TRUST_SHELL_DOUBTS)
		wm_trust_clear_shell(state);
}

bool wm_trust_shell(wm_state*state,const ipcbus_message*message){
	wm_trust*trust=&state->trust;
	gui_window_manager_window window;
	if(!trust->shell_id||message->gid!=trust->shell_gid||
		message->tgid!=trust->shell_tgid||message->bus!=trust->shell_bus||
		!wm_pidfd_alive(trust->shell_fd)||!wm_pidfd_alive(trust->supervisor_fd)){errno=EPERM;return false;}
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,trust->shell_id,0,&window)<0)return false;
	if(!wm_owner_matches(message,&window)||window.birth!=trust->shell_birth){errno=EPERM;return false;}
	return true;
}

bool wm_trust_touchpad(const wm_state*state,const ipcbus_message*message){
	const wm_trust*trust=&state->trust;
	return message&&message->role==AUX_ROLE_SERVICE&&message->bus&&
		message->tgid==trust->touchpad_tgid&&
		wm_pidfd_alive(trust->touchpad_fd)&&wm_pidfd_alive(trust->supervisor_fd);
}

/* The system UI's requests: root's, or those of the shell this manager has attached. */
bool wm_system_caller(wm_state*state,const ipcbus_message*message){
	if(!message)return false;
	return !message->uid||wm_trust_shell(state,message);
}

int wm_owned_window(wm_state*state,const ipcbus_message*message,uint32_t id,gui_window_manager_window*window){
	if(!message->bus||message->tgid<=0){errno=EPERM;return -1;}
	if(gui_window_client_manager_window(&state->manager,WINDOW_QUERY_BY_ID,0,id,0,window)<0){
		if(message->uid&&errno==ENOENT)errno=EPERM;
		return -1;
	}
	if(!wm_owner_matches(message,window)){errno=EPERM;return -1;}
	return 0;
}
