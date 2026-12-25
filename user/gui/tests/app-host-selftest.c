/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/css.h>
#include<gui/lvgl-app-host.h>
#include<gui/wm-client.h>
#include"window-fake.h"
#include<dlfcn.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

typedef struct app_host_test{
	window_fake*fake;
	bool sent,committed,completed,back_called,tick,consumed;
	bool pause_test,paused;
	unsigned complete_count;
	lv_obj_t*label;
	bool close_test;
	unsigned close_asked,kept;
	bool styled,style_kept;
}app_host_test;

static window_fake app_host_fake;
static unsigned show_calls,visible_refused;

/* Stand in for libgui's own: a manager that cannot show the window. */
int gui_wm_client_show(const char*path,uint32_t window_id){
	(void)path,(void)window_id;
	show_calls++;
	errno=ENOSPC;
	return -1;
}

/* The kernel refuses an App that shows itself under a manager. */
int gui_window_client_set_visible(gui_window_client*client,bool visible,uint64_t cookie){
	static int(*real)(gui_window_client*,bool,uint64_t);
	if(visible&&show_calls){
		visible_refused++;
		errno=EBUSY;
		return -1;
	}
	if(!real){
		void*library=dlopen("libgui.so",RTLD_NOW|RTLD_LOCAL);
		if(library)real=(int(*)(gui_window_client*,bool,uint64_t))
			dlsym(library,"gui_window_client_set_visible");
		if(!real){
			errno=ENOSYS;
			return -1;
		}
	}
	return real(client,visible,cookie);
}

static bool label_styled(const app_host_test*test){
	lv_color_t color=lv_obj_get_style_text_color(test->label,LV_PART_MAIN);
	return color.red==0x12&&color.green==0x34&&color.blue==0x56;
}

static void build(lv_obj_t*screen,void*opaque){
	static const char css[]="#title{color:#123456;}";
	app_host_test*test=opaque;
	aux_css_sheet*sheet=aux_css_parse(css,sizeof(css)-1,"<apphost.css>",NULL);
	test->label=lv_label_create(screen);
	lv_label_set_text(test->label,"Gesture apphost");
	/* As an application of XML and CSS builds its screen. */
	test->styled=sheet&&aux_css_set_name(test->label,"title")==0&&
		aux_css_apply(sheet,test->label)==0&&label_styled(test);
	aux_css_free(sheet);
}

static void send_close_request(window_fake*fake){
	window_fake_events(fake,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CLOSE_REQUEST,
		.flags=WINDOW_EVENT_HAS_TARGET,
		.window_id=fake->info.id,
	},1);
}

static void present(uint64_t frame,void*opaque){
	app_host_test*test=opaque;
	(void)frame;
	if(test->sent){
		if(test->pause_test&&test->fake->listener&&
			test->fake->listener->activity==WINDOW_ACTIVITY_PAUSED&&!test->tick)
			aux_lv_app_request_quit();
		return;
	}
	test->sent=true;
	test->style_kept=label_styled(test);
	if(test->close_test){send_close_request(test->fake);return;}
	if(test->pause_test){
		test->fake->listener->activity=WINDOW_ACTIVITY_RESUMED;
		return;
	}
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
	if(!test->pause_test)return AUX_LV_APP_EVENT_NONE;
	/* Only what an app changed is drawn again, so a redraw needs a change. */
	lv_label_set_text(test->label,"Back");
	return AUX_LV_APP_EVENT_REDRAW;
}

static int tick(void*opaque){
	app_host_test*test=opaque;
	test->tick=true;
	if(test->completed||test->pause_test)aux_lv_app_request_quit();
	return 0;
}

static enum aux_lv_app_back_result back(void*opaque){
	app_host_test*test=opaque;
	test->back_called=true;
	return AUX_LV_APP_BACK_HANDLED;
}

/* Keeps the window once, as an app with unsaved work does. */
static bool close_request(void*opaque){
	app_host_test*test=opaque;
	return ++test->close_asked>1;
}

