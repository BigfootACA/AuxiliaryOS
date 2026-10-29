/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<gui/i18n.h>
#include<aux-log.h>
#include<errno.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static notification_daemon notification_main_daemon;
static volatile int notification_main_stopping;

static void notification_main_signal(int signal_number){
	(void)signal_number;
	notification_main_stopping=1;
	notification_main_daemon.running=false;
}

static void notification_daemon_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Display notifications submitted over the IPC bus.\n\n"
		"  -d, --display=INDEX  default output INDEX (default: 0)\n"
		"  -p, --path=PATH      serve at PATH on the bus (default: %s)\n"
		"      --help           display this help and exit\n",
		name,NOTIFICATION_BUS_PATH
	);
}

static int notification_parse_output(const char*text,unsigned*output){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	*output=(unsigned)value;
	return 0;
}

static int notification_daemon_options(
	int argc,char**argv,notification_daemon_config*config
){
	enum{NOTIFICATION_OPT_HELP=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"path",required_argument,NULL,'p'},
		{"help",no_argument,NULL,NOTIFICATION_OPT_HELP},
		{NULL,0,NULL,0},
	};
	int option;
	while((option=getopt_long(argc,argv,"d:p:",options,NULL))!=-1)switch(option){
	case 'd':if(notification_parse_output(optarg,&config->default_output)<0)return -1;break;
	case 'p':if(optarg[0]!='/')return -1;config->path=optarg;break;
	case NOTIFICATION_OPT_HELP:notification_daemon_usage(argv[0]);return 1;
	default:return -1;
	}
	return optind==argc?0:-1;
}

int notificationd_main(int argc,char**argv){
	notification_daemon_config config={0};
	int parsed,result=1,saved=0;
	parsed=notification_daemon_options(argc,argv,&config);
	if(parsed>0)return 0;
	if(parsed<0){notification_daemon_usage(argv[0]);return 2;}
	gui_i18n_init("notification");
	if(signal(SIGINT,notification_main_signal)==SIG_ERR||
		signal(SIGTERM,notification_main_signal)==SIG_ERR||signal(SIGPIPE,SIG_IGN)==SIG_ERR){
		aux_log(AUX_LOG_ERR,"notificationd","signal: %s",strerror(errno));
		return 1;
	}
	if(notification_daemon_init(&notification_main_daemon,&config)<0||
		notification_daemon_open(&notification_main_daemon)<0){
		aux_log(AUX_LOG_ERR,"notificationd","%s",strerror(errno));
		return 1;
	}
	while(notification_main_daemon.running&&!notification_main_stopping){
		parsed=notification_daemon_step(&notification_main_daemon,-1);
		if(parsed<0){saved=errno;break;}
		if(!parsed)break;
	}
	if(!saved)result=0;
	if(notification_daemon_destroy(&notification_main_daemon)<0&&!saved)
		saved=errno,result=1;
	if(saved)aux_log(AUX_LOG_ERR,"notificationd","%s",strerror(saved));
	return result;
}
