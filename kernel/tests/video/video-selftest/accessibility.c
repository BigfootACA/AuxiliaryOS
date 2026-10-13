/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"video-selftest-private.h"
#include"../../../video/window/device-private.h"
#include<stdlib.h>

static void window_accessibility_test_file_init(
	window_file*opened,window_device*windowdev,uint32_t id
){
	memzero(opened,sizeof(*opened));
	opened->device=windowdev;
	opened->window_id=id;
	opened->has_window=true;
	opened->listed=true;
	spinlock_init(&opened->event_lock);
	spinlock_init(&opened->mapping_lock);
	opened->event_wait=wait_queue_initiator("window-accessibility-test");
}

void test_window_accessibility(void){
	window_device windowdev={0};
	window_file*application,*assistive;
	struct window_accessibility_node*node;
	char*owned_text=NULL;
	struct window_event*event;
	static char text[]="Button";
	application=malloc(sizeof(*application));
	assistive=malloc(sizeof(*assistive));
	if(unlikely(!application||!assistive)){
		free(application);
		free(assistive);
		check(false,"accessibility test allocates its window files");
		return;
	}
	mutex_init(&windowdev.lock,"window-accessibility-test-device");
	spinlock_init(&windowdev.files_lock);
	windowdev.accessibility_generation=1;
	window_accessibility_test_file_init(application,&windowdev,801);
	window_accessibility_test_file_init(assistive,&windowdev,WINDOW_UAPI_ID_AUTO);
	application->next=assistive;
	windowdev.files=application;
	windowdev.open_count=2;
	windowdev.accessibility_owner=assistive;
	assistive->accessibility_owner=true;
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
	window_device_accessibility_release_owner(assistive);
	check(
		!windowdev.accessibility_owner&&!assistive->accessibility_owner,
		"accessibility owner release clears the per-output exclusive claim"
	);
	window_device_accessibility_destroy(application,false);
	free(application);
	free(assistive);
}
