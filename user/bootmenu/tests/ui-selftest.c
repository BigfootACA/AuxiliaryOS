/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../gui/tests/window-fake.h"
#include"../bootmenu-ui.h"
#include<errno.h>
#include<gui/session.h>
static aux_lv_window*bootmenu_ui_test_create_window(const struct aux_lv_window_create*options);
static int bootmenu_ui_test_poll(aux_lv_window*window,int timeout_ms);
static int bootmenu_ui_test_bus(void);
static int bootmenu_ui_test_call(int bus,const char*path,const char*name,ipcbus_writer*w,ipcbus_result*result);
static int bootmenu_ui_test_call_async(int bus,const char*path,const char*name,
	ipcbus_writer*w,int timeout_ms,ipcbus_done_cb cb,void*userdata);
static void bootmenu_ui_test_release(int bus,ipcbus_result*result);
static void bootmenu_ui_test_timeout(int bus,int timeout_ms);
static void bootmenu_ui_test_label_set_text(lv_obj_t*label,const char*text);
static int bootmenu_ui_test_continue(void);
static int bootmenu_ui_test_watch_shown(ipcbus_event_cb callback,void*userdata);
static bool test_method_active;
static int test_method_result,test_method_status;
static bool test_window_destroyed;
static unsigned test_status_updates_after_destroy;
#define BOOTMENU_SELFTEST
#define aux_lv_window_create(options) bootmenu_ui_test_create_window(options)
#define aux_lv_window_poll(window,timeout_ms) bootmenu_ui_test_poll(window,timeout_ms)
#define gui_bus bootmenu_ui_test_bus
#define ipcbus_call_method_writer(bus,path,name,w,result) bootmenu_ui_test_call(bus,path,name,w,result)
#define ipcbus_call_method_async_writer(bus,path,name,w,timeout,cb,userdata) \
	bootmenu_ui_test_call_async(bus,path,name,w,timeout,cb,userdata)
#define ipcbus_result_release(bus,result) bootmenu_ui_test_release(bus,result)
#define ipcbus_set_timeout(bus,timeout_ms) bootmenu_ui_test_timeout(bus,timeout_ms)
#define lv_label_set_text(label,text) bootmenu_ui_test_label_set_text(label,text)
#define gui_session_continue() bootmenu_ui_test_continue()
#define gui_session_watch_shown(callback,userdata) bootmenu_ui_test_watch_shown(callback,userdata)
#include"../ui.c"
#undef aux_lv_window_create
#undef aux_lv_window_poll
#undef gui_bus
#undef ipcbus_call_method_writer
#undef ipcbus_call_method_async_writer
#undef ipcbus_result_release
#undef ipcbus_set_timeout
#undef lv_label_set_text
#undef gui_session_continue
#undef gui_session_watch_shown
extern int gui_bus(void);
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<pthread.h>
#include<string.h>

static window_fake test_fake;
static bootmenu_ui test_ui;
static bootmenu_list test_external;
static bootmenu_ui*test_running_ui;
static bool test_startup_countdown,test_startup_boot;
static bool test_startup_zero_deferred;

static int bootmenu_ui_test_bus(void){
	return test_method_active?0:gui_bus();
}

static int bootmenu_ui_test_call(
	int bus,const char*path,const char*name,ipcbus_writer*w,ipcbus_result*result
){
	(void)bus,(void)w;
	if(!test_method_active)return ipcbus_call_method_writer(bus,path,name,w,result);
	if(strcmp(path,BOOTMGR_BUS_PATH)||strcmp(name,"SetNextBoot")){errno=ENOENT;return -1;}
	result->status=test_method_status;
	if(test_method_result<0)errno=EIO;
	return test_method_result;
}

static void bootmenu_ui_test_release(int bus,ipcbus_result*result){
	if(!test_method_active)ipcbus_result_release(bus,result);
}

static void bootmenu_ui_test_timeout(int bus,int timeout_ms){
	if(!test_method_active)ipcbus_set_timeout(bus,timeout_ms);
}

static int bootmenu_ui_test_call_async(
	int bus,const char*path,const char*name,ipcbus_writer*writer,int timeout_ms,
	ipcbus_done_cb callback,void*userdata
){
	(void)writer,(void)timeout_ms,(void)callback,(void)userdata;
	if(!test_method_active)
		return ipcbus_call_method_async_writer(bus,path,name,writer,timeout_ms,callback,userdata);
	if(strcmp(path,BOOTMGR_BUS_PATH)||strcmp(name,"Boot")){errno=ENOENT;return -1;}
	if(test_method_result<0){errno=EIO;return -1;}
	return 0;
}

