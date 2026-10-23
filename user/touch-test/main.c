/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"touch-test-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static touch_test_ui touch_test_main;

static void touch_test_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Draw what touches and the mouse do, over the whole screen.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int touch_test_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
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
static enum aux_lv_app_back_result touch_test_back(void*opaque){
	(void)opaque;
	return AUX_LV_APP_BACK_QUIT;
}

int main(int argc,char**argv){
	enum{TOUCH_TEST_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,TOUCH_TEST_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="touch-test",
		.title=N_("Touch Test"),
		.fullscreen=true,
		.build=touch_test_ui_build,
		.event=touch_test_ui_event,
		.back=touch_test_back,
		.opaque=&touch_test_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(touch_test_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			touch_test_usage(argv[0]);
			return 2;
		}
		break;
	case TOUCH_TEST_OPT_ONCE:host.once=true;break;
	case 'h':touch_test_usage(argv[0]);return 0;
	default:touch_test_usage(argv[0]);return 2;
	}
	if(optind!=argc){touch_test_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	(void)aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	if(!caps.width||!caps.height){
		fprintf(stderr,"touch-test: output %u: %s\n",host.output,strerror(errno?errno:ENODEV));
		return 1;
	}
	host.width=caps.width,host.height=caps.height;
	if(touch_test_ui_init(&touch_test_main)<0){
		fprintf(stderr,"touch-test: %s\n",strerror(errno));
		return 1;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"touch-test: %s\n",strerror(errno));
	touch_test_ui_destroy(&touch_test_main);
	return rc<0?1:rc;
}
