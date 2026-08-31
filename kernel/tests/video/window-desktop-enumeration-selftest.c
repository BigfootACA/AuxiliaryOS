/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "window-desktop-enumeration-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../video/window/window-private.h"

static unsigned window_desktop_enumeration_failures;

static void window_desktop_enumeration_check(bool valid,const char*message){
	if(valid)return;
	window_desktop_enumeration_failures++;
	log_error("FAIL: %s",message);
}

static int window_desktop_enumeration_selftest(void){
	window_compositor compositor={0};
	window_desktop desktops[3]={0};
	window_desktop*found=NULL;

	window_desktop_enumeration_failures=0;
	spinlock_init(&compositor.lock);
	compositor.registered=true;
	compositor.desktop_count=ARRAY_SIZE(desktops);
	compositor.desktops=&desktops[0];
	for(unsigned index=0;index<ARRAY_SIZE(desktops);index++){
		desktops[index].compositor=&compositor;
		desktops[index].id=7U+index*11U;
		desktops[index].registered=true;
		atomic_set(&desktops[index].references,1);
		if(index+1U<ARRAY_SIZE(desktops))desktops[index].next=&desktops[index+1U];
	}
	for(unsigned index=0;index<ARRAY_SIZE(desktops);index++){
		window_desktop_enumeration_check(
			window_compositor_find_desktop_index(&compositor,index,&found)==0&&
			found==&desktops[index],
			"desktop enumeration returns each registered desktop in order"
		);
		window_desktop_put(found);
		found=NULL;
	}
	window_desktop_enumeration_check(
		window_compositor_find_desktop_index(&compositor,ARRAY_SIZE(desktops),&found)==ENOENT&&!found,
		"desktop enumeration reports the end of the dynamic registry"
	);
	compositor.registered=false;
	window_desktop_enumeration_check(
		window_compositor_find_desktop_index(&compositor,0,&found)==ENODEV&&!found,
		"desktop enumeration rejects an inactive compositor"
	);
	return window_desktop_enumeration_failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	window_desktop_enumeration,"window-desktop-enumeration","window desktop enumeration self test",
	window_desktop_enumeration_selftest,SELFTEST_DEFAULT
);
