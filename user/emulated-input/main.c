/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"emulated-input-private.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<ipcbus.h>
#include<limits.h>
#include<unistd.h>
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
		"      --device=PATH    use the input device at PATH (keyboard, or touch\n"
		"                       device for --tap and --swipe)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n\n"
		"Drive a touchscreen through the running service (root only). Coordinates\n"
		"are in the device's own axis units; --list-touch shows them.\n\n"
		"      --tap=X,Y                  tap at X,Y\n"
		"      --swipe=X1,Y1,X2,Y2[,MS]   swipe over MS milliseconds (default 300,\n"
		"                                 16 to 10000)\n"
		"      --list-touch               list touch devices and their ranges\n"
		"      --wait=SECONDS             wait up to SECONDS for the service, which\n"
		"                                 `esysctl start emulated-input` only queues\n\n"
		"      --keyboard-service         serve keyboards to applications, without a\n"
		"                                 window; esysmgr runs this\n",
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

/* The bus esysmgr made for the path this unit owns, else -1. */
static int emulated_input_service_bus(void){
	const char*text=getenv("ESYSMGR_BUS_FD");
	char*end;
	long value;
	int bus;
	if(!text||!text[0])return -1;
	errno=0;
	value=strtol(text,&end,10);
	if(errno||*end||value<0||value>INT_MAX)return -1;
	bus=ipcbus_import((int)value);
	if(bus>=0)close((int)value);
	return bus;
}

/*
 * Tells esysmgr the service is up: its path is claimed and its window shown.
 * Until then a start has not finished, and a script that follows it must not
 * run; a touch device appearing while the window is still being made would
 * collide with the compositor and end the service.
 */
static void emulated_input_signal_ready(void){
	static bool sent;
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	long value;
	if(sent)return;
	sent=true;
	if(!text||!text[0])return;
	errno=0;
	value=strtol(text,&end,10);
	if(errno||*end||value<0||value>INT_MAX)return;
	if(write((int)value,"OK\n",3)!=3)
		fprintf(stderr,"emulated-input: ready: %s\n",strerror(errno));
	close((int)value);
}

static void emulated_input_presented(uint64_t frame,void*opaque){
	(void)frame;(void)opaque;
	emulated_input_signal_ready();
}

/* A run whose window is never mapped has no frame; the loop turn is the sign. */
static int emulated_input_tick(void*opaque){
	(void)opaque;
	emulated_input_signal_ready();
	return 0;
}

static void emulated_input_show_touch(void*opaque,const char*path,
	const char*name,const emulated_input_touch_caps*caps){
	(void)opaque;
	printf("%s  %s  %s  x %d..%d  y %d..%d%s\n",path,name,
		caps->multitouch?"multitouch":"single-touch",caps->x_min,caps->x_max,
		caps->y_min,caps->y_max,caps->has_touch_key?"  BTN_TOUCH":"");
}

