/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"registry-editor.h"
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static void usage(const char*name){
	printf("Usage: %s [--hive FILE] [--display INDEX] [--once] [--help]\n",name);
}

static int parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0,value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

int main(int argc,char**argv){
	enum{OPT_ONCE=256};
	static const struct option options[]={
		{"hive",required_argument,NULL,'H'},
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	registry_editor_app app={0};
	struct aux_lv_app_host host={
		.width=820,.height=560,.domain="registry-editor",.title=N_("Registry Editor"),
		.build=registry_editor_build,.opaque=&app,
	};
	const char*hive=NULL;
	int option,result;
	while((option=getopt_long(argc,argv,"H:d:h",options,NULL))!=-1)switch(option){
	case 'H':hive=optarg;break;
	case 'd':
		if(parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			usage(argv[0]);
			return 2;
		}
		break;
	case OPT_ONCE:host.once=true;break;
	case 'h':usage(argv[0]);return 0;
	default:usage(argv[0]);return 2;
	}
	if(optind!=argc||registry_editor_init(&app,hive)<0){
		fprintf(stderr,"registry-editor: %s\n",strerror(errno));
		return 1;
	}
	{
		gui_window_caps caps;
		shell_prefs prefs;
		uint32_t dpi;
		shell_prefs_init(&prefs);
		(void)shell_prefs_load(&prefs,NULL);
		dpi=aux_lv_app_output_dpi(host.output,prefs.dpi,&caps);
		host.dpi=dpi;
		host.width=shell_prefs_scale(host.width,dpi);
		host.height=shell_prefs_scale(host.height,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	result=aux_lv_app_run(&host);
	registry_editor_destroy(&app);
	return result<0?1:result;
}
