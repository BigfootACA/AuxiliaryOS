/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<gui/i18n.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static system_monitor_app system_monitor_main_app;
static volatile int system_monitor_stopping;

static void system_monitor_signal(int signal_number){
	(void)signal_number;
	system_monitor_stopping=1;
}

static int system_monitor_wm_socket(unsigned output,char*path,size_t length){
	int written=output?snprintf(path,length,"%s.%u",WM_SOCKET_DEFAULT,output):
		snprintf(path,length,"%s",WM_SOCKET_DEFAULT);
	if(written<0||(size_t)written>=length){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static void system_monitor_sync_ime(
	const system_monitor_app*app,const char*socket_path,bool*visible
){
	bool requested=system_monitor_input_wants_ime(app);
	if(!visible||requested==*visible)return;
	if(requested)(void)gui_wm_client_ime_show(socket_path,app->window.info.id);
	else (void)gui_wm_client_ime_hide(socket_path);
	*visible=requested;
}

static void system_monitor_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Display CPU, memory, load, and process activity.\n\n"
		"  -d, --display=INDEX       use /dev/windowINDEX (default: 0)\n"
		"  -i, --interval=MSEC       refresh interval from %u to %u ms\n"
		"  -p, --paused              start with automatic refresh paused\n"
		"      --once                capture and render one snapshot, then exit\n"
		"  -h, --help                display this help and exit\n",
		name,SYSTEM_MONITOR_MIN_INTERVAL_MS,SYSTEM_MONITOR_MAX_INTERVAL_MS
	);
}

static int system_monitor_parse_unsigned(
	const char*text,unsigned minimum,unsigned maximum,unsigned*result
){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value<minimum||value>maximum){
		errno=EINVAL;
		return -1;
	}
	*result=(unsigned)value;
	return 0;
}

static int system_monitor_parse_options(
	int argc,char**argv,system_monitor_config*config,bool*paused,bool*once
){
	enum{SYSTEM_MONITOR_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"interval",required_argument,NULL,'i'},
		{"paused",no_argument,NULL,'p'},
		{"once",no_argument,NULL,SYSTEM_MONITOR_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	while((option=getopt_long(argc,argv,"d:i:ph",options,NULL))!=-1)switch(option){
	case 'd':
		if(system_monitor_parse_unsigned(
			optarg,0,WINDOW_OUTPUT_INDEX_MAX,&config->output
		)<0)return -1;
		break;
	case 'i':
		if(system_monitor_parse_unsigned(
			optarg,SYSTEM_MONITOR_MIN_INTERVAL_MS,
			SYSTEM_MONITOR_MAX_INTERVAL_MS,&config->interval_ms
		)<0)return -1;
		break;
	case 'p':*paused=true;break;
	case SYSTEM_MONITOR_OPT_ONCE:*once=true;break;
	case 'h':system_monitor_usage(argv[0]);return 1;
	default:return -1;
	}
	return optind==argc?0:-1;
}

int main(int argc,char**argv){
	system_monitor_config config={
		.interval_ms=SYSTEM_MONITOR_DEFAULT_INTERVAL_MS,
	};
	char wm_socket[sizeof(WM_SOCKET_DEFAULT)+16];
	bool paused=false,once=false,ime_visible=false;
	int parsed,result=1,saved=0;
	parsed=system_monitor_parse_options(argc,argv,&config,&paused,&once);
	if(parsed>0)return 0;
	if(parsed<0){system_monitor_usage(argv[0]);return 2;}
	if(system_monitor_wm_socket(config.output,wm_socket,sizeof(wm_socket))<0){
		fprintf(stderr,"system-monitor: %s\n",strerror(errno));
		return 1;
	}
	(void)gui_i18n_sync_prefs(NULL);
	if(signal(SIGINT,system_monitor_signal)==SIG_ERR||
		signal(SIGTERM,system_monitor_signal)==SIG_ERR){
		fprintf(stderr,"system-monitor: signal: %s\n",strerror(errno));
		return 1;
	}
	if(system_monitor_app_init(&system_monitor_main_app,&config)<0){
		fprintf(stderr,"system-monitor: %s\n",strerror(errno));
		return 1;
	}
	system_monitor_main_app.model.paused=paused;
	if(system_monitor_app_open(&system_monitor_main_app)<0){
		fprintf(stderr,"system-monitor: %s\n",strerror(errno));
		return 1;
	}
	system_monitor_sync_ime(&system_monitor_main_app,wm_socket,&ime_visible);
	if(once)result=0;
	else while(system_monitor_main_app.running){
		if(system_monitor_stopping){system_monitor_main_app.running=false;break;}
		parsed=system_monitor_app_step(&system_monitor_main_app,-1);
		system_monitor_sync_ime(&system_monitor_main_app,wm_socket,&ime_visible);
		if(parsed<0){saved=errno;break;}
		if(!parsed)break;
	}
	/* Closing the window from its frame answers ENODEV until the destroyed event is read. */
	if(saved==ENODEV)saved=0;
	if(!once&&!saved)result=0;
	if(ime_visible)(void)gui_wm_client_ime_hide(wm_socket);
	if(system_monitor_app_destroy(&system_monitor_main_app)<0&&!saved)
		saved=errno,result=1;
	if(saved)fprintf(stderr,"system-monitor: %s\n",strerror(saved));
	return result;
}
