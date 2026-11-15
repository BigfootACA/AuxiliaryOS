/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ramdisk-create-private.h"
#include"../app-title.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define RAMDISK_CREATE_WINDOW_WIDTH 680U
#define RAMDISK_CREATE_WINDOW_HEIGHT 520U

static ramdisk_create_ui ramdisk_create_main;

static void ramdisk_create_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [IMAGE]\n"
		"Create a ramdisk image for a boot item.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int ramdisk_create_parse_unsigned(const char*text,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>WINDOW_OUTPUT_INDEX_MAX)return -1;
	*result=(unsigned)value;
	return 0;
}

int main(int argc,char**argv){
	enum{RAMDISK_CREATE_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,RAMDISK_CREATE_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	user_app_title desktop_title={0};
	struct aux_lv_app_host host={
		.domain="ramdisk-create",
		.build=ramdisk_create_ui_build,
		.event=ramdisk_create_ui_event,
		.opaque=&ramdisk_create_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(ramdisk_create_parse_unsigned(optarg,&host.output)<0){
			ramdisk_create_usage(argv[0]);return 2;
		}
		break;
	case RAMDISK_CREATE_OPT_ONCE:host.once=true;break;
	case 'h':ramdisk_create_usage(argv[0]);return 0;
	default:ramdisk_create_usage(argv[0]);return 2;
	}
	if(argc-optind>1){ramdisk_create_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(user_app_title_load(&desktop_title,
		"/usr/share/auxiliaryos/apps/ramdisk-create.desktop",
		gui_i18n_get_locale())<0)return 1;
	ramdisk_create_ui_init(&ramdisk_create_main);
	if(optind<argc)ramdisk_create_main.initial_image=argv[optind];
	host.title=ramdisk_create_main.title=desktop_title.text;
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=shell_prefs_scale(RAMDISK_CREATE_WINDOW_WIDTH,dpi);
	host.height=shell_prefs_scale(RAMDISK_CREATE_WINDOW_HEIGHT,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"ramdisk-create: %s\n",strerror(errno));
	user_app_title_free(&desktop_title);
	return rc<0?1:rc;
}
