/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"video-selftest-private.h"
#include"../../../video/window/device-private.h"
#include<stdlib.h>

static void window_clipboard_test_file_init(
	window_file*opened,window_device*windowdev,uint32_t id,int32_t pid
){
	memzero(opened,sizeof(*opened));
	opened->device=windowdev;
	opened->window_id=id;
	opened->owner_pid=pid;
	opened->has_window=true;
	opened->listed=true;
	spinlock_init(&opened->event_lock);
	spinlock_init(&opened->mapping_lock);
	opened->event_wait=wait_queue_initiator("window-clipboard-test");
}

static struct window_event*window_clipboard_test_newest(window_file*opened){
	unsigned index=(opened->event_tail+opened->event_count-1U)%WINDOW_EVENT_QUEUE_SIZE;
	return &opened->events[index];
}

void test_window_clipboard(void){
	static const char first[]="alpha \xe2\x82\xac";
	static const char replacement[]="replacement";
	static const uint8_t invalid[]={0xe0,0x80,0x80};
	window_device windowdev={0};
	window_file*owner,*observer;
	struct window_ioctl_clipboard_status status;
	struct window_ioctl_clipboard_read read;
	struct window_event*event;
	char exact[sizeof(first)]={0};
	char truncated[4]={0};
	char unchanged[3]={'x','y','z'};
	uint64_t generation;
	unsigned observer_events;
	owner=malloc(sizeof(*owner));
	observer=malloc(sizeof(*observer));
	if(unlikely(!owner||!observer)){
		free(owner);
		free(observer);
		check(false,"clipboard test allocates its window files");
		return;
	}
	mutex_init(&windowdev.lock,"window-clipboard-test-device");
	spinlock_init(&windowdev.files_lock);
	window_device_clipboard_init(&windowdev);
	window_clipboard_test_file_init(owner,&windowdev,701,41);
	window_clipboard_test_file_init(observer,&windowdev,702,42);
	owner->next=observer;
	windowdev.files=owner;
	windowdev.open_count=2;
	check(
		window_device_clipboard_set_text(owner,first,sizeof(first)-1)==0&&
		window_device_clipboard_query(observer,&status)==0&&
		status.version==WINDOW_ABI_VERSION&&status.flags==WINDOW_CLIPBOARD_STATUS_OWNED&&
		status.selection==WINDOW_SELECTION_CLIPBOARD&&status.format==WINDOW_CLIPBOARD_FORMAT_UTF8&&
		status.generation==2&&status.length==sizeof(first)-1&&
		status.owner_window_id==701&&status.owner_pid==41,
		"clipboard set publishes bounded UTF-8 ownership and generation metadata"
	);
	event=window_clipboard_test_newest(owner);
	check(
		owner->event_count==1&&event->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&
		(event->flags&(WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET))==
			(WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET)&&event->window_id==701&&
		event->clipboard.generation==2&&event->clipboard.length==sizeof(first)-1&&
		event->clipboard.owner_window_id==701&&event->clipboard.owner_pid==41,
		"clipboard owner receives a directed changed event with immutable metadata"
	);
	event=window_clipboard_test_newest(observer);
	check(
		observer->event_count==1&&event->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&
		(event->flags&WINDOW_EVENT_GLOBAL)&&!(event->flags&WINDOW_EVENT_HAS_TARGET)&&
		event->window_id==WINDOW_UAPI_ID_AUTO&&event->clipboard.owner_window_id==701&&
		!owner->event_users&&!observer->event_users,
		"other clients receive a global change event and release their lifetime references"
	);
	check(
		window_device_clipboard_read_text(observer,0,NULL,0,false,&read)==0&&
		read.generation==status.generation&&read.length==sizeof(first)-1&&!read.copied,
		"zero-capacity clipboard read probes the current generation and exact byte length"
	);
	check(
		window_device_clipboard_read_text(
			observer,status.generation,unchanged,sizeof(unchanged),false,&read
		)==ENOSPC&&!read.copied&&!memcmp(unchanged,"xyz",sizeof(unchanged)),
		"short clipboard reads fail atomically without the explicit truncation flag"
	);
	check(
		window_device_clipboard_read_text(
			observer,status.generation,truncated,sizeof(truncated),true,&read
		)==0&&read.copied==sizeof(truncated)&&read.length==sizeof(first)-1&&
		!memcmp(truncated,first,sizeof(truncated)),
		"explicit clipboard truncation copies a bounded UTF-8 byte prefix and retains total length"
	);
	check(
		window_device_clipboard_read_text(
			observer,status.generation,exact,sizeof(first)-1,false,&read
		)==0&&read.copied==sizeof(first)-1&&!memcmp(exact,first,sizeof(first)-1),
		"clipboard read returns the exact immutable selection snapshot"
	);
	generation=status.generation;
	check(
		window_device_clipboard_set_text(observer,invalid,sizeof(invalid))==EILSEQ&&
		window_device_clipboard_query(owner,&status)==0&&status.generation==generation,
		"invalid UTF-8 is rejected without changing clipboard ownership or generation"
	);
	owner->event_tail=owner->event_count=0;
	observer->event_tail=observer->event_count=0;
	check(
		window_device_clipboard_set_text(observer,replacement,sizeof(replacement)-1)==0&&
		window_device_clipboard_query(owner,&status)==0&&status.generation==generation+1&&
		status.owner_window_id==702&&status.owner_pid==42&&
		window_device_clipboard_read_text(
			owner,generation,exact,sizeof(exact),false,&read
		)==EAGAIN&&read.generation==status.generation,
		"clipboard replacement transfers ownership and rejects stale-generation reads"
	);
	owner->event_tail=0,owner->event_count=WINDOW_EVENT_QUEUE_SIZE;
	owner->event_overflow=false;
	generation=status.generation;
	check(
		window_device_clipboard_set_text(observer,first,sizeof(first)-1)==0&&
		owner->event_count==WINDOW_EVENT_QUEUE_SIZE&&owner->event_tail==1&&
		window_clipboard_test_newest(owner)->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&
		(window_clipboard_test_newest(owner)->flags&WINDOW_EVENT_OVERFLOW)&&
		window_clipboard_test_newest(owner)->clipboard.generation==generation+1&&
		!owner->event_users&&!observer->event_users,
		"clipboard notification uses normal queue overflow recovery without retaining file references"
	);
	owner->next=NULL;
	windowdev.files=owner;
	observer->closing=true;
	observer_events=observer->event_count;
	window_device_clipboard_release_owner(observer);
	check(
		window_device_clipboard_query(owner,&status)==0&&
		status.generation==generation+2&&!status.flags&&
		status.format==WINDOW_CLIPBOARD_FORMAT_NONE&&!status.length&&
		status.owner_window_id==WINDOW_UAPI_ID_AUTO&&!status.owner_pid,
		"closing the clipboard owner clears selection data and advances generation"
	);
	event=window_clipboard_test_newest(owner);
	check(
		event->type==WINDOW_EVENT_CLIPBOARD_CHANGED&&event->flags&WINDOW_EVENT_GLOBAL&&
		!(event->flags&WINDOW_EVENT_HAS_TARGET)&&event->clipboard.generation==generation+2&&
		event->clipboard.format==WINDOW_CLIPBOARD_FORMAT_NONE&&
		observer->event_count==observer_events&&!owner->event_users&&!observer->event_users,
		"owner-close clear notifies surviving clients without queueing into the closing owner"
	);
	check(
		window_device_clipboard_read_text(owner,0,NULL,0,false,&read)==ENODATA&&
		read.generation==status.generation&&read.format==WINDOW_CLIPBOARD_FORMAT_NONE,
		"empty clipboard reads report ENODATA with current generation metadata"
	);
	window_device_clipboard_destroy(&windowdev);
	window_device_clipboard_init(&windowdev);
	owner->closing=owner->closed=false;
	owner->has_window=false;
	owner->window_id=WINDOW_UAPI_ID_AUTO;
	owner->event_tail=owner->event_count=0;
	observer->closing=observer->closed=false;
	observer->event_tail=observer->event_count=0;
	owner->next=observer;
	windowdev.files=owner;
	windowdev.open_count=2;
	check(
		window_device_clipboard_set_text(owner,first,sizeof(first)-1)==0&&
		window_device_clipboard_query(observer,&status)==0&&status.flags==WINDOW_CLIPBOARD_STATUS_OWNED&&
		status.owner_window_id==WINDOW_UAPI_ID_AUTO&&status.owner_pid==41&&
		owner->event_count==1&&window_clipboard_test_newest(owner)->flags==WINDOW_EVENT_GLOBAL&&
		window_clipboard_test_newest(owner)->window_id==WINDOW_UAPI_ID_AUTO&&
		observer->event_count==1&&window_clipboard_test_newest(observer)->flags==WINDOW_EVENT_GLOBAL,
		"a headless clipboard owner receives the global event without advertising an AUTO target"
	);
	window_device_clipboard_destroy(&windowdev);
	free(owner);
	free(observer);
}
