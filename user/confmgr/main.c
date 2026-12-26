/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include"model.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define CONFMGR_WINDOW_WIDTH 560U
#define CONFMGR_WINDOW_HEIGHT 640U

/* The host calls this while the window still stands. */
static void confmgr_cleanup(void*opaque){
	(void)opaque;
	confmgr_ui_destroy();
}

static void usage(const char*name){
	printf("Usage: %s [--display INDEX] [--once] [--help]\n",name);
}

static int parse_unsigned(const char*text,unsigned maximum,unsigned*value){
	char*end;
	unsigned long number;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;number=strtoul(text,&end,10);
	if(errno||end==text||*end||number>maximum)return -1;
	*value=(unsigned)number;
	return 0;
}

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int confmgr_app_e2e(void){
	confmgr_model model={0};
	ipcbus_value*value=NULL;
	char*text=NULL;
	int bus=-1,result=-1;
	confmgr_model_init(&model);
	if((bus=ipcbus_create())<0)goto done;
	if(confmgr_model_load(&model,bus)<0)goto done;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell/theme",&value)<0)goto done;
	ipcbus_value_free(value);value=NULL;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,"/network/config",&value)<0)goto done;
	ipcbus_value_free(value);value=NULL;
	if(confmgr_model_export(&model,bus,"/desktop","json",&text)<0)goto done;
	result=0;
done:
	if(result<0)fprintf(stderr,"confmgr app e2e: %s\n",strerror(errno?:EIO));
	free(text);
	ipcbus_value_free(value);
	if(bus>=0)ipcbus_destroy(bus);
	confmgr_model_destroy(&model);
	return result<0?1:0;
}
#endif

int main(int argc,char**argv){
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E"))return confmgr_app_e2e();
#endif
	enum{OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.width=CONFMGR_WINDOW_WIDTH,.height=CONFMGR_WINDOW_HEIGHT,
		.domain="confmgr",.title=N_("Config Manager"),
		.build=confmgr_build,.event=confmgr_event,.present=confmgr_presented,
		.back=confmgr_back_step,
		.cleanup=confmgr_cleanup,
	};
	shell_prefs prefs;
	int option,result;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){usage(argv[0]);return 2;}
		break;
	case OPT_ONCE:host.once=true;break;
	case 'h':usage(argv[0]);return 0;
	default:usage(argv[0]);return 2;
	}
	if(optind!=argc){usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(confmgr_ui_init(host.output)<0){
		fprintf(stderr,"confmgr: %s\n",strerror(errno));
		return 1;
	}
	host.dpi=prefs.dpi;
	{
		gui_window_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(CONFMGR_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(CONFMGR_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	result=aux_lv_app_run(&host);
	confmgr_ui_destroy();
	if(result<0){fprintf(stderr,"confmgr: %s\n",strerror(errno));return 1;}
	return result;
}
