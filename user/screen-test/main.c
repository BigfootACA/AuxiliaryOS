/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"screen-test-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static screen_test_ui screen_test_main;

static void screen_test_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Fill the screen with colours and patterns, one after another.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int screen_test_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

/* A full-screen tool: Back leaves it. */
static enum aux_lv_app_back_result screen_test_back(void*opaque){
	(void)opaque;
	return AUX_LV_APP_BACK_QUIT;
}

int main(int argc,char**argv){
	enum{SCREEN_TEST_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,SCREEN_TEST_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="screen-test",
		.title=N_("Screen Test"),
		.fullscreen=true,
		.build=screen_test_ui_build,
		.event=screen_test_ui_event,
		.back=screen_test_back,
		.opaque=&screen_test_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(screen_test_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			screen_test_usage(argv[0]);
			return 2;
		}
		break;
	case SCREEN_TEST_OPT_ONCE:host.once=true;break;
	case 'h':screen_test_usage(argv[0]);return 0;
	default:screen_test_usage(argv[0]);return 2;
	}
	if(optind!=argc){screen_test_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	(void)aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	if(!caps.width||!caps.height){
		fprintf(stderr,"screen-test: output %u: %s\n",host.output,strerror(errno?errno:ENODEV));
		return 1;
	}
	host.width=caps.width,host.height=caps.height;
	screen_test_ui_init(&screen_test_main);
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"screen-test: %s\n",strerror(errno));
	return rc<0?1:rc;
}