static int pause_during_wait(window_fake*fake,int timeout_ms){
	app_host_test*test=fake->hook_opaque;
	if(timeout_ms<=0)return 0;
	fake->wait_hook=NULL;
	if(fake->listener){
		fake->listener->activity=WINDOW_ACTIVITY_PAUSED;
		test->paused=true;
	}
	window_fake_events(fake,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_GESTURE,
		.flags=WINDOW_EVENT_GLOBAL|WINDOW_EVENT_HAS_TARGET,
		.window_id=fake->info.id,
		.gesture={
			.gesture=9,.revision=fake->info.navigation_revision?:1,
			.action=WINDOW_GESTURE_ACTION_BACK_COMMIT,
		},
	},1);
	return test->fake->listener?1:0;
}

static int hook(
	window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer
){
	app_host_test*test=fake->hook_opaque;
	bool consumed;
	(void)answer;
	if(!strcmp(method,"KeepOpen")){
		test->kept++;
		send_close_request(fake);
		return 0;
	}
	if(strcmp(method,"CompleteBack"))return WINDOW_FAKE_UNHANDLED;
	test->complete_count++;
	test->consumed=window_fake_arg_bool(args,"consumed",&consumed)&&consumed;
	test->completed=true;
	return 0;
}

static int run_host(app_host_test*test){
	return aux_lv_app_run(&(struct aux_lv_app_host){
		.title="Gesture apphost",.width=192,.height=128,.fullscreen=true,
		.build=build,.present=present,.event=event,.back=back,.tick=tick,
		.close_request=test->close_test?close_request:NULL,
		.window_ops=&window_fake_ops,.window_ops_opaque=test->fake,.opaque=test,
	});
}

int main(void){
	app_host_test test={0};
	int r;
	test.fake=&app_host_fake;
	window_fake_init(test.fake,192,128);
	test.fake->hook=hook;
	test.fake->hook_opaque=&test;
	r=run_host(&test);
	window_fake_fini(test.fake);
	if(r<0||!test.sent||!test.committed||!test.back_called||
		test.complete_count!=1||!test.consumed){
		printf("FAIL: apphost Back fixture (run=%d, sent=%d, commit=%d, back=%d, complete=%u, consumed=%d)\n",
			r,test.sent,test.committed,test.back_called,test.complete_count,test.consumed);
		return 1;
	}
	if(!test.tick){puts("FAIL: apphost runs its tick callback");return 1;}
	if(!test.styled||!test.style_kept){
		printf("FAIL: the theme leaves an application's own CSS (built=%d, shown=%d)\n",
			test.styled,test.style_kept);
		return 1;
	}
	test=(app_host_test){.fake=&app_host_fake,.pause_test=true};
	window_fake_init(test.fake,192,128);
	test.fake->hook=hook;
	test.fake->hook_opaque=&test;
	test.fake->wait_hook=pause_during_wait;
	r=run_host(&test);
	window_fake_fini(test.fake);
	if(r<0||!test.sent||!test.paused||!test.committed||!test.back_called||
		test.complete_count!=1||!test.consumed||test.tick){
		printf("FAIL: paused apphost tick policy (run=%d, sent=%d, paused=%d, commit=%d, back=%d, complete=%u, consumed=%d, tick=%d)\n",
			r,test.sent,test.paused,test.committed,test.back_called,test.complete_count,
			test.consumed,test.tick);
		return 1;
	}
	test=(app_host_test){.fake=&app_host_fake,.close_test=true};
	window_fake_init(test.fake,192,128);
	test.fake->hook=hook;
	test.fake->hook_opaque=&test;
	r=run_host(&test);
	window_fake_fini(test.fake);
	if(r!=0||test.close_asked!=2||test.kept!=1){
		printf("FAIL: apphost close request (run=%d, asked=%u, kept=%u)\n",r,test.close_asked,test.kept);
		return 1;
	}
	puts("gui-app-host selftest: Back gesture completes through the host");
	/* On a window of the kernel's, as only those are shown by a manager. */
	errno=0;
	r=aux_lv_app_run(&(struct aux_lv_app_host){
		.title="Refused apphost",.width=192,.height=128,.once=true,.build=build,.opaque=&test,
	});
	if(r>=0||errno!=ENOSPC||show_calls!=1||visible_refused!=1){
		printf("FAIL: a refused Show (run=%d, errno=%d, shows=%u, refused=%u)\n",
			r,errno,show_calls,visible_refused);
		return 1;
	}
	puts("gui-app-host selftest: a refused Show tells the manager's error");
	return 0;
}
