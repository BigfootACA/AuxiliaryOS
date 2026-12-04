/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-app-host.h>
#include"window-fake.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

typedef struct app_host_test{
	window_fake*fake;
	bool sent,committed,completed,back_called,tick,consumed;
	unsigned complete_count;
}app_host_test;

static window_fake app_host_fake;

static void build(lv_obj_t*screen,void*opaque){
	(void)opaque;
	lv_label_set_text(lv_label_create(screen),"Gesture apphost");
}

static void present(uint64_t frame,void*opaque){
	app_host_test*test=opaque;
	(void)frame;
	if(test->sent)return;
	test->sent=true;
	window_fake_events(test->fake,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_GESTURE,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
		.window_id=test->fake->info.id,
		.gesture={
			.gesture=9,.revision=test->fake->info.navigation_revision?:1,
			.action=WINDOW_GESTURE_ACTION_BACK_COMMIT,
		},
	},1);
}

static int event(const struct window_event*event,void*opaque){
	app_host_test*test=opaque;
	if(event->type==WINDOW_EVENT_GESTURE&&
		event->gesture.action==WINDOW_GESTURE_ACTION_BACK_COMMIT)
		test->committed=true;
	return AUX_LV_APP_EVENT_NONE;
}

static int tick(void*opaque){
	app_host_test*test=opaque;
	test->tick=true;
	if(test->completed)aux_lv_app_request_quit();
	return 0;
}

static enum aux_lv_app_back_result back(void*opaque){
	app_host_test*test=opaque;
	test->back_called=true;
	return AUX_LV_APP_BACK_HANDLED;
}

static int hook(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
){
	app_host_test*test=fake->hook_opaque;
	bool consumed;
	(void)answer;
	if(strcmp(method,"CompleteBack"))return WINDOW_FAKE_UNHANDLED;
	test->complete_count++;
	test->consumed=window_fake_arg_bool(args,"consumed",&consumed)&&consumed;
	test->completed=true;
	return 0;
}

int main(void){
	app_host_test test={0};
	int r;
	test.fake=&app_host_fake;
	window_fake_init(test.fake,192,128);
	test.fake->hook=hook;
	test.fake->hook_opaque=&test;
	r=aux_lv_app_run(&(struct aux_lv_app_host){
		.title="Gesture apphost",.width=192,.height=128,.fullscreen=true,
		.build=build,.present=present,.event=event,.back=back,.tick=tick,
		.window_ops=&window_fake_ops,.window_ops_opaque=test.fake,.opaque=&test,
	});
	window_fake_fini(test.fake);
	if(r<0||!test.sent||!test.committed||!test.back_called||
		test.complete_count!=1||!test.consumed){
		printf("FAIL: apphost Back fixture (run=%d, sent=%d, commit=%d, back=%d, complete=%u, consumed=%d)\n",
			r,test.sent,test.committed,test.back_called,test.complete_count,test.consumed);
		return 1;
	}
	if(!test.tick){puts("FAIL: apphost runs its tick callback");return 1;}
	puts("gui-app-host selftest: Back gesture completes through the host");
	return 0;
}
