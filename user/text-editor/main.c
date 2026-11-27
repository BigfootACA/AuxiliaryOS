/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"text-editor-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>

/* Window size at SHELL_PREFS_DPI_DEFAULT. */
#define EDITOR_WINDOW_WIDTH 960U
#define EDITOR_WINDOW_HEIGHT 640U

static void editor_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [FILE]\n"
		"Edit a text file in a window.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int editor_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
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
	enum{OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="text-editor",
		.title=N_("Text Editor"),
		.application="text-editor",
		.build=editor_build,
		.event=editor_event,
	};
	shell_prefs prefs;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(editor_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){editor_usage(argv[0]);return 2;}
		break;
	case OPT_ONCE:host.once=true;break;
	case 'h':editor_usage(argv[0]);return 0;
	default:editor_usage(argv[0]);return 2;
	}
	if(argc-optind>1){editor_usage(argv[0]);return 2;}
	if(editor_ui_init(gui_text_editor_posix_backend(),NULL,host.output)<0){
		perror("text-editor");
		return 1;
	}
	if(editor_open_initial(optind<argc?argv[optind]:NULL)<0)
		text_editor_set_status(editor_model(),"Open failed",errno);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	{
		/* The base size grows with the density, within the output, and the window opens centred. */
		gui_window_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(EDITOR_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(EDITOR_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0)perror("text-editor");
	editor_ui_destroy();
	return rc<0?1:rc;
}
