/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"video-selftest-private.h"
#include"../../../video/window/device-private.h"
#include"../../../video/window/window-private.h"
#include"../../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/ns/capable.h>
#include<stdlib.h>

static void window_accessibility_test_client_init(
	window_client*client,window_device*windowdev,uint32_t id,
	int32_t pid,uid_t uid,uint8_t role
){
	window_client_init(client,windowdev);
	client->window_id=id;
	client->owner_pid=pid;
	client->owner_uid=uid;
	client->owner_role=role;
	client->has_window=true;
	client->listed=true;
}

static int window_accessibility_action_call(
	window_client*client,uint32_t id,uint64_t window_generation,
	uint64_t generation,uint64_t node,uint32_t action,uint64_t caps
){
	ipcbus_kcall call={.who={
		.uid=client->owner_uid,.ruid=client->owner_uid,
		.role=client->owner_role,.caps=caps,
	}};
	window_request request={.call=&call,.device=client->device,.client=client};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"id");ipcbus_write_int(&args,id);
	ipcbus_write_key(&args,"windowGeneration");
	ipcbus_write_int(&args,(int64_t)window_generation);
	ipcbus_write_key(&args,"generation");ipcbus_write_int(&args,(int64_t)generation);
	ipcbus_write_key(&args,"node");ipcbus_write_int(&args,(int64_t)node);
	ipcbus_write_key(&args,"action");ipcbus_write_int(&args,action);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){request.args=ipcbus_view_root(data,length,NULL);r=window_method_accessibility_action(&request);}
	ipcbus_writer_fini(&args);
	return r;
}

static int window_accessibility_read_call(
	window_client*client,uint32_t id,uint64_t window_generation,uint64_t generation
){
	ipcbus_kcall call={.who={
		.uid=client->owner_uid,.ruid=client->owner_uid,
		.role=client->owner_role,.caps=NS_CAP_FULL,
	}};
	window_request request={.call=&call,.device=client->device,.client=client};
	ipcbus_writer args;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&args,NULL,0);
	ipcbus_write_map_begin(&args);
	ipcbus_write_key(&args,"id");ipcbus_write_int(&args,id);
	ipcbus_write_key(&args,"windowGeneration");
	ipcbus_write_int(&args,(int64_t)window_generation);
	ipcbus_write_key(&args,"generation");ipcbus_write_int(&args,(int64_t)generation);
	ipcbus_write_map_end(&args);
	r=ipcbus_writer_finish(&args,&data,&length);
	if(!r){request.args=ipcbus_view_root(data,length,NULL);r=window_method_accessibility_read(&request);}
	ipcbus_writer_fini(&args);
	return r;
}

static int window_accessibility_claim_call(window_client*client){
	ipcbus_kcall call={.who={
		.uid=client->owner_uid,.ruid=client->owner_uid,
		.role=client->owner_role,.caps=NS_CAP_FULL,
	}};
	window_request request={.call=&call,.device=client->device,.client=client};
	return window_method_accessibility_claim(&request);
}

static int window_accessibility_claim_call_caps(window_client*client,uint64_t caps){
	ipcbus_kcall call={.who={
		.uid=client->owner_uid,.ruid=client->owner_uid,
		.role=client->owner_role,.caps=caps,
	}};
	window_request request={.call=&call,.device=client->device,.client=client};
	return window_method_accessibility_claim(&request);
}

/* Publishes an empty tree, which tells the owner of a change. */
static int window_accessibility_set_call(window_client*client){
	window_request request={.device=client->device,.client=client};
	return window_method_accessibility_set(&request);
}

