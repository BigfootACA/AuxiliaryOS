/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"settings-private.h"
#include<errno.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static settings_app settings_main_app;
static volatile int settings_stopping;

static void settings_signal(int signal_number){
	(void)signal_number;
	settings_stopping=1;
}

static void settings_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Open graphical system settings.\n\n"
		"  -d, --display=INDEX       use /dev/windowINDEX (default: 0)\n"
		"  -t, --theme=THEME         dark, light, or high-contrast\n"
		"  -D, --density=DENSITY     compact, desktop, or touch\n"
		"      --once                render once and exit\n"
		"  -h, --help                display this help and exit\n",
		name
	);
}

static int settings_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int settings_parse_theme(const char*text,settings_theme_mode*theme){
	if(!strcmp(text,"dark"))*theme=SETTINGS_THEME_DARK;
	else if(!strcmp(text,"light"))*theme=SETTINGS_THEME_LIGHT;
	else if(!strcmp(text,"high-contrast"))*theme=SETTINGS_THEME_HIGH_CONTRAST;
	else return -1;
	return 0;
}

static int settings_parse_density(const char*text,gui_theme_density*density){
	if(!strcmp(text,"compact"))*density=GUI_THEME_COMPACT;
	else if(!strcmp(text,"desktop"))*density=GUI_THEME_DESKTOP;
	else if(!strcmp(text,"touch"))*density=GUI_THEME_TOUCH;
	else return -1;
	return 0;
}

static int settings_parse_options(
	int argc,char**argv,settings_config*config,bool*once
){
	enum{SETTINGS_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"theme",required_argument,NULL,'t'},
		{"density",required_argument,NULL,'D'},
		{"once",no_argument,NULL,SETTINGS_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	while((option=getopt_long(argc,argv,"d:t:D:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(settings_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&config->output)<0)return -1;
		break;
	case 't':if(settings_parse_theme(optarg,&config->theme)<0)return -1;break;
	case 'D':if(settings_parse_density(optarg,&config->density)<0)return -1;break;
	case SETTINGS_OPT_ONCE:*once=true;break;
	case 'h':settings_usage(argv[0]);return 1;
	default:return -1;
	}
	return optind==argc?0:-1;
}

int main(int argc,char**argv){
	settings_config config={
		.theme=SETTINGS_THEME_DARK,
		.density=GUI_THEME_DESKTOP,
	};
	bool once=false;
	int parsed,result=1,saved=0;
	parsed=settings_parse_options(argc,argv,&config,&once);
	if(parsed>0)return 0;
	if(parsed<0){settings_usage(argv[0]);return 2;}
	if(signal(SIGINT,settings_signal)==SIG_ERR||signal(SIGTERM,settings_signal)==SIG_ERR){
		fprintf(stderr,"settings: signal: %s\n",strerror(errno));
		return 1;
	}
	if(settings_app_init(&settings_main_app,&config)<0||
		settings_app_open(&settings_main_app)<0){
		fprintf(stderr,"settings: %s\n",strerror(errno));
		return 1;
	}
	if(once)result=0;
	else while(settings_main_app.running){
		if(settings_stopping){settings_main_app.running=false;break;}
		parsed=settings_app_step(&settings_main_app,-1);
		if(parsed<0){saved=errno;break;}
		if(!parsed)break;
	}
	if(!once&&!saved)result=0;
	if(settings_app_destroy(&settings_main_app)<0&&!saved)saved=errno,result=1;
	if(saved)fprintf(stderr,"settings: %s\n",strerror(saved));
	return result;
}
