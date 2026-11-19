/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"abootimg-private.h"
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
#include<unistd.h>

static abootimg_ui abootimg_main;

static void abootimg_cleanup(void*opaque){
	abootimg_ui_destroy(opaque);
}

static void abootimg_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [IMAGE]\n"
		"Create, update and extract Android boot images.\n\n"
		"  unpack IMAGE DIR     extract modern boot/vendor_boot sections\n"
		"  repack DIR IMAGE     assemble modern boot/vendor_boot sections\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int abootimg_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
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
	enum{ABOOTIMG_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,ABOOTIMG_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	user_app_title desktop_title={0};
	struct aux_lv_app_host host={
		.domain="abootimg",
		.build=abootimg_ui_build,
		.event=abootimg_ui_event,
		.cleanup=abootimg_cleanup,
		.opaque=&abootimg_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	if (argc == 4 && (!strcmp(argv[1], "unpack") || !strcmp(argv[1], "repack"))) {
		rc = geteuid() != 0 ? EPERM : !strcmp(argv[1], "unpack") ?
			abootimg_modern_unpack(argv[2], argv[3]) :
			abootimg_modern_repack(argv[2], argv[3]);
		if (rc)
			fprintf(stderr, "abootimg: %s\n", strerror(rc));
		return rc?1:0;
	}
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(abootimg_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			abootimg_usage(argv[0]);
			return 2;
		}
		break;
	case ABOOTIMG_OPT_ONCE:host.once=true;break;
	case 'h':abootimg_usage(argv[0]);return 0;
	default:abootimg_usage(argv[0]);return 2;
	}
	if(argc-optind>1){abootimg_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(user_app_title_load(&desktop_title,
		"/usr/share/auxiliaryos/apps/abootimg.desktop",
		gui_i18n_get_locale())<0)return 1;
	abootimg_ui_init(&abootimg_main);
	if(optind<argc)abootimg_main.initial_path=argv[optind];
	host.title=abootimg_main.title=desktop_title.text;
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=shell_prefs_scale(880U,dpi),host.height=shell_prefs_scale(640U,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"abootimg: %s\n",strerror(errno));
	abootimg_ui_destroy(&abootimg_main);
	user_app_title_free(&desktop_title);
	return rc<0?1:rc;
}
