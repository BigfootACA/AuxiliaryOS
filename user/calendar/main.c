/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calendar-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static calendar_ui calendar_main;

static void calendar_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Show a month calendar.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int calendar_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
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
	enum{CALENDAR_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,CALENDAR_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="calendar",
		.title=N_("Calendar"),
		.build=calendar_ui_build,
		.event=calendar_ui_event,
		.opaque=&calendar_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(calendar_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			calendar_usage(argv[0]);
			return 2;
		}
		break;
	case CALENDAR_OPT_ONCE:host.once=true;break;
	case 'h':calendar_usage(argv[0]);return 0;
	default:calendar_usage(argv[0]);return 2;
	}
	if(optind!=argc){calendar_usage(argv[0]);return 2;}
	calendar_ui_init(&calendar_main,calendar_today());
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	/* A month and the chosen day under it, centred; a small output gets all of itself. */
	host.width=shell_prefs_scale(440U,dpi),host.height=shell_prefs_scale(560U,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	calendar_ui_destroy(&calendar_main);
	if(rc<0){
		fprintf(stderr,"calendar: %s\n",strerror(errno));
		return 1;
	}
	return rc;
}
