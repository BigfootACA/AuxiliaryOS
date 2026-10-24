/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Ending the system
 *
 * Every unit is stopped, in the order their dependencies say, and once all
 * are down, or SHUTDOWN_TIMEOUT has passed, whatever is left is told to
 * go and then killed, the filesystems are let go and synced, and the
 * kernel powers off, reboots or halts. Nothing new starts meanwhile.
 */
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mount.h>
#include<sys/reboot.h>
#include"esysmgr.h"

// how long units have to stop, then the processes left, and then those killed to be gone
#define SHUTDOWN_TIMEOUT 30000
#define TERM_GRACE 2000
#define KILL_GRACE 3000

static shutdown_kind pending;
static bool finishing;
static mgr_timer deadline;
static int exit_code;

const char*shutdown_kind_name(shutdown_kind kind){
	switch(kind){
		case SHUTDOWN_POWEROFF:return "poweroff";
		case SHUTDOWN_REBOOT:return "reboot";
		case SHUTDOWN_HALT:return "halt";
		case SHUTDOWN_EXIT:return "exit";
		default:return "none";
	}
}

bool shutting_down(void){
	return pending!=SHUTDOWN_NONE;
}

// the mount points, the last mounted first, which is the order to let them go in
static void unmount_all(void){
	char*text=read_text("/proc/self/mounts",NULL),*line,*save=NULL;
	char**points=calloc(1,sizeof(char*));
	size_t n;
	for(line=text?strtok_r(text,"\n",&save):NULL;line&&points;line=strtok_r(NULL,"\n",&save)){
		char*target;
		(void)mount_field(&line);
		if(!*(target=mount_field(&line)))continue;
		// what the kernel itself keeps up stays
		if(!strcmp(target,"/")||!strcmp(target,"/proc")||!strcmp(target,"/sys")||!strcmp(target,"/dev"))continue;
		if(!strcmp(target,"/kifs"))continue;
		points=strv_add(points,target);
	}
	free(text);
	n=strv_len(points);
	while(n--){
		if(umount2(points[n],0)<0)mgr_log(LOG_WARN,"cannot unmount %s: %s",points[n],strerror(errno));
	}
	strv_free(points);
	// what stays mounted is left clean, where the kernel can do that
	if(mount(NULL,"/",NULL,MS_REMOUNT|MS_RDONLY,NULL)<0&&errno!=EOPNOTSUPP&&errno!=EINVAL)
		mgr_log(LOG_WARN,"cannot make / read-only: %s",strerror(errno));
}

/*
 * Until every other process is gone, reaped as they go, or ms passed: the
 * time left read once each round, as one read twice may have run out in
 * between, and a wait for less than nothing is a wait for good.
 */
static bool wait_all_gone(uint64_t ms){
	for(uint64_t until=now_ms()+ms;;){
		uint64_t now=now_ms();
		if(kill(-1,0)<0&&errno==ESRCH)return true;
		if(now>=until)return false;
		loop_run_once((int)(until-now));
	}
}

static void finish(void){
	int cmd;
	if(finishing)return;
	finishing=true;
	timer_cancel(&deadline);
	mgr_log(LOG_NOTICE,"ending what is left, then %s",shutdown_kind_name(pending));
	(void)kill(-1,SIGTERM);
	(void)kill(-1,SIGCONT);
	// they have a moment to end well
	if(!wait_all_gone(TERM_GRACE)){
		(void)kill(-1,SIGKILL);
		// killed is not gone yet: what they still have open keeps filesystems busy
		if(!wait_all_gone(KILL_GRACE))mgr_log(LOG_WARN,"processes are left after being killed");
	}
	sync();
	unmount_all();
	sync();
	// process 1 ending ends a test boot: the kernel says how, and powers off
	if(pending==SHUTDOWN_EXIT)exit(exit_code);
	switch(pending){
		case SHUTDOWN_REBOOT:cmd=RB_AUTOBOOT;break;
		case SHUTDOWN_HALT:cmd=RB_HALT_SYSTEM;break;
		default:cmd=RB_POWER_OFF;break;
	}
	for(;;){
		(void)reboot(cmd);
		mgr_log(LOG_ERR,"%s failed: %s",shutdown_kind_name(pending),strerror(errno));
		loop_run_once(1000);
	}
}

static void deadline_fire(mgr_timer*t){
	(void)t;
	mgr_log(LOG_WARN,"units did not stop in time");
	finish();
}

void shutdown_begin(shutdown_kind kind){
	if(pending!=SHUTDOWN_NONE||kind==SHUTDOWN_NONE)return;
	pending=kind;
	mgr_log(LOG_NOTICE,"system %s",shutdown_kind_name(kind));
	deadline.fn=deadline_fire;
	timer_arm_in(&deadline,SHUTDOWN_TIMEOUT);
	// the action that asked for it is what stays
	unit_stop_all();
}

void shutdown_exit(int code){
	if(pending!=SHUTDOWN_NONE)return;
	exit_code=code;
	shutdown_begin(SHUTDOWN_EXIT);
}

static void finish_fire(mgr_timer*t){
	(void)t;
	finish();
}

void shutdown_dispatch(void){
	static mgr_timer soon={.fn=finish_fire};
	if(pending==SHUTDOWN_NONE||finishing)return;
	for(list*l=units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if(u->type!=UNIT_ACTION&&u->status!=STAT_STOPPED)return;
	}
	/*
	 * From the top of the loop, never from inside whatever stopped the
	 * last unit: that may be the bus call asking for the shutdown, all its
	 * units stopping at once, whose caller would else hear nothing back,
	 * as finish never returns.
	 */
	if(!soon.armed)timer_arm_in(&soon,0);
}