static void bootmenu_ui_test_label_set_text(lv_obj_t*label,const char*text){
	if(test_window_destroyed)test_status_updates_after_destroy++;
	lv_label_set_text(label,text);
}

static int bootmenu_ui_test_continue(void){
	return 0;
}

static int bootmenu_ui_test_watch_shown(ipcbus_event_cb callback,void*userdata){
	(void)callback,(void)userdata;
	return 7;
}

static const char*bootmenu_ui_test_headline(lv_obj_t*card){
	lv_obj_t*text=lv_obj_get_child(card,-2);
	lv_obj_t*label=text?lv_obj_get_child(text,0):NULL;
	return label?lv_label_get_text(label):NULL;
}

static void bootmenu_ui_test_key(bootmenu_ui*ui,uint16_t key){
	aux_lv_window_inject_key(ui->window,key,1);
	(void)aux_lv_window_dispatch_input(ui->window);
	aux_lv_window_inject_key(ui->window,key,0);
	(void)aux_lv_window_dispatch_input(ui->window);
}

static aux_lv_window*bootmenu_ui_test_create_window(const struct aux_lv_window_create*options){
	struct aux_lv_window_create fake_options=*options;
	if(test_running_ui&&!fake_options.ops){
		fake_options.ops=&window_fake_ops;
		fake_options.ops_opaque=&test_fake;
	}
	return aux_lv_window_create(&fake_options);
}

static int bootmenu_ui_test_poll(aux_lv_window*window,int timeout_ms){
	if(test_running_ui){
		if(test_running_ui->running){
			test_startup_countdown=test_running_ui->countdown!=NULL;
			if(test_running_ui->countdown){
				test_running_ui->remaining=1;
				bootmenu_ui_tick(test_running_ui->countdown);
				test_startup_boot=test_running_ui->boot_requested;
				test_running_ui->boot_requested=false;
			}else if(test_running_ui->deferred_wakeup){
				test_startup_zero_deferred=true;
				lv_timer_ready(test_running_ui->deferred_wakeup);
				(void)lv_timer_handler();
				test_startup_boot=test_running_ui->boot_requested;
				test_running_ui->boot_requested=false;
			}else if(test_running_ui->timeout==0){
				/* No event reaches poll when timeout zero has no timer. */
				test_running_ui->boot_requested=false;
			}
			test_running_ui->running=false;
		}
		return 0;
	}
	return aux_lv_window_poll(window,timeout_ms);
	}

static unsigned test_cancel_calls;

typedef struct test_cancel_server{
	int bus;
	unsigned stop;
}test_cancel_server;

static int32_t test_cancel_autoboot(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	(void)bus,(void)call,(void)message,(void)userdata;
	test_cancel_calls++;
	return 0;
}

static void*test_cancel_server_run(void*opaque){
	test_cancel_server*server=opaque;
	while(!__atomic_load_n(&server->stop,__ATOMIC_ACQUIRE))
		if(ipcbus_poll(server->bus,10)<0&&errno!=EINTR)break;
	return NULL;
}


static void bootmenu_ui_test_publish(
	bootmenu_ui*ui,const bootmenu_list*external
){
	ipcbus_writer writer;
	ipcbus_message message={.type=IPCBUS_MSG_CHANGED};
	ipcbus_writer_init(&writer,NULL,0);
	bootmenu_wire_write(&writer,1,external);
	message.value=ipcbus_view_root(writer.buf,writer.len,NULL);
	bootmenu_ui_on_entries(0,0,&message,ui);
	ipcbus_writer_fini(&writer);
}

static void bootmenu_ui_test_invalid(bootmenu_ui*ui){
	ipcbus_writer writer;
	ipcbus_message message={.type=IPCBUS_MSG_CHANGED};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,2);
	ipcbus_write_key(&writer,"entries");ipcbus_write_string(&writer,"invalid");
	ipcbus_write_map_end(&writer);
	message.value=ipcbus_view_root(writer.buf,writer.len,NULL);
	bootmenu_ui_on_entries(0,0,&message,ui);
	ipcbus_writer_fini(&writer);
}

