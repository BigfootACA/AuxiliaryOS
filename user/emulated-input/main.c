/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"emulated-input-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static emulated_input_client emulated_input_main;
static emulated_input_model emulated_input_keys;
static emulated_input_ui emulated_input_window;

static void emulated_input_cleanup(void*opaque){
	(void)opaque;
	emulated_input_ui_destroy(&emulated_input_window);
	emulated_input_client_close(&emulated_input_main);
}

static void emulated_input_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Inject keyboard events through the input service.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --device=PATH    use the input device at PATH\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int emulated_input_parse_unsigned(const char*text,unsigned maximum,
	unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static enum aux_lv_app_back_result emulated_input_back(void*opaque){
	(void)opaque;
	return AUX_LV_APP_BACK_QUIT;
}

int main(int argc,char**argv){
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E")){
		emulated_input_client client={.bus=-1};
		if(emulated_input_client_open(&client,NULL)<0){
			if(errno==ENODEV)return 0;
			fprintf(stderr,"emulated-input app e2e: %s\n",strerror(errno));
			return 1;
		}
		emulated_input_client_close(&client);
		return 0;
	}
#endif
	enum{EMULATED_INPUT_OPT_DEVICE=256,EMULATED_INPUT_OPT_ONCE};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"device",required_argument,NULL,EMULATED_INPUT_OPT_DEVICE},
		{"once",no_argument,NULL,EMULATED_INPUT_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*device=NULL;
	struct aux_lv_app_host host={
		.domain="emulated-input",
		.title=N_("Emulated Input"),
		.fullscreen=true,
		.no_keyboard_focus = true,
		.build=emulated_input_ui_build,
		.event=emulated_input_ui_event,
		.back=emulated_input_back,
		.cleanup=emulated_input_cleanup,
		.opaque=&emulated_input_window,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(emulated_input_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,
		   &host.output)<0){
			emulated_input_usage(argv[0]);
			return 2;
		}
		break;
	case EMULATED_INPUT_OPT_DEVICE:device=optarg;break;
	case EMULATED_INPUT_OPT_ONCE:host.once=true;break;
	case 'h':emulated_input_usage(argv[0]);return 0;
	default:emulated_input_usage(argv[0]);return 2;
	}
	if(optind!=argc){
		emulated_input_usage(argv[0]);
		return 2;
	}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	(void)aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	if(!caps.width||!caps.height){
		fprintf(stderr,"emulated-input: output %u: %s\n",host.output,
			strerror(errno?errno:ENODEV));
		return 1;
	}
	host.width=caps.width;
	host.height=caps.height;
	emulated_input_main.bus=-1;
	(void)emulated_input_client_open(&emulated_input_main,device);
	emulated_input_model_init(&emulated_input_keys,
		emulated_input_client_send,&emulated_input_main);
	emulated_input_ui_init(&emulated_input_window,&emulated_input_keys,
		emulated_input_main.opened,emulated_input_main.name,
		emulated_input_main.error);
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"emulated-input: %s\n",strerror(errno));
	return rc<0?1:rc;
}
