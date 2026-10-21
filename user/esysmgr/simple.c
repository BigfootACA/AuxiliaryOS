/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The units with nothing of their own to run
 *
 * A group is started as soon as what it requires is, and gathers others
 * through its dependencies, as a systemd target does. An action is a
 * group that ends the system once it is started:
 *
 *   action:
 *     action: poweroff | reboot | halt
 */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ipcbus-value.h>
#include"esysmgr.h"

static int group_start(unit*u){
	unit_set_active(u,STAT_STARTED);
	return 0;
}

static void group_stop(unit*u){
	unit_set_stopped(u,RES_SUCCESS,NULL);
}

const unit_ops group_ops={
	.start=group_start,
	.stop=group_stop,
};

#define ACTION(u) ((shutdown_kind)(uintptr_t)(u)->data)

static int action_parse(unit*u,const cfg*c,char*error,size_t len){
	const char*what=cfg_str(cfg_get(c,"action"));
	shutdown_kind kind;
	if(!c||c->kind!=CFG_MAP||!what){
		snprintf(error,len,"%s: an action needs action: in an action: map",u->name);
		return EINVAL;
	}
	for(size_t i=0;i<c->count;i++)if(strcmp(c->keys[i],"action")&&strcmp(c->keys[i],"data")){
		snprintf(error,len,"%s: an action has no %s",u->name,c->keys[i]);
		return EINVAL;
	}
	if(!strcmp(what,"poweroff")||!strcmp(what,"power-off"))kind=SHUTDOWN_POWEROFF;
	else if(!strcmp(what,"reboot"))kind=SHUTDOWN_REBOOT;
	else if(!strcmp(what,"halt"))kind=SHUTDOWN_HALT;
	else{
		snprintf(error,len,"%s: action %s is none of poweroff, reboot or halt",u->name,what);
		return EINVAL;
	}
	u->data=(void*)(uintptr_t)kind;
	return 0;
}

static int action_start(unit*u){
	unit_set_active(u,STAT_STARTED);
	shutdown_begin(ACTION(u));
	return 0;
}

static void action_describe(unit*u,void*writer){
	ipcbus_write_key(writer,"action");
	ipcbus_write_string(writer,shutdown_kind_name(ACTION(u)));
}

static void action_free(unit*u){
	u->data=NULL;
}

const unit_ops action_ops={
	.parse=action_parse,
	.start=action_start,
	.stop=group_stop,
	.describe=action_describe,
	.free=action_free,
};
