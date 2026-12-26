/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../log-viewer-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<aux-log.h>
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#define TEST_LOG_PATH "/tmp/log-viewer-selftest.log"

static const char test_log[]=
	"[    0.000000]   INFO: Booting kernel on CPU 0\r\n"
	"[    0.100000] NOTICE: window 2 node 1 focused\r\n"
	"[    1.250000]   WARN: virtio-input: event dropped\n"
	"[    2.500000]  ERROR: mmc0: timeout\n"
	"plain text without a time\n"
	"[    3.000000]  DEBUG: chatter";

static unsigned failures;
static window_fake window_mock;
static log_viewer_ui ui;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static lv_obj_t*log_row(size_t index){
	for(int32_t i=0;i<lv_obj_get_child_count(ui.table);i++){
		lv_obj_t*row=lv_obj_get_child(ui.table,i);
		size_t current;
		uint64_t key;
		if(aux_m3_recycler_item(row,&current,&key,NULL)==0&&current==index&&key)return row;
	}
	return NULL;
}

static const char*log_row_text(size_t index,unsigned child){
	lv_obj_t*row=log_row(index);
	lv_obj_t*text=row?lv_obj_get_child(row,-2):NULL;
	lv_obj_t*label=text?lv_obj_get_child(text,(int32_t)child):NULL;
	return label?lv_label_get_text(label):"";
}

static void test_model(void){
	log_viewer_model model={0};
	char*text=strdup(test_log);
	size_t warnings=0,errors=0;
	uint64_t source_epoch;
	check(log_viewer_parse_level("WARN",4)==LOG_VIEWER_LEVEL_WARNING&&
		log_viewer_parse_level("info",4)==LOG_VIEWER_LEVEL_INFO&&!log_viewer_parse_level("window 2",8),
		"level words are recognized and other words are not");
	check(text&&log_viewer_model_set(&model,text,strlen(text))==0&&model.count==6,
		"the log splits into its lines, an unterminated last one included");
	source_epoch=model.source_epoch;
	check(source_epoch!=0,"a loaded log receives a source generation");
	{
		char*replacement=strdup(test_log);
		check(replacement&&log_viewer_model_set(&model,replacement,strlen(test_log))==0&&
			model.source_epoch!=source_epoch,
			"reloading identical text still changes the source generation");
	}
	{
		size_t lines=LOG_VIEWER_LINES_MAX+100U,capacity=lines*64U,used=0;
		char*tail=malloc(capacity);
		if(tail)for(size_t index=0;index<lines;index++){
			int written=snprintf(tail+used,capacity-used,"[%04zu.000000] INFO: line %zu\n",index,index);
			if(written<0||(size_t)written>=capacity-used){free(tail);tail=NULL;break;}
			used+=(size_t)written;
		}
		check(tail&&log_viewer_model_set(&model,tail,used)==0&&
			model.count==LOG_VIEWER_LINES_MAX&&model.lines[0].sequence==101U&&
			model.lines[LOG_VIEWER_LINES_MAX-1U].sequence==lines,
			"tail truncation keeps a bounded model with source-local line positions");
		if(tail){
			char*replacement=strdup(test_log);
			check(replacement&&log_viewer_model_set(&model,replacement,strlen(test_log))==0,
				"restores the small log after the truncation fixture");
		}
	}
	if(model.count==6){
		check(!strcmp(model.lines[0].time,"0.000000")&&!strcmp(model.lines[0].message,"Booting kernel on CPU 0")&&
			model.lines[0].level==LOG_VIEWER_LEVEL_INFO&&!strcmp(model.lines[1].message,"window 2 node 1 focused"),
			"a kernel line gives its time, level and message, without the carriage return");
		check(model.lines[2].level==LOG_VIEWER_LEVEL_WARNING&&!strcmp(model.lines[2].message,"virtio-input: event dropped"),
			"a message keeps colons after the level's");
		check(!model.lines[4].time[0]&&!strcmp(model.lines[4].message,"plain text without a time")&&!model.lines[4].level,
			"a line in no format is all message");
	}
	for(size_t index=0;index<model.count;index++){
		warnings+=log_viewer_line_shown(&model.lines[index],LOG_VIEWER_FILTER_WARNINGS);
		errors+=log_viewer_line_shown(&model.lines[index],LOG_VIEWER_FILTER_ERRORS);
	}
	check(warnings==2&&errors==1,"the filters keep warnings and worse, or errors and worse");
	log_viewer_model_clear(&model);
}