static void window_accessibility_test_lock(
	window_device*windowdev,window_client*application,window_client*assistive
){
	window_client*lock=malloc(sizeof(*lock));
	window*win=malloc(sizeof(*win));
	uint64_t generation;
	unsigned events;
	if(unlikely(!lock||!win)){
		free(lock),free(win);
		check(false,"accessibility lock fixture allocates its lock screen");
		return;
	}
	memzero(win,sizeof(*win));
	win->visible=true;
	window_accessibility_test_client_init(lock,windowdev,804,804,0,AUX_ROLE_SERVICE);
	lock->win=win;
	lock->accessibility_snapshot_generation=5;
	lock->role=WINDOW_ROLE_SHELL;
	strlcpy(lock->title,"Lock Screen",sizeof(lock->title));
	lock->birth=904,application->birth=901;
	lock->next=windowdev->clients;
	windowdev->clients=lock;
	generation=windowdev->accessibility_generation;
	check(window_accessibility_read_call(
		assistive,application->window_id,generation,
		application->accessibility_snapshot_generation
	)==ENOSPC,"a window named like the lock screen locks nothing by being shown");
	win->visible=false;
	window_client_set_locked(lock,true);
	check(window_accessibility_read_call(
		assistive,lock->window_id,generation,5
	)==EAGAIN,"a lock leaves no window the place it had");
	check(window_accessibility_read_call(
		assistive,application->window_id,windowdev->accessibility_generation,
		application->accessibility_snapshot_generation
	)==ENOENT,"no tree behind the lock can be read, before the lock screen shows too");
	lock->has_window=false;
	check(window_accessibility_read_call(
		assistive,application->window_id,windowdev->accessibility_generation,
		application->accessibility_snapshot_generation
	)==ENOENT,"nor once the lock screen's window is gone");
	lock->has_window=true;
	assistive->owner_uid=0,assistive->owner_role=AUX_ROLE_ADMIN;
	check(window_accessibility_read_call(
		assistive,application->window_id,windowdev->accessibility_generation,
		application->accessibility_snapshot_generation
	)==ENOENT,"nor can a root admin that holds the claim read it");
	assistive->owner_uid=1002,assistive->owner_role=AUX_ROLE_ACCESSIBILITY;
	check(window_accessibility_action_call(
		assistive,application->window_id,windowdev->accessibility_generation,
		application->accessibility_snapshot_generation,
		7,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,NS_CAP_FULL
	)==ENOENT,"nothing behind the lock screen takes an accessibility action");
	check(window_accessibility_read_call(
		assistive,lock->window_id,windowdev->accessibility_generation,5
	)==0,"the lock screen's own tree stays readable");
	events=assistive->event_count;
	assistive->win=win;
	check(window_accessibility_set_call(assistive)==0&&assistive->event_count==events,
		"a tree changed behind the lock screen is not announced");
	assistive->win=NULL;
	check(window_accessibility_set_call(lock)==0&&assistive->event_count==events+1U,
		"the lock screen's own tree is announced");
	window_client_set_locked(lock,false);
	check(window_accessibility_read_call(
		assistive,application->window_id,windowdev->accessibility_generation,
		application->accessibility_snapshot_generation
	)==ENOSPC,"unlocking gives the other trees back");
	assistive->event_tail=0,assistive->event_count=0;
	windowdev->clients=lock->next;
	window_device_accessibility_destroy(lock,false);
	free(lock);
	free(win);
}

