/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"wm-private.h"
#include<errno.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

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
		"  -d, --display=INDEX   use /dev/windowINDEX (default: 0)\n"
		"  -s, --socket=PATH     listen on PATH (default: %s)\n"
		"  -m, --mode=MODE       auto, desktop, or mobile\n"
		"      --dpi=N           display DPI (default from prefs)\n"
		"      --nav=MODE        buttons or gestures\n"
		"      --cutout=X,Y,W,H  punch-hole cutout rectangle\n"
		"      --once            sync once and exit\n"
		"  -h, --help            display this help and exit\n",
		name,WM_SOCKET_DEFAULT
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

int main(int argc,char**argv){
	enum{
		WM_OPT_ONCE=256,
		WM_OPT_DPI,
		WM_OPT_NAV,
		WM_OPT_CUTOUT,
	};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"socket",required_argument,NULL,'s'},
		{"mode",required_argument,NULL,'m'},
		{"dpi",required_argument,NULL,WM_OPT_DPI},
		{"nav",required_argument,NULL,WM_OPT_NAV},
		{"cutout",required_argument,NULL,WM_OPT_CUTOUT},
		{"once",no_argument,NULL,WM_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	unsigned output=0,dpi=0;
	const char*socket_path=WM_SOCKET_DEFAULT;
	bool once=false,have_mode=false,have_nav=false,have_cutout=false;
	shell_prefs_mode mode=SHELL_PREFS_MODE_AUTO;
	shell_prefs_nav nav=SHELL_PREFS_NAV_BUTTONS;
	shell_prefs cutout_prefs;
	int option,result=1;
	shell_prefs_init(&cutout_prefs);
	while((option=getopt_long(argc,argv,"d:s:m:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(wm_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&output)<0){
			wm_usage(argv[0]);
			return 2;
		}
		break;
	case 's':
		if(!optarg[0]){wm_usage(argv[0]);return 2;}
		socket_path=optarg;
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
	case WM_OPT_ONCE:once=true;break;
	case 'h':wm_usage(argv[0]);return 0;
	default:wm_usage(argv[0]);return 2;
	}
	if(optind!=argc){wm_usage(argv[0]);return 2;}
	if(signal(SIGINT,wm_signal)==SIG_ERR||signal(SIGTERM,wm_signal)==SIG_ERR){
		fprintf(stderr,"window-manager: signal: %s\n",strerror(errno));
		return 1;
	}
	if(wm_state_open(&wm_main_state,output,socket_path,once)<0){
		fprintf(stderr,"window-manager: %s\n",strerror(errno));
		return 1;
	}
	if(have_mode)wm_main_state.prefs.mode=mode;
	if(have_nav)wm_main_state.prefs.nav=nav;
	if(dpi){
		wm_main_state.prefs.dpi=dpi;
		shell_prefs_set_ui_dpi(dpi);
	}
	if(have_cutout){
		wm_main_state.prefs.cutout_x=cutout_prefs.cutout_x;
		wm_main_state.prefs.cutout_y=cutout_prefs.cutout_y;
		wm_main_state.prefs.cutout_w=cutout_prefs.cutout_w;
		wm_main_state.prefs.cutout_h=cutout_prefs.cutout_h;
	}
	wm_state_apply_layout(&wm_main_state);
	/*
	 * One line on the console when the manager comes up. The session is
	 * otherwise silent, which leaves nothing to correlate against when a
	 * desktop problem has to be diagnosed from the serial log.
	 */
	fprintf(stderr,"window-manager: ready on output %u\n",output);
	if(once)result=0;
	else while(wm_main_state.running&&!wm_stopping){
		if(wm_state_step(&wm_main_state,-1)<0){
			if(errno==EINTR&&wm_stopping){
				result=0;
				break;
			}
			if(errno==EAGAIN)continue;
			fprintf(stderr,"window-manager: %s\n",strerror(errno));
			break;
		}
		result=0;
	}
	wm_state_close(&wm_main_state);
	return result;
}
