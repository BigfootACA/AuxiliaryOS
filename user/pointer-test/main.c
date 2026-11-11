/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"pointer-test-private.h"
#include"../app-title.h"
#include<gui/i18n.h>
#include<gui/desktop-entry.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static pointer_test_ui pointer_test_main;

static void pointer_test_cleanup(void*opaque){
	pointer_test_ui_destroy(opaque);
}

static void pointer_test_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Show pointer movement, buttons and coordinates.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int pointer_test_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

int main(int argc,char**argv){
	enum{POINTER_TEST_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,POINTER_TEST_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	user_app_title desktop_title={0};
	struct aux_lv_app_host host={
		.domain="pointer-test",
		.fullscreen=true,
		.build=pointer_test_ui_build,
		.event=pointer_test_ui_event,
		.cleanup=pointer_test_cleanup,
		.opaque=&pointer_test_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(pointer_test_parse_unsigned(
			optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output
		)<0){pointer_test_usage(argv[0]);return 2;}
		break;
	case POINTER_TEST_OPT_ONCE:host.once=true;break;
	case 'h':pointer_test_usage(argv[0]);return 0;
	default:pointer_test_usage(argv[0]);return 2;
	}
	if(optind!=argc){pointer_test_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(user_app_title_load(&desktop_title,
		"/usr/share/auxiliaryos/apps/pointer-test.desktop",
		gui_i18n_get_locale())<0)return 1;
	pointer_test_ui_init(&pointer_test_main);
	host.title=pointer_test_main.title=desktop_title.text;
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=caps.width?caps.width:1024U;
	host.height=caps.height?caps.height:768U;
	(void)dpi;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"pointer-test: %s\n",strerror(errno));
	pointer_test_ui_destroy(&pointer_test_main);
	user_app_title_free(&desktop_title);
	return rc<0?1:rc;
}