/* Publishes the list while the menu counts down by itself; nothing the menu does then is a choice. */
static unsigned bootmenu_ui_test_refresh(bootmenu_ui*ui,const bootmenu_list*list,const char*what){
	ui->chosen=false,ui->countdown_armed=false;
	bootmenu_ui_cancel_countdown(ui);
	bootmenu_ui_start_countdown(ui,7);
	bootmenu_ui_test_publish(ui,list);
	if(ui->countdown&&!ui->chosen)return 0;
	printf("FAIL: %s cancels the countdown\n",what);
	return 1;
}

static unsigned bootmenu_ui_test_refreshes(bootmenu_ui*ui){
	static const char*const ids[]={"first","second","folder"};
	bootmenu_list list={0};
	bootmenu_entry*entry;
	unsigned failures=0;
	for(size_t at=0;at<sizeof(ids)/sizeof(*ids);at++){
		if(!(entry=bootmenu_list_add(&list)))return 1;
		strlcpy(entry->id,ids[at],sizeof(entry->id));
		strlcpy(entry->title,ids[at],sizeof(entry->title));
		entry->action=at==2?BOOTMENU_ACTION_FOLDER:BOOTMENU_ACTION_EFI;
	}
	ui->folder[0]=0,ui->boot_error[0]=0,ui->booting=false;
	bootmenu_ui_test_publish(ui,&list);
	/* The focused card has cards before and after it when they are all deleted. */
	bootmenu_ui_mark(ui,2,true);
	strlcpy(list.entries[0].title,"renamed",sizeof(list.entries[0].title));
	failures+=bootmenu_ui_test_refresh(ui,&list,"rebuilding the cards");
	if(!(entry=bootmenu_list_add(&list)))return failures+1U;
	strlcpy(entry->id,"third",sizeof(entry->id));
	strlcpy(entry->title,"third",sizeof(entry->title));
	entry->action=BOOTMENU_ACTION_EFI;
	failures+=bootmenu_ui_test_refresh(ui,&list,"appending a card");
	lv_group_focus_obj(ui->boot_button);
	strlcpy(list.entries[0].title,"first",sizeof(list.entries[0].title));
	failures+=bootmenu_ui_test_refresh(ui,&list,"rebuilding around the focused Boot button");
	strlcpy(ui->folder,"folder",sizeof(ui->folder));
	(void)bootmenu_ui_folder(ui,NULL,true);
	lv_group_focus_obj(ui->back_button);
	list.entries[2].action=BOOTMENU_ACTION_EFI;
	failures+=bootmenu_ui_test_refresh(ui,&list,"removing the open folder");
	bootmenu_ui_cancel_countdown(ui);
	bootmenu_list_clear(&list);
	return failures;
}

