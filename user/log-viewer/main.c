/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"log-viewer-private.h"
#include<aux-log.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>

static log_viewer_ui log_viewer_main;

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int log_viewer_app_e2e(int argc,char**argv){
	size_t per_page=0;
	int status=0;
	bool restart=argc==2&&!strcmp(argv[1],"--e2e-restart");
	if(restart){
		log_viewer_settings_load(&per_page);
		return per_page==256U?0:1;
	}
	if(log_viewer_settings_save(256U)<0)return 1;
	{
		pid_t child=fork();
		if(child==0){
			char*const args[]={(char*)argv[0],(char*)"--e2e-restart",NULL};
			execv(argv[0],args);_exit(127);
		}
		if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return 1;
	}
	return WEXITSTATUS(status);
}
#endif

static void log_viewer_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [FILE]\n"
		"Show the system log, or FILE.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int log_viewer_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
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
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E")){
		if(argc==2&&!strcmp(argv[1],"--e2e-restart"))return log_viewer_app_e2e(argc,argv);
		log_viewer_model model={0};
		int result=log_viewer_app_e2e(argc,argv);
		if(!result)result=log_viewer_model_load(&model,AUX_LOG_PATH);
		if(result<0)fprintf(stderr,"log-viewer app e2e: %s\n",strerror(errno));
		log_viewer_model_clear(&model);
		return result<0?1:0;
	}
#endif
	enum{LOG_VIEWER_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,LOG_VIEWER_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="log-viewer",
		.title=N_("Log Viewer"),
		.build=log_viewer_ui_build,
		.event=log_viewer_ui_event,
		.opaque=&log_viewer_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(log_viewer_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){
			log_viewer_usage(argv[0]);
			return 2;
		}
		break;
	case LOG_VIEWER_OPT_ONCE:host.once=true;break;
	case 'h':log_viewer_usage(argv[0]);return 0;
	default:log_viewer_usage(argv[0]);return 2;
	}
	if(argc-optind>1){log_viewer_usage(argv[0]);return 2;}
	log_viewer_ui_init(&log_viewer_main,optind<argc?argv[optind]:NULL);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	/* Wide enough for a kernel line, centred; a small output gets all of itself. */
	host.width=shell_prefs_scale(880U,dpi),host.height=shell_prefs_scale(600U,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"log-viewer: %s\n",strerror(errno));
	log_viewer_ui_destroy(&log_viewer_main);
	return rc<0?1:rc;
}