/* The command line side of scripted touch; returns the exit status. */
static int emulated_input_touch_command(const char*tap,const char*swipe,
	bool list,const char*device,unsigned wait_ms){
	emulated_input_gesture_request request={.device=device,.swipe=swipe!=NULL,
		.wait_ms=wait_ms};
	char message[128];
	if(list){
		if(emulated_input_list_touch(emulated_input_show_touch,NULL,false)<0){
			fprintf(stderr,"emulated-input: list touch devices: %s\n",
				strerror(errno));
			return 1;
		}
		return 0;
	}
	if(swipe&&emulated_input_parse_swipe(swipe,&request.x1,&request.y1,
	   &request.x2,&request.y2,&request.ms)<0){
		fprintf(stderr,"emulated-input: --swipe wants X1,Y1,X2,Y2[,MS] with MS "
			"from %u to %u\n",EMULATED_INPUT_FRAME_MS,EMULATED_INPUT_SWIPE_MAX_MS);
		return 2;
	}
	if(tap&&emulated_input_parse_tap(tap,&request.x1,&request.y1)<0){
		fprintf(stderr,"emulated-input: --tap wants X,Y\n");
		return 2;
	}
	if(emulated_input_gesture_call(&request,message,sizeof(message))<0){
		int error=errno;
		if(error==ENOENT){
			fprintf(stderr,"emulated-input: the emulated-input service is not "
				"running; start it with: esysctl start emulated-input, "
				"which only queues it, and retry with --wait=SECONDS\n");
			return 1;
		}
		fprintf(stderr,"emulated-input: %s: %s\n",swipe?"swipe":"tap",
			message[0]?message:strerror(error));
		if(error==EACCES)fprintf(stderr,"emulated-input: only root with the admin "
			"role, which the root shells of the console, ssh and adb root hold, "
			"may do this\n");
		return 1;
	}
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
	enum{
		EMULATED_INPUT_OPT_DEVICE=256,
		EMULATED_INPUT_OPT_ONCE,
		EMULATED_INPUT_OPT_TAP,
		EMULATED_INPUT_OPT_SWIPE,
		EMULATED_INPUT_OPT_LIST_TOUCH,
		EMULATED_INPUT_OPT_WAIT,
		EMULATED_INPUT_OPT_KEYBOARD_SERVICE,
	};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"device",required_argument,NULL,EMULATED_INPUT_OPT_DEVICE},
		{"once",no_argument,NULL,EMULATED_INPUT_OPT_ONCE},
		{"tap",required_argument,NULL,EMULATED_INPUT_OPT_TAP},
		{"swipe",required_argument,NULL,EMULATED_INPUT_OPT_SWIPE},
		{"list-touch",no_argument,NULL,EMULATED_INPUT_OPT_LIST_TOUCH},
		{"wait",required_argument,NULL,EMULATED_INPUT_OPT_WAIT},
		{"keyboard-service",no_argument,NULL,EMULATED_INPUT_OPT_KEYBOARD_SERVICE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*device=NULL,*tap=NULL,*swipe=NULL;
	bool list_touch=false,display_given=false;
	unsigned wait_seconds=0;
	bool wait_given=false;
	struct aux_lv_app_host host={
		.domain="emulated-input",
		.title=N_("Emulated Input"),
		.fullscreen = false,
		.no_keyboard_focus = true,
		.build=emulated_input_ui_build,
		.event=emulated_input_ui_event,
		.back=emulated_input_back,
		.cleanup=emulated_input_cleanup,
		.present=emulated_input_presented,
		.tick=emulated_input_tick,.tick_on_event=true,
		.opaque=&emulated_input_window,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		display_given=true;
		if(emulated_input_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,
		   &host.output)<0){
			emulated_input_usage(argv[0]);
			return 2;
		}
		break;
	case EMULATED_INPUT_OPT_DEVICE:device=optarg;break;
	case EMULATED_INPUT_OPT_ONCE:host.once=true;display_given=true;break;
	case EMULATED_INPUT_OPT_TAP:tap=optarg;break;
	case EMULATED_INPUT_OPT_SWIPE:swipe=optarg;break;
	case EMULATED_INPUT_OPT_LIST_TOUCH:list_touch=true;break;
	case EMULATED_INPUT_OPT_WAIT:
		if(emulated_input_parse_unsigned(optarg,60,&wait_seconds)<0){
			emulated_input_usage(argv[0]);
			return 2;
		}
		wait_given=true;
		break;
	case EMULATED_INPUT_OPT_KEYBOARD_SERVICE:
		if(argc!=2){
			emulated_input_usage(argv[0]);
			return 2;
		}
		(void)emulated_input_keyboard_serve(EMULATED_INPUT_KEYBOARD_PATH,
			emulated_input_service_bus(),emulated_input_signal_ready);
		fprintf(stderr,"emulated-input: keyboard service: %s\n",strerror(errno));
		return 1;
	case 'h':emulated_input_usage(argv[0]);return 0;
	default:emulated_input_usage(argv[0]);return 2;
	}
	if(optind!=argc){
		emulated_input_usage(argv[0]);
		return 2;
	}
	if(wait_given&&!tap&&!swipe){
		emulated_input_usage(argv[0]);
		return 2;
	}
	if(tap||swipe||list_touch){
		/* One touch command at a time, and none of the keyboard window's options. */
		if(!!tap+!!swipe+list_touch!=1||display_given||(list_touch&&device)){
			emulated_input_usage(argv[0]);
			return 2;
		}
		return emulated_input_touch_command(tap,swipe,list_touch,device,
			wait_seconds*1000U);
	}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	uint32_t dpi = aux_lv_app_output_dpi(host.output, host.dpi, &caps);

	if(!caps.width||!caps.height){
		fprintf(stderr,"emulated-input: output %u: %s\n",host.output,
			strerror(errno?errno:ENODEV));
		return 1;
	}
	host.width = shell_prefs_scale(540U, dpi);
	host.height = shell_prefs_scale(680U, dpi);
	if (host.width > caps.width)
		host.width = caps.width;
	if (host.height > caps.height)
		host.height = caps.height;
	host.x = (int64_t)(caps.width - host.width) / 2;
	host.y = (int64_t)(caps.height - host.height) / 2;
	emulated_input_main.bus=-1;
	(void)emulated_input_client_open(&emulated_input_main,device);
	emulated_input_model_init(&emulated_input_keys,
		emulated_input_client_send,&emulated_input_main);
	emulated_input_ui_init(&emulated_input_window,&emulated_input_keys,
		emulated_input_main.opened,emulated_input_main.name,
		emulated_input_main.error);
	if(emulated_input_gesture_server_start(EMULATED_INPUT_GESTURE_PATH,
	   emulated_input_service_bus())<0)
		fprintf(stderr,"emulated-input: touch scripting is off: %s\n",
			strerror(errno));
	rc=aux_lv_app_run(&host);
	emulated_input_gesture_server_stop();
	if(rc<0)fprintf(stderr,"emulated-input: %s\n",strerror(errno));
	return rc<0?1:rc;
}
