/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<aux-log.h>
#include<errno.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static volatile int wm_stopping;
static wm_state wm_main_state;

static void wm_signal(int signal_number){
	(void)signal_number;
	wm_stopping=1;
}

static void wm_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Decoration-only window manager (title bar and border).\n\n"
		"  -d, --display=INDEX   use output INDEX (default: 0)\n"
		"  -p, --path=PATH       serve at PATH on the bus (default: %sINDEX)\n"
		"  -m, --mode=MODE       auto, desktop, mobile, watch, eink, or car\n"
		"      --watch-shape=SHAPE square or round\n"
		"      --watch-input=MODE touch, buttons, or mixed\n"
		"      --dpi=N           display DPI (default from prefs)\n"
		"      --nav=MODE        buttons or gestures\n"
		"      --cutout=X,Y,W,H  punch-hole cutout rectangle\n"
		"      --hinge=INDEX     bind this display to a hinge sensor\n"
		"      --hinge-gap=PX    height of its centered horizontal occlusion\n"
		"      --once            sync once and exit\n"
		"  -h, --help            display this help and exit\n",
		name,WM_BUS_PREFIX
	);
}

static int wm_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int wm_parse_cutout(shell_prefs*prefs,const char*text){
	long x,y,w,h;
	char*end;
	if(!prefs||!text)return -1;
	errno=0;
	x=strtol(text,&end,10);
	if(errno||end==text||*end!=',')return -1;
	y=strtol(end+1,&end,10);
	if(errno||*end!=',')return -1;
	w=strtol(end+1,&end,10);
	if(errno||*end!=','||w<0)return -1;
	h=strtol(end+1,&end,10);
	if(errno||*end||h<0)return -1;
	prefs->cutout_x=(int32_t)x;
	prefs->cutout_y=(int32_t)y;
	prefs->cutout_w=(uint32_t)w;
	prefs->cutout_h=(uint32_t)h;
	return 0;
}

