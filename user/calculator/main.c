/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"calculator-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static calculator_ui calculator_main;

static void calculator_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Open a graphical calculator.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --fullscreen     show over the whole output\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int calculator_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

/* The limits and margins are lengths at SHELL_PREFS_DPI_DEFAULT, scaled to dpi. */
static void calculator_choose_size(
	const gui_window_caps*caps,shell_prefs*prefs,uint32_t dpi,
	uint32_t*width,uint32_t*height,int64_t*x,int64_t*y
){
	uint32_t status_h=0,nav_h=0,work_w,work_h;
	uint32_t margin=shell_prefs_scale(24U,dpi),gap=shell_prefs_scale(16U,dpi);
	uint32_t wide=shell_prefs_scale(40U,dpi);
	shell_prefs_safe_area(prefs,caps->width,caps->height,0,&status_h,&nav_h);
	work_w=caps->width>margin?caps->width-margin:caps->width;
	work_h=caps->height>status_h+nav_h+gap?
		caps->height-status_h-nav_h-gap:caps->height;
	if(work_w>shell_prefs_scale(400U,dpi))work_w=shell_prefs_scale(400U,dpi);
	if(work_h>shell_prefs_scale(600U,dpi))work_h=shell_prefs_scale(600U,dpi);
	if(work_w<shell_prefs_scale(240U,dpi))work_w=caps->width>wide?caps->width-wide:caps->width;
	if(work_h<shell_prefs_scale(320U,dpi))work_h=caps->height>status_h+nav_h?
		caps->height-status_h-nav_h:caps->height;
	*width=work_w;
	*height=work_h;
	*x=(int64_t)((caps->width-work_w)/2U);
	/* Centred in the room between the status and navigation areas, not pinned under the top one. */
	{
		uint32_t room=caps->height>status_h+nav_h?caps->height-status_h-nav_h:caps->height;
		*y=(int64_t)status_h+(room>work_h?(int64_t)(room-work_h)/2:(int64_t)shell_prefs_scale(8U,dpi));
	}
}

int main(int argc,char**argv){
	enum{CALCULATOR_OPT_FULLSCREEN=256,CALCULATOR_OPT_ONCE};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"fullscreen",no_argument,NULL,CALCULATOR_OPT_FULLSCREEN},
		{"once",no_argument,NULL,CALCULATOR_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.width=360,.height=480,.domain="calculator",.title=N_("Calculator"),
		.application="calculator",
		.build=calculator_ui_build,
		.event=calculator_ui_event,
		.opaque=&calculator_main,
	};
	int option,rc;
	gui_window_caps caps;
	shell_prefs prefs;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(calculator_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			calculator_usage(argv[0]);
			return 2;
		}
		break;
	case CALCULATOR_OPT_FULLSCREEN:host.fullscreen=true;break;
	case CALCULATOR_OPT_ONCE:host.once=true;break;
	case 'h':calculator_usage(argv[0]);return 0;
	default:calculator_usage(argv[0]);return 2;
	}
	if(optind!=argc){calculator_usage(argv[0]);return 2;}
	calculator_ui_init(&calculator_main);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	{
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		if(caps.width&&caps.height)
			calculator_choose_size(&caps,&prefs,dpi,&host.width,&host.height,&host.x,&host.y);
	}
	rc=aux_lv_app_run(&host);
	if(rc<0){
		int saved=errno;
		calculator_ui_destroy(&calculator_main);
		fprintf(stderr,"calculator: %s\n",strerror(saved));
		return 1;
	}
	calculator_ui_destroy(&calculator_main);
	return rc;
}
