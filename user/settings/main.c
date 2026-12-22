/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include"services.h"
#include"backlight.h"
#include"../powerd/client.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

/* Window size at SHELL_PREFS_DPI_DEFAULT. */
#define SETTINGS_WINDOW_WIDTH 480U
#define SETTINGS_WINDOW_HEIGHT 560U

static void usage(const char*name){
	printf(
		"Usage: %s [--display INDEX] [--socket PATH] [--service-root PATH] [--once] [--help]\n",
		name
	);
}

#if defined(AUXILIARYOS_APP_E2E_TEST)
/*
 * powerd serves native policies only, so for the fixture it answers ENOENT once
 * it has admitted the caller. The fixture's own group then guards the write.
 */
static int settings_app_e2e_governor(settings_services*services){
	const settings_dvfs_policy*policy=&services->dvfs[0];
	ipcbus_result policies={0};
	ipcbus_value*value;
	int result,error=power_list(services->bus,services->power_root,false,&policies);
	if(error){errno=error;return -1;}
	ipcbus_result_release(services->bus,&policies);
	if(settings_services_set_governor(0,policy->governor)<0&&errno!=ENOENT)return -1;
	if(!(value=ipcbus_value_string(policy->governor)))return -1;
	result=ipcbus_write_property(services->bus,policy->path,"Governor",value);
	ipcbus_value_free(value);
	return result;
}

static int settings_app_e2e(void){
	settings_services*services;
	shell_prefs prefs,loaded;
	const char*backlight=getenv("AUXILIARYOS_APP_E2E_BACKLIGHT_DIR");
	bool prefs_available=false;
	settings_services_init();
	if(shell_prefs_load(&prefs,NULL)<0){
		if(errno!=ENOENT){fprintf(stderr,"settings app e2e: prefs load: %s\n",strerror(errno));goto fail;}
		shell_prefs_init(&prefs);
	}else prefs_available=true;
	settings_services_refresh_dvfs();
	services=settings_services_state();
	if(services->refresh_error){errno=services->refresh_error;fprintf(stderr,
		"settings app e2e: dvfs refresh: %s\n",strerror(errno));goto fail;}
	if(!services->dvfs_count){errno=ENOENT;fprintf(stderr,
		"settings app e2e: no DVFS fixture\n");goto fail;}
	if(settings_app_e2e_governor(services)<0){
		fprintf(stderr,"settings app e2e: governor: %s\n",
		strerror(errno));goto fail;}
	settings_services_refresh_log();
	if(services->refresh_error){errno=services->refresh_error;fprintf(stderr,
		"settings app e2e: log refresh: %s\n",strerror(errno));goto fail;}
	if(services->log_present&&settings_services_set_level(false,services->level)<0){
		fprintf(stderr,"settings app e2e: log level: %s\n",
		strerror(errno));goto fail;}
	if(settings_backlight_apply(backlight,prefs.brightness)<0){
		fprintf(stderr,"settings app e2e: brightness: %s\n",
		strerror(errno));goto fail;}
	if(prefs_available&&(
		shell_prefs_save(&prefs,NULL)<0||shell_prefs_load(&loaded,NULL)<0||
		loaded.brightness!=prefs.brightness||loaded.pointer_speed!=prefs.pointer_speed))goto fail;
	settings_services_destroy();
	return 0;
fail:
	fprintf(stderr,"settings app e2e: %s\n",strerror(errno?:EIO));
	settings_services_destroy();
	return 1;
}
#endif

static int parse_u(const char*text,unsigned max,unsigned*out){
	char*end;unsigned long v;
	if(!text||!*text||*text=='-')return -1;
	errno=0;v=strtoul(text,&end,10);
	if(errno||end==text||*end||v>max)return -1;
	*out=(unsigned)v;return 0;
}

static void settings_app_cleanup(void*opaque){
	(void)opaque;
	settings_ui_destroy();
}

int main(int argc,char**argv){
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E"))return settings_app_e2e();
#endif
	enum{OPT_ONCE=256};
	static const struct option opts[]={
		{"display",required_argument,NULL,'d'},
		{"socket",required_argument,NULL,'s'},
		{"service-root",required_argument,NULL,'r'},
		{"once",no_argument,NULL,OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.width=SETTINGS_WINDOW_WIDTH,.height=SETTINGS_WINDOW_HEIGHT,.domain="settings",.title=N_("Settings"),
		.application="settings",
		.build=settings_build,
		.event=settings_event,
		.cleanup=settings_app_cleanup,
		.back=settings_back_step,
	};
	settings_ui_config config={.backend=&settings_posix_backend};
	int opt,rc;
	while((opt=getopt_long(argc,argv,"d:s:r:h",opts,NULL))!=-1)switch(opt){
	case 'd':if(parse_u(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){usage(argv[0]);return 2;}break;
	case 's':if(!optarg[0]){usage(argv[0]);return 2;}config.socket_override=optarg;break;
	case 'r':if(settings_services_set_root(optarg)<0){usage(argv[0]);return 2;}break;
	case OPT_ONCE:host.once=true;break;
	case 'h':usage(argv[0]);return 0;
	default:usage(argv[0]);return 2;
	}
	if(optind!=argc){usage(argv[0]);return 2;}
	config.output=host.output;
	if(settings_ui_init(&config)<0){
		fprintf(stderr,"settings: %s\n",strerror(errno));
		return 2;
	}
	host.dpi=settings_ui_prefs()->dpi;
	{
		/* The base size grows with the density, within the output, and the window opens centred. */
		gui_window_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(SETTINGS_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(SETTINGS_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0){fprintf(stderr,"settings: %s\n",strerror(errno));return 1;}
	return rc;
}