unsigned bootmenu_ui_selftest(void){
	bootmenu_ui*ui=&test_ui;
	window_fake*fake=&test_fake;
	bootmenu_list*external=&test_external;
	struct aux_lv_window_create options={
		.output=0,.width=800,.height=600,.dpi=SHELL_PREFS_DPI_DEFAULT,
	};
	bootmenu_entry*entry;
	unsigned failures=0;
	unsigned before;
	memset(ui,0,sizeof(*ui));
	memset(external,0,sizeof(*external));
	ui->output=0,ui->width=800,ui->height=600,ui->dpi=SHELL_PREFS_DPI_DEFAULT;
	ui->theme=SHELL_PREFS_THEME_DARK;
	ui->theme_pack=SHELL_PREFS_THEME_PACK_DEFAULT;
	ui->default_id=BOOTMENU_ID_AUXILIARYOS,ui->timeout=-1;
	ui->cli_policy=(bootmenu_view_policy){
		.next_id="windows:sda7",.next_once=true,.next_cli=true,
	};
	ui->entries_watch=-1,ui->shown_watch=-1;
	window_fake_init(fake,800,600);
	options.title="Boot Menu";
	options.map_volume_keys=true;
	options.start_hidden=true,options.ops=&window_fake_ops,options.ops_opaque=fake;
	if(aux_lv_init()<0)failures++;
	ui->window=aux_lv_window_create(&options);
	if(!ui->window)failures++;
	if(ui->window){
		ui->screen=aux_lv_window_screen(ui->window);
		ui->group=lv_group_get_default();
		bootmenu_ui_build(ui);
		bootmenu_ui_add_builtin(&ui->list);
		if(bootmenu_ui_add_cards(ui,0)<0)failures++;
		bootmenu_ui_mark(ui,0,true);
		ui->timeout=3;
		bootmenu_ui_start_countdown(ui,ui->timeout);
		if(!ui->countdown||ui->list.count!=1){
			fprintf(stderr,"bootmenu UI no-entry countdown: timer=%p entries=%zu\n",
				(void*)ui->countdown,ui->list.count);
			failures++;
		}
		else{
			ui->remaining=1;
			bootmenu_ui_tick(ui->countdown);
			if(!ui->boot_requested||ui->countdown||
				!strstr(lv_label_get_text(ui->status),"Boot service did not publish entries")){
				fprintf(stderr,"bootmenu UI no-entry expiry: requested=%d timer=%p status=%s error=%s\n",
					ui->boot_requested,(void*)ui->countdown,
					lv_label_get_text(ui->status),ui->entries_error);
				failures++;
			}
		}
		ui->boot_requested=false;
		ui->countdown_armed=false;
		ui->chosen=false;
		ui->timeout=7;
		bootmenu_ui_start_countdown(ui,ui->timeout);
		bootmenu_ui_test_invalid(ui);
		if(!ui->countdown||
			!strstr(lv_label_get_text(ui->status),"Cannot read boot entries")){
			fprintf(stderr,"bootmenu UI rejected-entry status: timer=%p status=%s error=%s\n",
				(void*)ui->countdown,lv_label_get_text(ui->status),ui->entries_error);
			failures++;
		}
		bootmenu_ui_cancel_countdown(ui);
		ui->countdown_armed=false;
		ui->entries_error[0]=0;
		ui->timeout=-1;
		{
			int bus=gui_bus(),method=-1;
			test_cancel_server server={.bus=-1};
			pthread_t thread;
			bool running=false;
			if(bus<0||(server.bus=ipcbus_create())<0||(method=ipcbus_create_method(
				server.bus,BOOTMGR_BUS_PATH,"CancelAutoboot",test_cancel_autoboot,NULL
			))<0||pthread_create(&thread,NULL,test_cancel_server_run,&server))failures++;
			else{
				running=true;
				unsigned before=failures;
				__atomic_store_n(&test_cancel_calls,0,__ATOMIC_RELEASE);
				ui->autoboot_cancelled=false;
				ui->chosen=false;
				lv_obj_send_event(ui->page,LV_EVENT_PRESSED,NULL);
				if(__atomic_load_n(&test_cancel_calls,__ATOMIC_ACQUIRE)!=1||
					!ui->autoboot_cancelled||!ui->chosen)failures++;
				if(failures==before)printf(
					"bootmenu UI test C: interaction calls CancelAutoboot\n"
				);
				else printf("FAIL: bootmenu UI test C: interaction cancellation\n");
			}
			if(running){
				__atomic_store_n(&server.stop,1,__ATOMIC_RELEASE);
				pthread_join(thread,NULL);
			}
			if(method>=0)ipcbus_close(method);
			if(server.bus>=0)ipcbus_destroy(server.bus);
			ui->autoboot_cancelled=false;
			ui->chosen=false;
		}
		entry=bootmenu_list_add(external);
		if(!entry)failures++;
		else{
			strcpy(entry->id,"external-linux/item");
			strcpy(entry->title,"Linux folder");
			entry->action=BOOTMENU_ACTION_FOLDER;
			before=failures;
			bootmenu_ui_test_publish(ui,external);
			if(strcmp(ui->default_id,BOOTMENU_ID_AUXILIARYOS)||
				strcmp(ui->list.entries[ui->selected].id,BOOTMENU_ID_AUXILIARYOS)||
				ui->countdown||ui->booting||ui->boot_requested||
				ui->default_fallback_warned)failures++;
			if(failures==before)printf(
				"bootmenu UI test A: delayed entries keep the configured default\n"
			);
			else printf("FAIL: bootmenu UI test A: delayed entries\n");
			entry=bootmenu_list_add(external);
			if(!entry)failures++;
			else{
				strcpy(entry->id,"windows:sda7");
				strcpy(entry->title,"Windows");
				entry->action=BOOTMENU_ACTION_EFI;
				before=failures;
				bootmenu_ui_test_publish(ui,external);
				if(strcmp(ui->default_id,BOOTMENU_ID_AUXILIARYOS)||
					strcmp(ui->list.entries[ui->selected].id,"windows:sda7")||
					ui->countdown||ui->booting)failures++;
				if(failures==before)printf(
					"bootmenu UI test A: later Windows entry is selected\n"
				);
				else printf("FAIL: bootmenu UI test A: later Windows selection\n");
			}
			ui->policy.next_id=NULL,ui->policy.next_once=false;
			ui->cli_policy.next_id=NULL,ui->cli_policy.next_once=false;
			ui->cli_policy.next_cli=false;
			ui->chosen=false;
			ui->countdown_armed=false;
			ui->timeout=7;
			bootmenu_ui_cancel_countdown(ui);
			bootmenu_ui_start_countdown(ui,ui->timeout);
			bootmenu_ui_mark(ui,1,true);
			aux_lv_window_inject_key(ui->window,KEY_VOLUMEDOWN,1);
			(void)aux_lv_window_dispatch_input(ui->window);
			aux_lv_window_inject_key(ui->window,KEY_VOLUMEDOWN,0);
			(void)aux_lv_window_dispatch_input(ui->window);
			if(ui->selected==2&&ui->chosen&&!ui->countdown)
				printf("bootmenu UI test C: production volume focus cancels timeout\n");
			else failures++;
			ui->boot_requested=false;
			aux_lv_window_inject_key(ui->window,KEY_ENTER,1);
			(void)aux_lv_window_dispatch_input(ui->window);
			if(ui->boot_requested&&ui->selected==2&&
			   !strcmp(ui->list.entries[ui->selected].id,"windows:sda7"))
				printf("bootmenu UI test C: Enter requests focused Windows entry on key press\n");
			else{
				fprintf(stderr,"FAIL: Enter requests focused Windows entry on key press (selected=%zu)\n",
					ui->selected);
				failures++;
			}
			aux_lv_window_inject_key(ui->window,KEY_ENTER,0);
			(void)aux_lv_window_dispatch_input(ui->window);
		}
		ui->default_id="missing:id";
		ui->default_fallback_warned=false;
		ui->chosen=false,ui->booting=false,ui->timeout=-1;
		ui->boot_requested=false;
		before=failures;
		bootmenu_ui_boot(ui);
		if(strcmp(ui->default_id,BOOTMENU_ID_AUXILIARYOS)||ui->timeout!=-1||
			ui->countdown||ui->booting||ui->boot_requested)
			failures++;
		if(failures==before)printf(
			"bootmenu UI test B: fallback preserves timeout -1 (no auto-boot)\n"
		);
		else printf("FAIL: bootmenu UI test B: timeout -1\n");
		ui->default_id="missing:id";
		ui->default_fallback_warned=false,ui->timeout=7;
		ui->boot_requested=false;
		before=failures;
		bootmenu_ui_boot(ui);
		if(strcmp(ui->default_id,BOOTMENU_ID_AUXILIARYOS)||ui->timeout!=7||
			!ui->countdown||ui->remaining!=7||ui->booting||ui->boot_requested)
			failures++;
		if(failures==before)printf(
			"bootmenu UI test B: fallback preserves custom timeout 7\n"
		);
		else printf("FAIL: bootmenu UI test B: timeout 7\n");
		ui->remaining=1;
		bootmenu_ui_tick(ui->countdown);
		ui->boot_requested=false;
		ui->booting=true;
		before=failures;
		bootmenu_ui_test_publish(ui,external);
		if(ui->countdown||!ui->countdown_armed)failures++;
		if(failures==before)printf("bootmenu UI test B: entries do not rearm an expired timeout\n");
		else printf("FAIL: entries update restarts an expired timeout\n");
		ui->booting=false;
		bootmenu_ui_set_empty(ui,!ui->list.count);
		bootmenu_ui_cancel_countdown(ui);
		ui->boot_error[0]=0;
		ui->chosen=false;
		bootmenu_ui_mark(ui,0,true);
		bootmenu_ui_start_countdown(ui,7);
		bootmenu_ui_test_key(ui,KEY_VOLUMEDOWN);
		before=failures;
		if(ui->selected!=1||ui->countdown||
		   !strstr(lv_label_get_text(ui->status),ui->list.entries[1].title))failures++;
		if(failures==before)printf("bootmenu UI test E: card focus cancels then preserves selection status\n");
		else printf("FAIL: card focus clears the selection status\n");
		bootmenu_ui_mark(ui,2,true);
		ui->chosen=false;
		bootmenu_ui_start_countdown(ui,7);
		bootmenu_ui_test_key(ui,KEY_TAB);
		before=failures;
		if(lv_group_get_focused(ui->group)!=ui->boot_button||ui->countdown||!ui->chosen){
			fprintf(stderr,"bootmenu UI Boot focus: focused=%p boot=%p back=%p timer=%p chosen=%d disabled=%d\n",
				(void*)lv_group_get_focused(ui->group),(void*)ui->boot_button,
				(void*)ui->back_button,(void*)ui->countdown,ui->chosen,
				lv_obj_has_state(ui->boot_button,LV_STATE_DISABLED));
			failures++;
		}
		if(failures==before)printf("bootmenu UI test E: Tab focus on Boot cancels timeout\n");
		else printf("FAIL: Tab focus on Boot leaves timeout running\n");
		before=failures;
		bootmenu_ui_test_publish(ui,external);
		if(lv_group_get_focused(ui->group)!=ui->boot_button)failures++;
		if(failures==before)printf("bootmenu UI test E: entries preserve Boot button focus\n");
		else printf("FAIL: entries update steals Boot button focus\n");
		ui->boot_error[0]=0;
		test_method_active=true,test_method_result=-1;
		bootmenu_ui_start_efi(ui,&ui->list.entries[2]);
		test_method_active=false;
		ui->chosen=false;
		before=failures;
		bootmenu_ui_test_publish(ui,external);
		if(!strstr(ui->boot_error,"Cannot start Windows")||
		   !strstr(lv_label_get_text(ui->status),"Cannot start Windows")||ui->chosen)failures++;
		if(failures==before)printf("bootmenu UI test F: synchronous Boot failure survives Entries refresh\n");
		else printf("FAIL: synchronous Boot failure is overwritten by Entries refresh\n");
		strlcpy(ui->folder,"external-linux/item",sizeof(ui->folder));
		(void)bootmenu_ui_folder(ui,NULL,true);
		ui->chosen=false;
		bootmenu_ui_start_countdown(ui,7);
		lv_group_focus_obj(ui->back_button);
		before=failures;
		if(lv_group_get_focused(ui->group)!=ui->back_button||ui->countdown||!ui->chosen)failures++;
		if(failures==before)printf("bootmenu UI test E: focus on Back cancels timeout\n");
		else printf("FAIL: focus on Back leaves timeout running\n");
		{
			bootmenu_list changed={0};
			entry=bootmenu_list_add(&changed);
			if(!entry)failures++;
			else{
				strlcpy(entry->id,"windows:sda7",sizeof(entry->id));
				strlcpy(entry->title,"Windows",sizeof(entry->title));
				entry->action=BOOTMENU_ACTION_EFI;
			}
			before=failures;
			bootmenu_ui_test_publish(ui,&changed);
			if(ui->folder[0]||lv_group_get_focused(ui->group)==ui->back_button||
			   !bootmenu_ui_visible(ui,ui->selected))failures++;
			if(failures==before)printf("bootmenu UI test E: removed folder moves focus off hidden Back\n");
			else printf("FAIL: removed folder leaves focus on hidden Back\n");
			bootmenu_list_clear(&changed);
		}
		bootmenu_ui_test_publish(ui,external);
		ui->folder[0]=0;
		(void)bootmenu_ui_folder(ui,"windows:sda7",true);
		ui->policy.next_id="windows:sda7";
		ui->policy.next_once=true;
		ui->next_consumed=false;
		test_method_active=true;
		test_method_result=0,test_method_status=0;
		bootmenu_ui_write_one_shot(ui,&ui->list.entries[2]);
		before=failures;
		if(!ui->next_consumed||ui->one_shot_error[0])failures++;
		if(failures==before)printf("bootmenu UI test F: one-shot success consumes the pending choice\n");
		else printf("FAIL: production one-shot success path\n");
		ui->policy.next_id="windows:sda7";
		ui->policy.next_once=true;
		ui->next_consumed=false;
		test_method_status=-EACCES;
		bootmenu_ui_write_one_shot(ui,&ui->list.entries[2]);
		test_method_active=false;
		before=failures;
		if(!strstr(ui->one_shot_error,"Cannot set next boot"))failures++;
		if(failures==before)printf("bootmenu UI test F: one-shot failure remains visible\n");
		else printf("FAIL: production one-shot failure path\n");
		strlcpy(ui->booting_title,"Windows",sizeof(ui->booting_title));
		strlcpy(ui->booting_id,"windows:sda7",sizeof(ui->booting_id));
		ui->selected=0,ui->booting=true;
		{
			ipcbus_message returned={.error=EIO};
			bootmenu_ui_booted(0,0,&returned,ui);
		}
		before=failures;
		if(ui->list.entries[0].bad||!ui->list.entries[2].bad)failures++;
		if(failures==before)printf("bootmenu UI test F: boot failure marks the original entry ID\n");
		else printf("FAIL: boot failure marks a stale list index\n");
		bootmenu_ui_fallback(ui);
		before=failures;
		if(!strstr(lv_label_get_text(ui->status),"Cannot start Windows"))failures++;
		if(failures==before)printf("bootmenu UI test F: fallback preserves the EFI boot error\n");
		else printf("FAIL: fallback overwrites the EFI boot error\n");
		before=failures;
		failures+=bootmenu_ui_test_refreshes(ui);
		if(failures==before)printf("bootmenu UI test L: list refreshes keep the countdown\n");
		bootmenu_list_clear(external);
		bootmenu_ui_clear_cards(ui);
		bootmenu_list_clear(&ui->list);
		bootmenu_ui_add_builtin(&ui->list);
		if(bootmenu_ui_add_cards(ui,0)<0)failures++;
		ui->default_id=BOOTMENU_ID_AUXILIARYOS;
		ui->boot_error[0]=0,ui->one_shot_error[0]=0;
		ui->chosen=false;
		ui->policy.order=NULL,ui->policy.hidden=NULL;
		ui->policy_order[0]=0,ui->policy_hidden[0]=0;
		bootmenu_ui_mark(ui,0,true);
		for(size_t at=0;at<2;at++){
			entry=bootmenu_list_add(external);
			if(!entry){failures++;continue;}
			strlcpy(entry->id,at?"A":"B",sizeof(entry->id));
			strlcpy(entry->title,at?"Alpha":"Bravo",sizeof(entry->title));
			entry->action=BOOTMENU_ACTION_EFI;
		}
		strlcpy(external->order,"B,A",sizeof(external->order));
		bootmenu_ui_test_publish(ui,external);
		before=failures;
		if(ui->list.count!=3||strcmp(ui->list.entries[0].id,"B")||
		   strcmp(ui->list.entries[1].id,"A")||!ui->cards[0]||
		   !bootmenu_ui_test_headline(ui->cards[0])||
		   strcmp(bootmenu_ui_test_headline(ui->cards[0]),"Bravo"))failures++;
		if(failures==before)printf("bootmenu UI test G: policy is applied before the append decision\n");
		else printf("FAIL: policy reorder leaves a stale first card\n");
		bootmenu_list_clear(external);
		for(size_t at=0;at<BOOTMENU_ENTRY_MAX;at++){
			entry=bootmenu_list_add(external);
			if(!entry){failures++;break;}
			snprintf(entry->id,sizeof(entry->id),"item%zu",at);
			snprintf(entry->title,sizeof(entry->title),"Item %zu",at);
			entry->action=BOOTMENU_ACTION_EFI;
		}
		bootmenu_ui_test_publish(ui,external);
		before=failures;
		if(ui->list.count!=BOOTMENU_ENTRY_MAX||ui->card_count!=BOOTMENU_ENTRY_MAX)failures++;
		if(failures==before)printf("bootmenu UI test H: 256 server entries plus builtin stay bounded\n");
		else printf("FAIL: builtin plus server entry bound\n");
		bootmenu_list_clear(external);
		entry=bootmenu_list_add(external);
		if(!entry)failures++;
		else{
			strlcpy(entry->id,"other",sizeof(entry->id));
			strlcpy(entry->title,"Other",sizeof(entry->title));
			entry->action=BOOTMENU_ACTION_EFI;
		}
		strlcpy(external->hidden,BOOTMENU_ID_AUXILIARYOS,sizeof(external->hidden));
		ui->default_id=BOOTMENU_ID_AUXILIARYOS;
		ui->chosen=false,ui->countdown_armed=false,ui->booting=false;
		ui->boot_requested=true,ui->automatic_boot_requested=true,ui->timeout=7;
		before=failures;
		bootmenu_ui_cancel_countdown(ui);
		ui->countdown_armed=false;
		bootmenu_ui_start_countdown(ui,7);
		if(!ui->countdown)failures++;
		bootmenu_ui_test_publish(ui,external);
		if(!ui->chosen||ui->countdown||ui->boot_requested||ui->automatic_boot_requested)failures++;
		if(failures==before)printf("bootmenu UI test I: a hidden default suppresses automatic boot\n");
		else printf("FAIL: hidden default still starts automatic boot\n");
		ui->countdown_armed=false;
		ui->chosen=false;
		bootmenu_ui_start_countdown(ui,7);
		ui->continuing=false,ui->desktop_shown=false,ui->shown_watch=-1;
		before=failures;
		bootmenu_ui_continue(ui);
		if(!ui->continue_timeout)failures++;
		else{
			lv_timer_ready(ui->continue_timeout);
			(void)lv_timer_handler();
			if(!ui->desktop_shown||ui->continue_timeout)failures++;
		}
		if(failures==before)printf("bootmenu UI test J: handoff fallback has a one-shot wake timer\n");
		else printf("FAIL: handoff fallback has no one-shot wake timer\n");
		ui->continuing=false,ui->desktop_shown=false,ui->shown_watch=-1;
		bootmenu_ui_cancel_countdown(ui);
	}
	bootmenu_list_clear(external);
	ui->countdown_armed=false,ui->chosen=false,ui->timeout=7;
	bootmenu_ui_start_countdown(ui,7);
	if(ui->window)aux_lv_window_destroy(ui->window),ui->window=NULL;
	test_window_destroyed=true,test_status_updates_after_destroy=0;
	bootmenu_ui_destroy(ui);
	test_window_destroyed=false;
	if(test_status_updates_after_destroy){
		failures++;
		printf("FAIL: bootmenu destroy updates LVGL labels after the window is gone\n");
	}else printf("bootmenu UI test K: destroy cancels timers after the window is gone\n");
	{
		static bootmenu_ui startup;
		startup.output=0, startup.width=800, startup.height=600, startup.dpi=SHELL_PREFS_DPI_DEFAULT;
		startup.theme=SHELL_PREFS_THEME_DARK;
		startup.theme_pack=SHELL_PREFS_THEME_PACK_DEFAULT;
		startup.default_id=BOOTMENU_ID_AUXILIARYOS, startup.timeout=3;
		startup.entries_watch=-1, startup.shown_watch=-1;
		test_running_ui=&startup;
		test_startup_countdown=false, test_startup_boot=false;
		if(bootmenu_ui_run(&startup)<0)failures++;
		test_running_ui=NULL;
		if(test_startup_countdown&&test_startup_boot)
			printf("bootmenu UI test D: no Entries still expires to AuxiliaryOS\n");
		else{
			fprintf(stderr,"bootmenu UI no-Entries fallback: timer=%d boot=%d\n",
				test_startup_countdown,test_startup_boot);
			failures++;
		}
		bootmenu_ui_destroy(&startup);
	}
	{
		static bootmenu_ui startup_zero;
		startup_zero.output=0,startup_zero.width=800,startup_zero.height=600;
		startup_zero.dpi=SHELL_PREFS_DPI_DEFAULT;
		startup_zero.theme=SHELL_PREFS_THEME_DARK;
		startup_zero.theme_pack=SHELL_PREFS_THEME_PACK_DEFAULT;
		startup_zero.default_id=BOOTMENU_ID_AUXILIARYOS,startup_zero.timeout=0;
		startup_zero.entries_watch=-1,startup_zero.shown_watch=-1;
		test_running_ui=&startup_zero;
		test_startup_zero_deferred=false,test_startup_boot=false;
		if(bootmenu_ui_run(&startup_zero)<0)failures++;
		test_running_ui=NULL;
		if(test_startup_zero_deferred&&test_startup_boot&&!startup_zero.deferred_wakeup)
			printf("bootmenu UI test D: timeout zero wakes without a window event\n");
		else{
			fprintf(stderr,"FAIL: timeout zero deferred wake: timer=%d boot=%d pending=%p\n",
				test_startup_zero_deferred,test_startup_boot,(void*)startup_zero.deferred_wakeup);
			failures++;
		}
		bootmenu_ui_destroy(&startup_zero);
	}
	window_fake_fini(fake);
	aux_lv_deinit();
	if(!failures)printf("bootmenu UI selftest: all checks passed\n");
	return failures;
}
