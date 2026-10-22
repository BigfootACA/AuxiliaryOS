/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../log-viewer-private.h"
#include"../../gui/tests/window-fake.h"
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-window.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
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

static void test_model(void){
	log_viewer_model model={0};
	char*text=strdup(test_log);
	size_t warnings=0,errors=0;
	check(log_viewer_parse_level("WARN",4)==LOG_VIEWER_LEVEL_WARNING&&
		log_viewer_parse_level("info",4)==LOG_VIEWER_LEVEL_INFO&&!log_viewer_parse_level("window 2",8),
		"level words are recognized and other words are not");
	check(text&&log_viewer_model_set(&model,text,strlen(text))==0&&model.count==6,
		"the log splits into its lines, an unterminated last one included");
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
	check(aux_lv_window_present(window)==0&&lv_table_get_row_count(ui.table)==6&&
		!strcmp(lv_table_get_cell_value(ui.table,3,1),"mmc0: timeout")&&
		!strcmp(lv_table_get_cell_value(ui.table,3,0),"2.500000"),
		"the window shows each line's time and message");
	check(aux_lv_window_poll(window,300)==0&&
		(errors_chip=window_fake_accessibility_find(&window_mock,"Errors",WINDOW_ACCESSIBILITY_ROLE_BUTTON))&&
		window_fake_accessibility_find(&window_mock,"Refresh",WINDOW_ACCESSIBILITY_ROLE_BUTTON),
		"the filters and the bar's buttons are read by name");
	if(errors_chip){
		window_fake_accessibility_action(&window_mock,errors_chip->id,WINDOW_ACCESSIBILITY_ACTION_ACTIVATE,0);
		check(aux_lv_window_dispatch_input(window)==0&&ui.filter==LOG_VIEWER_FILTER_ERRORS&&
			lv_table_get_row_count(ui.table)==1&&lv_obj_has_state(ui.chips[LOG_VIEWER_FILTER_ERRORS],LV_STATE_CHECKED)&&
			!lv_obj_has_state(ui.chips[LOG_VIEWER_FILTER_ALL],LV_STATE_CHECKED),
			"the errors filter keeps only the error, its chip alone checked");
	}
	fd=open(TEST_LOG_PATH,O_WRONLY|O_APPEND);
	check(fd>=0&&write(fd,"\n[    4.000000]  ERROR: again\n",30)==30,"the log grows");
	if(fd>=0)(void)close(fd);
	check(log_viewer_ui_reload(&ui)==0&&lv_table_get_row_count(ui.table)==2,"refresh reads what the log gained");
	ui.path="/missing/log";
	check(log_viewer_ui_reload(&ui)<0&&strstr(lv_label_get_text(ui.status),"/missing/log"),
		"a log that cannot be read says so");
	log_viewer_ui_destroy(&ui);
	aux_lv_window_destroy(window);
	window_fake_fini(&window_mock);
	(void)unlink(TEST_LOG_PATH);
}

int main(void){
	(void)gui_i18n_set_locale("en");
	test_model();
	test_window();
	if(failures){
		printf("log-viewer selftest: %u failure(s)\n",failures);
		return 1;
	}
	puts("log-viewer selftest: all checks passed");
	return 0;
}
