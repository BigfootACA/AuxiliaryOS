/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>

/* Window size at SHELL_PREFS_DPI_DEFAULT. */
#define SYSMON_WINDOW_WIDTH 920U
#define SYSMON_WINDOW_HEIGHT 640U

static void sysmon_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Display CPU, memory, load, and process activity.\n\n"
		"  -d, --display=INDEX       use output INDEX (default: 0)\n"
		"  -i, --interval=MSEC       refresh interval from %u to %u ms\n"
		"  -p, --paused              start with automatic refresh paused\n"
		"      --once                capture and render one snapshot, then exit\n"
		"  -h, --help                display this help and exit\n",
		name,SYSTEM_MONITOR_MIN_INTERVAL_MS,SYSTEM_MONITOR_MAX_INTERVAL_MS
	);
}

static int sysmon_parse_unsigned(const char*text,unsigned minimum,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value<minimum||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

int main(int argc,char**argv){
	enum{SYSMON_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"interval",required_argument,NULL,'i'},
		{"paused",no_argument,NULL,'p'},
		{"once",no_argument,NULL,SYSMON_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="system-monitor",
		.title=N_("System Monitor"),
		.application="system-monitor",
		.build=sysmon_build,
		.event=sysmon_event,
	};
	system_monitor_model*model=sysmon_model();
	unsigned interval=SYSTEM_MONITOR_DEFAULT_INTERVAL_MS;
	bool paused=false;
	shell_prefs prefs;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:i:ph",options,NULL))!=-1)switch(option){
	case 'd':
		if(sysmon_parse_unsigned(optarg,0,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){sysmon_usage(argv[0]);return 2;}
		break;
	case 'i':
		if(sysmon_parse_unsigned(
			optarg,SYSTEM_MONITOR_MIN_INTERVAL_MS,SYSTEM_MONITOR_MAX_INTERVAL_MS,&interval
		)<0){sysmon_usage(argv[0]);return 2;}
		break;
	case 'p':paused=true;break;
	case SYSMON_OPT_ONCE:host.once=true;break;
	case 'h':sysmon_usage(argv[0]);return 0;
	default:sysmon_usage(argv[0]);return 2;
	}
	if(optind!=argc){sysmon_usage(argv[0]);return 2;}
	if(system_monitor_model_init(model,&system_monitor_proc_backend,NULL,interval)<0){
		perror("system-monitor");
		return 1;
	}
	model->paused=paused;
	if(system_monitor_model_refresh(model,true)<0&&!model->valid)
		perror("system-monitor: snapshot");
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	{
		/* The base size grows with the density, within the output, and the window opens centred. */
		gui_window_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(SYSMON_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(SYSMON_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0)perror("system-monitor");
	sysmon_teardown();
	system_monitor_model_destroy(model);
	return rc<0?1:rc;
}