void test_window_accessibility(void){
	window_device windowdev={0};
	window_client*application,*assistive;
	struct window_accessibility_node*node;
	char*owned_text=NULL;
	struct window_event*event;
	window_client*replacement=NULL;
	struct window_accessibility_node*replacement_node=NULL;
	char*replacement_text=NULL;
	uint64_t old_window_generation;
	static char text[]="Button";
	application=malloc(sizeof(*application));
	assistive=malloc(sizeof(*assistive));
	if(unlikely(!application||!assistive)){
		free(application);
		free(assistive);
		check(false,"accessibility test allocates its window clients");
		return;
	}
	mutex_init(&windowdev.lock,"window-accessibility-test-device");
	spinlock_init(&windowdev.clients_lock);
	window_device_clipboard_init(&windowdev);
	windowdev.accessibility_generation=1;
	window_accessibility_test_client_init(application,&windowdev,801,801,1001,AUX_ROLE_NONE);
	window_accessibility_test_client_init(assistive,&windowdev,WINDOW_UAPI_ID_AUTO,802,1002,AUX_ROLE_NONE);
	application->next=assistive;
	windowdev.clients=application;
	windowdev.client_count=2;
	application->has_window=true;
	check(window_accessibility_claim_call(application)==EPERM,
		"an ordinary app with its own window cannot claim the accessibility owner slot");
	assistive->has_window=false;
	assistive->owner_role=AUX_ROLE_NONE;
	check(window_accessibility_claim_call(assistive)==EPERM,
		"a service without a kernel-stamped accessibility role cannot claim after exec");
	assistive->has_window=true;
	assistive->owner_role=AUX_ROLE_SERVICE;
	check(window_accessibility_claim_call(assistive)==EPERM,
		"an unrelated service cannot claim the accessibility owner slot");
	assistive->owner_uid=0;
	assistive->owner_role=AUX_ROLE_NONE;
	check(window_accessibility_claim_call(assistive)==EPERM,
		"root without a role, as a service's exec or uid change leaves it, cannot claim the owner slot");
	assistive->owner_role=AUX_ROLE_SERVICE;
	check(window_accessibility_claim_call(assistive)==EPERM,
		"a root service cannot claim the owner slot either");
	assistive->owner_role=AUX_ROLE_ADMIN;
	assistive->owner_uid=1002;
	check(window_accessibility_claim_call(assistive)==EPERM,
		"admin without a root user id cannot claim the owner slot");
	assistive->owner_uid=0;
	check(window_accessibility_claim_call_caps(assistive,0)==EPERM,
		"a root admin without CAP_SYS_ADMIN cannot claim the accessibility owner slot");
	check(window_accessibility_claim_call(assistive)==0,
		"a root admin may claim the accessibility owner slot");
	check(window_accessibility_action_call(
		assistive,application->window_id,windowdev.accessibility_generation,
		1,7,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0
	)==EPERM&&windowdev.accessibility_owner==NULL&&!assistive->accessibility_owner,
		"a lost CAP_SYS_ADMIN revokes an existing accessibility lease at operation entry");
	window_device_accessibility_release_owner(assistive);
	assistive->owner_uid=1002;
	assistive->owner_role=AUX_ROLE_ACCESSIBILITY;
	assistive->has_window=false;
	check(window_accessibility_claim_call(assistive)==0,
		"a kernel-stamped accessibility role claims without a window after exec");
	assistive->has_window=true;
	check(window_accessibility_claim_call(assistive)==0&&
		windowdev.accessibility_owner==assistive,
		"the dedicated accessibility role can claim without creating a window");
	if((node=malloc(sizeof(*node)))){
		*node=(struct window_accessibility_node){
			.id=7,
			.role=WINDOW_ACCESSIBILITY_ROLE_BUTTON,
			.actions=WINDOW_ACCESSIBILITY_ACTION_BIT(WINDOW_ACCESSIBILITY_ACTION_ACTIVATE),
			.name_offset=0,
			.name_length=sizeof(text)-1,
		};
	}
	if(node&&(owned_text=malloc(sizeof(text))))memcpy(owned_text,text,sizeof(text));
	application->accessibility_nodes=node&&owned_text?node:NULL;
	if(!application->accessibility_nodes)free(node);
	application->accessibility_text=application->accessibility_nodes?owned_text:NULL;
	application->accessibility_node_count=application->accessibility_nodes?1:0;
	application->accessibility_text_length=application->accessibility_nodes?sizeof(text)-1:0;
	application->accessibility_snapshot_generation=9;
	assistive->owner_role=AUX_ROLE_NONE;
	check(window_accessibility_action_call(
		assistive,application->window_id,windowdev.accessibility_generation,
		application->accessibility_snapshot_generation,
		7,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,NS_CAP_FULL
	)==EPERM,"an app owner cannot action another app's accessibility node");
	check(window_accessibility_read_call(
		assistive,application->window_id,windowdev.accessibility_generation,
		application->accessibility_snapshot_generation
	)==EPERM,"an app owner cannot read another app's accessibility snapshot");
	assistive->owner_role=AUX_ROLE_ACCESSIBILITY;
	check(window_accessibility_action_call(
		assistive,application->window_id,windowdev.accessibility_generation,
		application->accessibility_snapshot_generation,
		7,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,NS_CAP_FULL
	)==EPERM,"restoring the role cannot revive a revoked accessibility lease");
	check(window_accessibility_claim_call(assistive)==0,
		"the accessibility role can reclaim after fresh credentials");
	check(window_accessibility_action_call(
		assistive,application->window_id,windowdev.accessibility_generation,
		application->accessibility_snapshot_generation,
		7,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,NS_CAP_FULL
	)==0,"an accessibility service may action another app's node");
	window_accessibility_test_lock(&windowdev,application,assistive);
	old_window_generation=windowdev.accessibility_generation;
	application->has_window=false,application->closing=true;
	window_device_accessibility_destroy(application,true);
	check(
		!application->accessibility_nodes&&!application->accessibility_text&&
		!application->accessibility_node_count&&!application->accessibility_text_length&&
		!application->accessibility_snapshot_generation&&assistive->event_count==1,
		"accessibility snapshot destruction releases owned storage and notifies its observer"
	);
	event=assistive->event_count?&assistive->events[assistive->event_tail]:NULL;
	check(
		event&&event->type==WINDOW_EVENT_ACCESSIBILITY_CHANGED&&
		event->accessibility.change==WINDOW_ACCESSIBILITY_CHANGE_REMOVED&&
		event->window_id==801&&event->accessibility.snapshot_generation==9&&
		event->accessibility.node_count==0,
		"accessibility removal event carries the old snapshot generation and empty metadata"
	);
	if((replacement=malloc(sizeof(*replacement))))
		window_accessibility_test_client_init(
			replacement,&windowdev,801,803,1003,AUX_ROLE_NONE
		);
	if((replacement_node=malloc(sizeof(*replacement_node))))
		*replacement_node=(struct window_accessibility_node){
			.id=7,
			.role=WINDOW_ACCESSIBILITY_ROLE_BUTTON,
			.actions=WINDOW_ACCESSIBILITY_ACTION_BIT(WINDOW_ACCESSIBILITY_ACTION_ACTIVATE),
			.name_offset=0,
			.name_length=sizeof(text)-1,
		};
	if((replacement_text=malloc(sizeof(text))))memcpy(replacement_text,text,sizeof(text));
	check(replacement&&replacement_node&&replacement_text,
		"accessibility reuse fixture allocates a replacement window");
	if(replacement&&replacement_node&&replacement_text){
		replacement->next=assistive;
		windowdev.clients=replacement,windowdev.client_count=2;
		replacement->accessibility_nodes=replacement_node;
		replacement->accessibility_text=replacement_text;
		replacement->accessibility_node_count=1;
		replacement->accessibility_text_length=sizeof(text)-1;
		replacement->accessibility_snapshot_generation=9;
		check(window_accessibility_action_call(
			assistive,801,old_window_generation,9,7,
			WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,NS_CAP_FULL
		)==EAGAIN,
			"a stale action is rejected after an explicit window id is reused");
		check(window_accessibility_read_call(assistive,801,old_window_generation,9)==EAGAIN,
			"a stale snapshot read is rejected after an explicit window id is reused");
		check(window_accessibility_action_call(
			assistive,801,windowdev.accessibility_generation,9,7,
			WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,NS_CAP_FULL
		)==0,
			"a current action reaches the replacement window only with its generation");
		window_device_accessibility_destroy(replacement,false);
		windowdev.clients=assistive,windowdev.client_count=1;
		free(replacement);
	}else{
		free(replacement_node),free(replacement_text),free(replacement);
	}
	window_device_accessibility_release_owner(assistive);
	check(
		!windowdev.accessibility_owner&&!assistive->accessibility_owner,
		"accessibility owner release clears the per-output exclusive claim"
	);
	window_device_accessibility_destroy(application,false);
	free(application);
	free(assistive);
}