int window_manager_main(int argc,char**argv){
	enum{
		WM_OPT_ONCE=256,
		WM_OPT_DPI,
		WM_OPT_NAV,
		WM_OPT_CUTOUT,
		WM_OPT_HINGE,
		WM_OPT_HINGE_GAP,
		WM_OPT_WATCH_SHAPE,
		WM_OPT_WATCH_INPUT,
		WM_OPT_SESSION_PID,
		WM_OPT_KIOSK_ARMED,
	};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"path",required_argument,NULL,'p'},
		{"mode",required_argument,NULL,'m'},
		{"dpi",required_argument,NULL,WM_OPT_DPI},
		{"nav",required_argument,NULL,WM_OPT_NAV},
		{"cutout",required_argument,NULL,WM_OPT_CUTOUT},
		{"watch-shape",required_argument,NULL,WM_OPT_WATCH_SHAPE},
		{"watch-input",required_argument,NULL,WM_OPT_WATCH_INPUT},
		{"hinge",required_argument,NULL,WM_OPT_HINGE},
		{"hinge-gap",required_argument,NULL,WM_OPT_HINGE_GAP},
		{"session-pid",required_argument,NULL,WM_OPT_SESSION_PID},
		{"once",no_argument,NULL,WM_OPT_ONCE},
		{"kiosk-armed",no_argument,NULL,WM_OPT_KIOSK_ARMED},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	unsigned output=0,dpi=0,hinge=0,gap=0,session=0;
	char hinge_path[64];
	bool have_hinge=false;
	const char*bus_path=NULL;
	bool once=false,have_mode=false,have_nav=false,have_cutout=false,kiosk=false;
	bool have_watch_shape=false,have_watch_input=false;
	shell_prefs_mode mode=SHELL_PREFS_MODE_AUTO;
	shell_prefs_nav nav=SHELL_PREFS_NAV_BUTTONS;
	gui_watch_shape watch_shape=GUI_WATCH_SHAPE_SQUARE;
	gui_watch_input watch_input=GUI_WATCH_INPUT_TOUCH;
	shell_prefs cutout_prefs;
	int option,result=1;
	shell_prefs_init(&cutout_prefs);
	while((option=getopt_long(argc,argv,"d:p:m:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(wm_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&output)<0){
			wm_usage(argv[0]);
			return 2;
		}
		break;
	case 'p':
		if(optarg[0]!='/'){wm_usage(argv[0]);return 2;}
		bus_path=optarg;
		break;
	case 'm':
		if(shell_prefs_parse_mode(optarg,&mode)<0){wm_usage(argv[0]);return 2;}
		have_mode=true;
		break;
	case WM_OPT_DPI:
		if(wm_parse_unsigned(optarg,480,&dpi)<0||dpi<72){wm_usage(argv[0]);return 2;}
		break;
	case WM_OPT_NAV:
		if(shell_prefs_parse_nav(optarg,&nav)<0){wm_usage(argv[0]);return 2;}
		have_nav=true;
		break;
	case WM_OPT_CUTOUT:
		if(wm_parse_cutout(&cutout_prefs,optarg)<0){wm_usage(argv[0]);return 2;}
		have_cutout=true;
		break;
	case WM_OPT_WATCH_SHAPE:
		if(!strcmp(optarg,"square"))watch_shape=GUI_WATCH_SHAPE_SQUARE;
		else if(!strcmp(optarg,"round"))watch_shape=GUI_WATCH_SHAPE_ROUND;
		else{wm_usage(argv[0]);return 2;}
		have_watch_shape=true;
		break;
	case WM_OPT_WATCH_INPUT:
		if(!strcmp(optarg,"touch"))watch_input=GUI_WATCH_INPUT_TOUCH;
		else if(!strcmp(optarg,"buttons"))watch_input=GUI_WATCH_INPUT_BUTTONS;
		else if(!strcmp(optarg,"mixed"))watch_input=GUI_WATCH_INPUT_MIXED;
		else{wm_usage(argv[0]);return 2;}
		have_watch_input=true;
		break;
	case WM_OPT_HINGE:
		if(wm_parse_unsigned(optarg,UINT32_MAX,&hinge)<0)return 2;
		have_hinge=true;
		break;
	case WM_OPT_HINGE_GAP:
		if(wm_parse_unsigned(optarg,INT32_MAX,&gap)<0)return 2;
		break;
	case WM_OPT_SESSION_PID:
		/* Only a delegated WM is told who supervises it; any other watches its parent. */
		if(getppid()!=1||wm_parse_unsigned(optarg,INT32_MAX,&session)<0||session<=1){wm_usage(argv[0]);return 2;}
		break;
	case WM_OPT_ONCE:once=true;break;
	case WM_OPT_KIOSK_ARMED:kiosk=true;break;
	case 'h':wm_usage(argv[0]);return 0;
	default:wm_usage(argv[0]);return 2;
	}
	if(optind!=argc||(gap&&!have_hinge)){wm_usage(argv[0]);return 2;}
	if(signal(SIGINT,wm_signal)==SIG_ERR||signal(SIGTERM,wm_signal)==SIG_ERR){
		aux_log(AUX_LOG_ERR,"window-manager","signal: %s",strerror(errno));
		return 1;
	}
	if(wm_state_open(&wm_main_state,output,bus_path,once,have_mode?&mode:NULL)<0){
		int error=errno;
		fprintf(stderr,"window-manager: open failed: %s (%d)\n",strerror(error),error);
		fprintf(stderr,"window-manager: output=%u bus=%s uid=%u gid=%u step=%s\n",
			output,bus_path?bus_path:"default",(unsigned)geteuid(),(unsigned)getegid(),
			wm_main_state.open_step?wm_main_state.open_step:"open");
		aux_log(AUX_LOG_ERR,"window-manager","%s: %s",
			wm_main_state.open_step?wm_main_state.open_step:"open",strerror(error));
		return 1;
	}
	if(session&&wm_trust_delegate(&wm_main_state,(pid_t)session)<0){
		aux_log(AUX_LOG_ERR,"window-manager","watch the session: %s",strerror(errno));
		wm_state_close(&wm_main_state);
		return 1;
	}
	if(have_nav)wm_main_state.prefs.nav=nav;
	if(have_watch_shape)wm_main_state.prefs.watch_shape=watch_shape;
	if(have_watch_input)wm_main_state.prefs.watch_input=watch_input;
	if(dpi){
		wm_main_state.configured_dpi=dpi;
		wm_main_state.prefs.dpi=dpi;
	}
	if(have_cutout){
		wm_main_state.prefs.cutout_x=cutout_prefs.cutout_x;
		wm_main_state.prefs.cutout_y=cutout_prefs.cutout_y;
		wm_main_state.prefs.cutout_w=cutout_prefs.cutout_w;
		wm_main_state.prefs.cutout_h=cutout_prefs.cutout_h;
	}
	wm_state_apply_layout(&wm_main_state);
	if(have_hinge){
		snprintf(hinge_path,sizeof(hinge_path),"/kernel/sensor/hinge-fold.%u",hinge);
		if(wm_state_bind_hinge(&wm_main_state,hinge_path,gap)<0){
			aux_log(AUX_LOG_ERR,"window-manager","bind hinge: %s",strerror(errno));
			wm_state_close(&wm_main_state);
			return 1;
		}
	}
	if(wm_gesture_apply_config(&wm_main_state)<0||
		wm_gesture_apply_regions(&wm_main_state)<0){
		aux_log(AUX_LOG_ERR,"window-manager","gesture policy: %s",strerror(errno));
		wm_state_close(&wm_main_state);
		return 1;
	}
	/* Nothing is served on an output of a kiosk before it is covered. */
	if(kiosk&&wm_kiosk_arm(&wm_main_state,false)<0){
		aux_log(AUX_LOG_ERR,"window-manager","cover the kiosk: %s",strerror(errno));
		wm_state_close(&wm_main_state);
		return 1;
	}
	/*
	 * Last, so that whoever waits for it finds the output claimed and the
	 * policy in place. Without it nobody could tell: the manager has failed to
	 * open, and whoever supervises it starts it again.
	 */
	if(wm_state_publish_ready(&wm_main_state)<0){
		aux_log(AUX_LOG_ERR,"window-manager","ready object: %s",strerror(errno));
		wm_state_close(&wm_main_state);
		return 1;
	}
	/*
	 * One line on the console when the manager comes up. The session is
	 * otherwise silent, which leaves nothing to correlate against when a
	 * desktop problem has to be diagnosed from the serial log.
	 */
	aux_log(AUX_LOG_INFO,"window-manager","ready on output %u",output);
	if(once)result=0;
	else while(wm_main_state.running&&!wm_stopping){
		if(wm_state_step(&wm_main_state,-1)<0){
			if(errno==EINTR&&wm_stopping){
				result=0;
				break;
			}
			if(errno==EAGAIN)continue;
			aux_log(AUX_LOG_ERR,"window-manager","%s",strerror(errno));
			break;
		}
		result=0;
	}
	wm_state_close(&wm_main_state);
	return result;
}