/*
 * race: the log is cleared between the first page and the second, once or each
 * time. A slow log takes 300 ms for each page and has a next one every time.
 * A full one has room for two records only.
 */
enum{FAKE_STILL,FAKE_RACE_ONCE,FAKE_RACE_ALWAYS,FAKE_SLOW,FAKE_FULL};

typedef struct fake_log{
	int64_t cleared;
	int race;
}fake_log;

static void fake_int(ipcbus_writer*w,const char*key,int64_t value){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,value);
}

/*
 * Two records until cleared; a cursor past them gets none, as logd's. A racing
 * log has a full first page of 16 and a second one of a single record.
 */
static int32_t fake_read(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	fake_log*log=opaque;
	int64_t cursor=0,first,end;
	ipcbus_writer w;
	(void)bus;
	(void)ipcbus_view_int(ipcbus_view_get(message->value,"cursor"),&cursor);
	first=cursor?cursor:1;
	end=log->cleared?first:3;
	if(log->race==FAKE_SLOW){
		const struct timespec pause={.tv_nsec=300000000};
		(void)nanosleep(&pause,NULL);
		end=first+16;
	}else if(log->race==FAKE_FULL){
		end=first+(cursor?1:2);
	}else if(log->race!=FAKE_STILL){
		if(cursor==17)log->cleared++;
		/* Once cleared, only the newer record is left. */
		if(!cursor&&log->race==FAKE_RACE_ONCE&&log->cleared)first=17;
		end=first<17?17:18;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	fake_int(&w,"cursor",log->race==FAKE_STILL?3:end);
	fake_int(&w,"epoch",1);
	fake_int(&w,"lost",0);
	fake_int(&w,"cleared",log->cleared);
	fake_int(&w,"oldest",log->race==FAKE_FULL?end-2:1);
	ipcbus_write_key(&w,"records");
	ipcbus_write_array_begin(&w);
	for(int64_t seq=first;seq<end;seq++){
		ipcbus_write_map_begin(&w);
		fake_int(&w,"seq",seq);
		fake_int(&w,"level",AUX_LOG_INFO);
		ipcbus_write_key(&w,"message");
		ipcbus_write_string(&w,"kept");
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return 0;
}

static int32_t fake_clear(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	fake_log*log=opaque;
	(void)bus,(void)message;
	log->cleared++;
	ipcbus_reply(call,0,NULL);
	return 0;
}

/* The kernel's log served by a child, as this test runs without logd: its pid, or -1. */
static pid_t fake_log_start(int race){
	int ready[2],bus;
	char byte=0;
	pid_t server;
	if(pipe(ready)<0)return -1;
	if(!(server=fork())){
		fake_log log={.race=race};
		bus=ipcbus_create();
		if(bus<0||ipcbus_create_method(bus,AUX_LOG_PATH,"Read",fake_read,&log)<0||
			ipcbus_create_method(bus,AUX_LOG_PATH,"Clear",fake_clear,&log)<0||
			write(ready[1],&byte,1)!=1)_exit(1);
		while(ipcbus_poll(bus,-1)>=0){}
		_exit(1);
	}
	(void)close(ready[1]);
	if(server>0&&read(ready[0],&byte,1)!=1){
		(void)waitpid(server,NULL,0);
		server=-1;
	}
	(void)close(ready[0]);
	return server;
}

static void fake_log_stop(pid_t server){
	(void)kill(server,SIGKILL);
	(void)waitpid(server,NULL,0);
}

static void test_follow(void){
	log_viewer_model model={0};
	ipcbus_result result={.timeout_ms=1000};
	int bus;
	pid_t server=fake_log_start(FAKE_STILL);
	if(server<0){
		check(false,"serve a fake system log");
	}else{
		check(log_viewer_model_load(&model,AUX_LOG_PATH)==0&&model.count==2,
			"the system log is read as it stands");
		check(log_viewer_model_follow(&model)==0&&model.count==2,"nothing new changes nothing");
		bus=ipcbus_create();
		check(bus>=0&&ipcbus_call_method(bus,AUX_LOG_PATH,"Clear",NULL,&result)==0,"clear the log");
		if(bus>=0){
			ipcbus_result_release(bus,&result);
			(void)ipcbus_destroy(bus);
		}
		check(log_viewer_model_follow(&model)==1&&!model.count,
			"a caught-up follow drops the cleared lines");
		fake_log_stop(server);
	}
	log_viewer_model_clear(&model);
	if((server=fake_log_start(FAKE_FULL))<0){
		check(false,"serve a full system log");
		return;
	}
	check(log_viewer_model_load(&model,AUX_LOG_PATH)==0&&model.count==2&&model.lines[0].record==1,
		"a line knows its record");
	check(log_viewer_model_follow(&model)==1&&model.count==2&&
		model.lines[0].record==2&&model.lines[1].record==3,
		"a follow drops the lines the log no longer keeps");
	fake_log_stop(server);
	log_viewer_model_clear(&model);
}

/* The load is what Reload and Follow share, the C viewer's too. */
static void test_paged_clear(void){
	log_viewer_model model={0};
	pid_t server=fake_log_start(FAKE_RACE_ONCE);
	if(server<0){
		check(false,"serve a log cleared while read");
		return;
	}
	check(log_viewer_model_load(&model,AUX_LOG_PATH)==0&&model.count==1&&model.cleared==1,
		"a clear between two pages reads the log again, without the cleared lines");
	fake_log_stop(server);
	if((server=fake_log_start(FAKE_RACE_ALWAYS))<0){
		check(false,"serve a log cleared without end");
	}else{
		errno=0;
		check(log_viewer_model_load(&model,AUX_LOG_PATH)==-1&&errno==EAGAIN&&model.count==1,
			"a log that never holds still is an error and keeps the old lines");
		fake_log_stop(server);
	}
	if((server=fake_log_start(FAKE_SLOW))<0){
		check(false,"serve a slow log");
	}else{
		struct timespec start,end;
		clock_gettime(CLOCK_MONOTONIC,&start);
		errno=0;
		check(log_viewer_model_load(&model,AUX_LOG_PATH)==-1&&errno==ETIMEDOUT&&model.count==1,
			"a slow log runs out of the whole read's time and keeps the old lines");
		clock_gettime(CLOCK_MONOTONIC,&end);
		/* 64 such pages would take 19 seconds. */
		check(end.tv_sec-start.tv_sec<=4,"the wait for it is bounded");
		fake_log_stop(server);
	}
	log_viewer_model_clear(&model);
}

static void test_pages(void){
	size_t count=0;
	check(log_viewer_page_count(0,64)==0&&log_viewer_page_count(64,64)==1&&
		log_viewer_page_count(65,64)==2&&log_viewer_page_count(130,64)==3,
		"paging counts a full page and a partial last page");
	check(log_viewer_page_clamp(0,3)==1&&log_viewer_page_clamp(2,3)==2&&
		log_viewer_page_clamp(9,3)==3&&log_viewer_page_clamp(4,0)==1,
		"the current page is clamped to the pages that exist");
	check(log_viewer_page_first(1,64,130,&count)==0&&count==64&&
		log_viewer_page_first(3,64,130,&count)==128&&count==2,
		"a page starts at its first matching line and reports its own length");
}

static void test_window(void){
	struct aux_lv_window_create options={
		.width=880,
		.height=600,
		.title="Log Viewer",
		.ops=&window_fake_ops,
		.ops_opaque=&window_mock,
	};
	const struct window_accessibility_node*errors_chip=NULL;
	aux_lv_window*window;
	lv_obj_t*screen;
	int fd=open(TEST_LOG_PATH,O_WRONLY|O_CREAT|O_TRUNC,0600);
	check(fd>=0&&write(fd,test_log,sizeof(test_log)-1)==(ssize_t)(sizeof(test_log)-1),"a log file is written");
	if(fd>=0)(void)close(fd);
	window_fake_init(&window_mock,1024,768);
	window_mock.caps.features|=WINDOW_FEATURE_ACCESSIBILITY;
	check(aux_lv_init()==0,"LVGL initializes");
	window=aux_lv_window_create(&options);
	check(window!=NULL,"open a log viewer window");
	if(!window){
		window_fake_fini(&window_mock);
		return;
	}
	screen=aux_lv_window_screen(window);
	(void)aux_m3_theme_init(lv_obj_get_display(screen),SHELL_PREFS_THEME_DARK);
	aux_lv_fonts_apply(lv_obj_get_display(screen));
	log_viewer_ui_init(&ui,TEST_LOG_PATH);
	log_viewer_ui_build(screen,&ui);
	aux_lv_tick(33);
	aux_lv_timer_handler();
	check(aux_lv_window_present(window)==0&&ui.row_count==6&&
		!strcmp(log_row_text(3,1),"mmc0: timeout")&&
		!strcmp(log_row_text(3,0),"2.500000"),
		"the window shows each line's time and message");
	check(aux_lv_window_poll(window,300)==0&&
		(errors_chip=window_fake_accessibility_find(&window_mock,"Errors",WINDOW_ACCESSIBILITY_ROLE_BUTTON))&&
		window_fake_accessibility_find(&window_mock,"Refresh",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"the filters and the bar's buttons are read by name");
	if(errors_chip){
		window_fake_accessibility_action(&window_mock,errors_chip->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		check(aux_lv_window_dispatch_input(window)==0&&ui.filter==LOG_VIEWER_FILTER_ERRORS&&
			ui.row_count==1&&lv_obj_has_state(ui.chips[LOG_VIEWER_FILTER_ERRORS],LV_STATE_CHECKED)&&
			!lv_obj_has_state(ui.chips[LOG_VIEWER_FILTER_ALL],LV_STATE_CHECKED),
			"the errors filter keeps only the error, its chip alone checked");
	}
	fd=open(TEST_LOG_PATH,O_WRONLY|O_APPEND);
	check(fd>=0&&write(fd,"\n[    4.000000]  ERROR: again\n",30)==30,"the log grows");
	if(fd>=0)(void)close(fd);
	check(log_viewer_ui_reload(&ui)==0&&ui.row_count==2,"refresh reads what the log gained");
	{
		const struct window_accessibility_node*control=
			window_fake_accessibility_find(&window_mock,"Control",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
		const struct window_accessibility_node*apply=NULL;
		FILE*more;
		check(control!=NULL,"the Control action is read by name");
		if(control){
			window_fake_accessibility_action(
				&window_mock,control->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0
			);
			check(aux_lv_window_dispatch_input(window)==0&&aux_lv_window_poll(window,300)==0&&
				ui.control_dialog&&ui.control_field,
				"Control opens the per-page setting");
			if(ui.control_field){
				lv_textarea_set_text(aux_m3_text_field_input(ui.control_field),"64");
				apply=window_fake_accessibility_find(
					&window_mock,"Apply",WINDOW_ACCESSIBILITY_ROLE_BUTTON
				);
			}
			check(apply!=NULL,"the per-page setting has an Apply action");
			if(apply){
				window_fake_accessibility_action(
					&window_mock,apply->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0
				);
				check(aux_lv_window_dispatch_input(window)==0&&!ui.control_dialog&&
					ui.per_page==64,"Apply sets the page length and closes Control");
			}
		}
		log_viewer_ui_set_filter(&ui,LOG_VIEWER_FILTER_ALL);
		more=fopen(TEST_LOG_PATH,"a");
		for(unsigned index=0;index<130U&&more;index++)
			fprintf(more,"[%5u.000000]   INFO: generated line %u\n",index,index);
		if(more)(void)fclose(more);
		check(log_viewer_ui_reload(&ui)==0&&ui.matching==137&&ui.page_count==3&&
			ui.page==1&&ui.row_count==64,
			"the first page holds only the configured number of matching lines");
		{
			const struct window_accessibility_node*newest=window_fake_accessibility_find(
				&window_mock,"Newest",WINDOW_ACCESSIBILITY_ROLE_BUTTON);
			lv_obj_t*row;
			lv_group_t*group=lv_group_get_default();
			lv_obj_update_layout(ui.table);
			lv_obj_scroll_to_y(ui.table,0,LV_ANIM_OFF);
			(void)aux_m3_recycler_refresh(ui.recycler);
			row=log_row(0);
			if(row&&group){
				lv_group_add_obj(group,row);
				lv_group_focus_obj(row);
			}
			check(row&&group&&lv_group_get_focused(group)==row,
				"row 0 is focused before the Newest recycle");
			int32_t before=lv_obj_get_scroll_bottom(ui.table);
			int dispatch_result;
			if(newest)window_fake_accessibility_action(&window_mock,newest->id,
				WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
			dispatch_result=aux_lv_window_dispatch_input(window);
			check(newest&&before>0&&dispatch_result==0&&lv_obj_get_scroll_bottom(ui.table)==0,
				"Newest moves a scrolled log viewer to the end");
			lv_obj_update_layout(ui.table);
			lv_obj_scroll_to_y(ui.table,LV_COORD_MAX,LV_ANIM_OFF);
			(void)aux_m3_recycler_refresh(ui.recycler);
			check(row&&group&&lv_group_get_focused(group)!=row,
				"recycled log rows do not remain in the keyboard focus group");
		}
		check(log_viewer_ui_set_page(&ui,3)==0&&ui.page==3&&ui.row_count==9,
			"the final page holds the remaining matching lines");
		check(log_viewer_ui_set_page(&ui,99)==0&&ui.page==3,
			"a page past the end clamps to the final page");
		check(log_viewer_ui_set_page(&ui,1)==0&&ui.row_count==64,
			"the first long page remains available after viewport actions");
		{
			FILE*rotated;
			lv_obj_t*row;
			uint64_t old_key=0,new_key=0;
			rotated=fopen(TEST_LOG_PATH,"w");
			if(rotated)for(unsigned index=0;index<LOG_VIEWER_LINES_MAX+100U;index++)
				fprintf(rotated,"[%04u.000000] INFO: retained line %u\n",index,index);
			if(rotated)(void)fclose(rotated);
			check(rotated&&log_viewer_ui_reload(&ui)==0&&
				ui.model.count==LOG_VIEWER_LINES_MAX,
				"a rotated long log keeps only its bounded newest tail");
			lv_obj_update_layout(ui.table);
			lv_obj_scroll_to_y(ui.table,0,LV_ANIM_OFF);
			(void)aux_m3_recycler_refresh(ui.recycler);
			row=log_row(0);
			if(row)(void)aux_m3_recycler_item(row,NULL,&old_key,NULL);
			rotated=fopen(TEST_LOG_PATH,"w");
			if(rotated)for(unsigned index=0;index<LOG_VIEWER_LINES_MAX+100U;index++)
				fprintf(rotated,"[%04u.000000] INFO: rotated line %u\n",index,index);
			if(rotated)(void)fclose(rotated);
			check(rotated&&log_viewer_ui_reload(&ui)==0&&ui.model.count==LOG_VIEWER_LINES_MAX,
				"reloading a same-sized long log replaces its source snapshot");
			lv_obj_update_layout(ui.table);
			lv_obj_scroll_to_y(ui.table,0,LV_ANIM_OFF);
			(void)aux_m3_recycler_refresh(ui.recycler);
			row=log_row(0);
			if(row)(void)aux_m3_recycler_item(row,NULL,&new_key,NULL);
			check(old_key&&new_key&&old_key!=new_key&&
				!strcmp(log_row_text(0,1),"rotated line 100"),
				"a replaced tail gets a new source key even when line positions repeat");
		}
	}
	ui.path="/missing/log";
	{
		aux_m3_recycler*old_recycler=ui.recycler;
		size_t recycler_count=aux_m3_recycler_active_count();
		log_viewer_ui_build(screen,&ui);
		check(old_recycler&&ui.recycler&&old_recycler!=ui.recycler&&
			aux_m3_recycler_active_count()==recycler_count,
			"rebuilding the log viewer destroys the previous recycler before replacing it");
	}
	check(log_viewer_ui_reload(&ui)<0&&strstr(lv_label_get_text(ui.status),"/missing/log"),
		"a log that cannot be read says so");
	{
		const struct window_accessibility_node*control;
		(void)aux_lv_window_poll(window,250);
		control=window_fake_accessibility_find(
			&window_mock,"Control",WINDOW_ACCESSIBILITY_ROLE_BUTTON
		);
		check(control!=NULL,"the Control action is read by name");
		if(control)window_fake_accessibility_action(
			&window_mock,control->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0
		);
		(void)aux_lv_window_dispatch_input(window);
		check(ui.control_dialog&&ui.control_field,"the Control action opens its dialog");
		/* As the host rebuilds the page for a new theme. */
		lv_obj_clean(screen);
		check(!ui.control_dialog&&!ui.control_field,
			"a rebuild leaves no pointer to the dialog it deleted");
		log_viewer_ui_build(screen,&ui);
	}
	log_viewer_ui_destroy(&ui);
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
	(void)unlink(TEST_LOG_PATH);
}

int main(void){
	(void)gui_i18n_set_locale("en");
	test_model();
	test_follow();
	test_paged_clear();
	test_pages();
	test_window();
	if(failures){
		printf("log-viewer selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("log-viewer selftest: all checks passed");
	return 0;
}
