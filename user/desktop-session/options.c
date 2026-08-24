/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<unistd.h>

static int session_copy(char*destination,size_t capacity,const char*source){
	size_t length;
	if(!destination||!capacity||!source||!source[0]){errno=EINVAL;return -1;}
	length=strlen(source);
	if(length>=capacity){errno=ENAMETOOLONG;return -1;}
	memcpy(destination,source,length+1);
	return 0;
}

void desktop_session_options_init(desktop_session_options*options){
	if(!options)return;
	memset(options,0,sizeof(*options));
	memcpy(options->mode,"auto",sizeof("auto"));
	memcpy(options->theme,"dark",sizeof("dark"));
}

void desktop_session_options_usage(const char*name){
	printf(
		"Usage: %s [OPTIONS]\n"
		"Supervise the desktop shell and notification service.\n\n"
		"  -d, --display INDEX       pass a display index (repeatable)\n"
		"  -i, --input DEVICE        pass an input device (repeatable)\n"
		"  -m, --mode MODE           auto, desktop, or mobile\n"
		"  -t, --theme THEME         dark, light, or high-contrast\n"
		"  -n, --no-notifications    do not start notificationd\n"
		"      --once                stop after the desktop shell exits\n"
		"  -h, --help                display this help and exit\n"
		"      --                    end option processing\n",
		name?:"desktop-session"
	);
}

static int session_parse_display(
	desktop_session_options*options,const char*text
){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-'||
		options->display_count>=DESKTOP_SESSION_MAX_DISPLAYS){errno=EINVAL;return -1;}
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>=WINDOW_DEVICE_MAX){errno=EINVAL;return -1;}
	if(session_copy(
		options->displays[options->display_count],
		sizeof(options->displays[0]),text
	)<0)return -1;
	options->display_count++;
	return 0;
}

static int session_parse_input(
	desktop_session_options*options,const char*text
){
	if(options->input_count>=DESKTOP_SESSION_MAX_INPUTS){errno=EINVAL;return -1;}
	if(
		session_copy(
			options->inputs[options->input_count],
			sizeof(options->inputs[0]),text
		)<0)return -1;
	options->input_count++;
	return 0;
}

static int session_parse_mode(desktop_session_options*options,const char*text){
	if(!text||(
		strcmp(text,"auto")&&strcmp(text,"desktop")&&strcmp(text,"mobile")
	)){errno=EINVAL;return -1;}
	return session_copy(options->mode,sizeof(options->mode),text);
}

static int session_parse_theme(desktop_session_options*options,const char*text){
	if(!text||(
		strcmp(text,"dark")&&strcmp(text,"light")&&strcmp(text,"high-contrast")
	)){errno=EINVAL;return -1;}
	return session_copy(options->theme,sizeof(options->theme),text);
}

int desktop_session_options_parse(
	int argc,char**argv,desktop_session_options*options
){
	enum{
		desktop_session_opt_once=256,
		desktop_session_opt_no_notifications,
	};
	static const struct option long_options[]={
		{"display",required_argument,NULL,'d'},
		{"input",required_argument,NULL,'i'},
		{"mode",required_argument,NULL,'m'},
		{"theme",required_argument,NULL,'t'},
		{"no-notifications",no_argument,NULL,'n'},
		{"once",no_argument,NULL,desktop_session_opt_once},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	if(!options||argc<0||!argv){errno=EINVAL;return -1;}
	desktop_session_options_init(options);
	optind=1,optreset=1,opterr=0;
	while((option=getopt_long(argc,argv,"d:i:m:t:nh",long_options,NULL))!=-1)
		switch(option){
		case 'd':if(session_parse_display(options,optarg)<0)return -1;break;
		case 'i':if(session_parse_input(options,optarg)<0)return -1;break;
		case 'm':if(session_parse_mode(options,optarg)<0)return -1;break;
		case 't':if(session_parse_theme(options,optarg)<0)return -1;break;
		case 'n':options->no_notifications=true;break;
		case desktop_session_opt_once:options->once=true;break;
		case 'h':return 1;
		default:errno=EINVAL;return -1;
		}
	if(optind!=argc){errno=EINVAL;return -1;}
	return 0;
}
