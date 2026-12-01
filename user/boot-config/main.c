/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-config.h"
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static void usage(const char*name){
	printf("Usage: %s [--store FILE] [--display INDEX] [--once] [--help]\n",name);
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
		{"store",required_argument,NULL,'s'},
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	boot_config_app app={0};
	struct aux_lv_app_host host={
		.width=820,.height=560,.domain="boot-config",.title=N_("Boot Configuration"),
		.build=boot_config_build,.opaque=&app,
	};
	const char*store=NULL;
	int option,result;
	while((option=getopt_long(argc,argv,"s:d:h",options,NULL))!=-1)switch(option){
	case 's':store=optarg;break;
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
	if(optind!=argc||boot_config_init(&app,store)<0){
		fprintf(stderr,"boot-config: %s\n",strerror(errno));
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
	boot_config_destroy(&app);
	return result<0?1:result;
}
