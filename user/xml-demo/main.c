/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"demo.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define XML_DEMO_WIDTH 360U
#define XML_DEMO_HEIGHT 280U

static void xml_demo_usage(const char*name){
	printf("Usage: %s [OPTION]...\n"
		"Show a small XML, CSS, LVGL and script example.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",name);
}

static int xml_demo_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static enum aux_lv_app_back_result xml_demo_back(void*opaque){
	(void)opaque;
	return AUX_LV_APP_BACK_QUIT;
}

int main(int argc,char**argv){
	enum{XML_DEMO_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,XML_DEMO_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	xml_demo demo;
	struct aux_lv_app_host host={
		.domain="xml-demo",
		.title=N_("XML UI Demo"),
		.build=xml_demo_build,
		.tick=xml_demo_tick,
		.cleanup=xml_demo_cleanup,
		.back=xml_demo_back,
		.opaque=&demo,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	xml_demo_init(&demo);
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(xml_demo_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			xml_demo_usage(argv[0]);
			return 2;
		}
		break;
	case XML_DEMO_OPT_ONCE:host.once=true;break;
	case 'h':xml_demo_usage(argv[0]);return 0;
	default:xml_demo_usage(argv[0]);return 2;
	}
	if(optind!=argc){xml_demo_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=shell_prefs_scale(XML_DEMO_WIDTH,dpi);
	host.height=shell_prefs_scale(XML_DEMO_HEIGHT,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"xml-demo: %s\n",strerror(errno));
	return rc<0?1:rc;
}
