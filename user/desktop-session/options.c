/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"session.h"
#include<gui/shell-prefs.h>
#include<aux-log.h>
#include<errno.h>
#include<getopt.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/window.h>
#include<unistd.h>

#define DESKTOP_SESSION_INPUT_INITIAL_CAPACITY 8U

void desktop_session_check_bootmenu(desktop_session_options*options,const char*path){
	if(!options->bootmenu||!access(path,R_OK))return;
	aux_log(AUX_LOG_ERR,"desktop-session","boot menu app %s unavailable: %s; starting desktop",
		path,strerror(errno));
	options->bootmenu=false;
}

static int session_copy(char*destination,size_t capacity,const char*source){
	size_t length;
	if(!destination||!capacity||!source||!source[0]){errno=EINVAL;return -1;}
	length=strlen(source);
	if(length>=capacity){errno=ENAMETOOLONG;return -1;}
	memcpy(destination,source,length+1);
	return 0;
}

void desktop_session_options_init(desktop_session_options*options){
	if(!options)return;
	memset(options,0,sizeof(*options));
	memcpy(options->mode,"auto",sizeof("auto"));
	memcpy(options->watch_shape,"square",sizeof("square"));
	memcpy(options->watch_input,"touch",sizeof("touch"));
	memcpy(options->theme,"dark",sizeof("dark"));
	memcpy(options->nav,"buttons",sizeof("buttons"));
	/* No dpi by default: each display's shell and manager use the density it reports. */
}

void desktop_session_options_destroy(desktop_session_options*options){
	if(!options)return;
	if(options->inputs)for(size_t index=0;index<options->input_count;index++)
		free(options->inputs[index].path);
	free(options->displays);
	free(options->inputs);
	memset(options,0,sizeof(*options));
}

void desktop_session_options_usage(const char*name){
	printf(
		"Usage: %s [OPTIONS]\n"
		"Supervise the desktop shell, notification, and assistive services.\n\n"
		"  -d, --display INDEX[:MODE] select an output and optional shell mode (repeatable);\n"
		"                            otherwise discover the outputs\n"
		"  -i, --input DEVICE        pass an input device (repeatable)\n"
		"      --input-display DISPLAY:DEVICE\n"
		"                            bind an input device to one display\n"
		"      --touchpad-output DISPLAY\n"
		"                            route the primary screen touchpad to DISPLAY\n"
		"  -m, --mode MODE           default for untyped outputs: auto, desktop, mobile, handheld, tablet, eink, watch, or car\n"
		"      --watch-shape SHAPE   square or round\n"
		"      --watch-input INPUT   touch, buttons, or mixed\n"
		"  -t, --theme THEME         dark, light, or high-contrast\n"
		"      --nav MODE            buttons or gestures\n"
		"      --dpi N               LVGL display DPI (default: reported by each display)\n"
		"      --cutout X,Y,W,H      punch-hole cutout rectangle\n"
		"      --hinge-display DISPLAY:SENSOR[:GAP]   bind a hinge and its gap in pixels\n"
		"      --kiosk PROGRAM       start one protected fullscreen program\n"
		"      --bootmenu-default ID default startup-menu entry\n"
		"      --bootmenu-timeout SEC startup-menu timeout (-1 waits)\n"
		"      --exercise-launcher   exercise mobile launcher input through the WM\n"
		"  -n, --no-notifications    do not start notificationd\n"
		"      --no-assistive        do not start assistive\n"
		"      --no-image-daemon     do not start imaged; programs decode their own images\n"
		"      --exercise-handheld   exercise the handheld shell before it exits\n"
		"      --bootmenu            show the boot menu on the first display before the shells\n"
		"      --once                stop after the desktop shell exits\n"
		"  -h, --help                display this help and exit\n"
		"      --                    end option processing\n",
		name?:"desktop-session"
	);
}

static int session_parse_display(
	desktop_session_options*options,const char*text
){
	char index[DESKTOP_SESSION_DISPLAY_TEXT_MAX];
	char*end;
	const char*mode=NULL;
	shell_prefs_mode parsed;
	unsigned long value;
	if(!text||*text<'0'||*text>'9'){errno=EINVAL;return -1;}
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||value>WINDOW_OUTPUT_INDEX_MAX||(*end&&*end!=':')){errno=EINVAL;return -1;}
	if((size_t)(end-text)>=sizeof(index)){errno=ENAMETOOLONG;return -1;}
	if(*end){
		if(shell_prefs_parse_mode(end+1,&parsed)<0)return -1;
		mode=shell_prefs_mode_name(parsed);
	}
	memcpy(index,text,end-text);
	index[end-text]=0;
	if(desktop_session_display_add(options,index,(unsigned)value)<0)return -1;
	options->displays[options->display_count-1U].mode=mode;
	options->displays[options->display_count-1U].selection=mode;
	return 0;
}

static int session_parse_input(
	desktop_session_options*options,const char*text
){
	desktop_session_input*inputs;
	size_t capacity;
	char*path;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	if(options->input_count==SIZE_MAX){errno=EOVERFLOW;return -1;}
	if(options->input_count==options->input_capacity){
		capacity=options->input_capacity?:DESKTOP_SESSION_INPUT_INITIAL_CAPACITY;
		if(capacity<=options->input_count){
			if(capacity>SIZE_MAX/2U){errno=EOVERFLOW;return -1;}
			capacity*=2U;
		}
		if(capacity>SIZE_MAX/sizeof(*inputs)){errno=EOVERFLOW;return -1;}
		inputs=realloc(options->inputs,capacity*sizeof(*inputs));
		if(!inputs)return -1;
		options->inputs=inputs,options->input_capacity=capacity;
	}
	options->inputs[options->input_count]=(desktop_session_input){0};
	if(!(path=strdup(text)))return -1;
	options->inputs[options->input_count].path=path;
	options->input_count++;
	return 0;
}

static int session_parse_input_display(
	desktop_session_options*options,const char*text
){
	const char*colon;
	char*end;
	unsigned long value;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	colon=strchr(text,':');
	if(!colon||colon==text||!colon[1]||colon[1]=='-'){errno=EINVAL;return -1;}
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end!=colon||value>WINDOW_OUTPUT_INDEX_MAX){errno=EINVAL;return -1;}
	if(session_parse_input(options,text)<0)return -1;
	options->inputs[options->input_count-1U].display_bound=true;
	options->inputs[options->input_count-1U].display_id=(unsigned)value;
	return 0;
}

static int session_parse_mode(desktop_session_options*options,const char*text){
	shell_prefs_mode mode;
	if(shell_prefs_parse_mode(text,&mode)<0)return -1;
	if(session_copy(options->mode,sizeof(options->mode),text)<0)return -1;
	options->mode_explicit=true;
	return 0;
}

static int session_parse_watch_shape(desktop_session_options*options,const char*text){
	if(!text||(strcmp(text,"square")&&strcmp(text,"round"))){errno=EINVAL;return -1;}
	if(session_copy(options->watch_shape,sizeof(options->watch_shape),text)<0)return -1;
	options->watch_shape_explicit=true;
	return 0;
}

static int session_parse_watch_input(desktop_session_options*options,const char*text){
	if(!text||(strcmp(text,"touch")&&strcmp(text,"buttons")&&strcmp(text,"mixed"))){errno=EINVAL;return -1;}
	if(session_copy(options->watch_input,sizeof(options->watch_input),text)<0)return -1;
	options->watch_input_explicit=true;
	return 0;
}

static int session_parse_theme(desktop_session_options*options,const char*text){
	if(!text||(
		strcmp(text,"dark")&&strcmp(text,"light")&&strcmp(text,"high-contrast")
	)){errno=EINVAL;return -1;}
	return session_copy(options->theme,sizeof(options->theme),text);
}

static int session_parse_nav(desktop_session_options*options,const char*text){
	if(!text||(strcmp(text,"buttons")&&strcmp(text,"gestures"))){
		errno=EINVAL;
		return -1;
	}
	return session_copy(options->nav,sizeof(options->nav),text);
}

static int session_parse_dpi(desktop_session_options*options,const char*text){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value<72||value>480){errno=EINVAL;return -1;}
	return session_copy(options->dpi,sizeof(options->dpi),text);
}

static int session_parse_cutout(desktop_session_options*options,const char*text){
	if(!text||!text[0]){errno=EINVAL;return -1;}
	return session_copy(options->cutout,sizeof(options->cutout),text);
}

static int session_parse_hinge(desktop_session_options*options,const char*text){
	char*end;
	unsigned long display,sensor,gap=0;
	if(options->hinge[0]||!text||*text<'0'||*text>'9')goto invalid;
	errno=0;
	display=strtoul(text,&end,10);
	if(errno||display>WINDOW_OUTPUT_INDEX_MAX||*end!=':'||end[1]<'0'||end[1]>'9')goto invalid;
	sensor=strtoul(end+1,&end,10);
	if(errno||sensor>UINT32_MAX)goto invalid;
	if(*end==':'){
		if(end[1]<'0'||end[1]>'9')goto invalid;
		gap=strtoul(end+1,&end,10);
	}
	if(errno||*end||gap>INT32_MAX)goto invalid;
	snprintf(options->hinge,sizeof(options->hinge),"%u",(unsigned)sensor);
	snprintf(options->hinge_gap,sizeof(options->hinge_gap),"%u",(unsigned)gap);
	options->hinge_display=(unsigned)display;
	return 0;
invalid:
	errno=EINVAL;
	return -1;
}

static int session_parse_kiosk(desktop_session_options*options,const char*text){
	if(!text||text[0]!='/'){errno=EINVAL;return -1;}
	return session_copy(options->kiosk,sizeof(options->kiosk),text);
}

static int session_parse_bootmenu_default(
	desktop_session_options*options,const char*text
){
	return session_copy(options->bootmenu_default,sizeof(options->bootmenu_default),text);
}

static int session_parse_bootmenu_timeout(
	desktop_session_options*options,const char*text
){
	char*end;
	long value;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;
	value=strtol(text,&end,10);
	if(errno||end==text||*end||value<-1||value>3600){errno=EINVAL;return -1;}
	return session_copy(options->bootmenu_timeout,sizeof(options->bootmenu_timeout),text);
}

static int session_parse_touchpad_output(
	desktop_session_options*options,const char*text
){
	char*end;
	unsigned long value;
	if(!options||!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>WINDOW_OUTPUT_INDEX_MAX||!value){errno=EINVAL;return -1;}
	options->touchpad_output=(unsigned)value;
	options->touchpad_output_set=true;
	return 0;
}

static bool session_has_display(
	const desktop_session_options*options,unsigned display
){
	for(size_t index=0;index<options->display_count;index++)
		if(options->displays[index].transport_index==display)return true;
	return false;
}

int desktop_session_options_parse(
	int argc,char**argv,desktop_session_options*options
){
	enum{
		desktop_session_opt_once=256,
		desktop_session_opt_no_notifications,
		desktop_session_opt_no_assistive,
		desktop_session_opt_no_images,
		desktop_session_opt_exercise_handheld,
		desktop_session_opt_bootmenu,
		desktop_session_opt_input_display,
		desktop_session_opt_nav,
		desktop_session_opt_dpi,
		desktop_session_opt_cutout,
		desktop_session_opt_hinge_display,
		desktop_session_opt_kiosk,
		desktop_session_opt_bootmenu_default,
		desktop_session_opt_bootmenu_timeout,
		desktop_session_opt_touchpad_output,
		desktop_session_opt_exercise_launcher,
		desktop_session_opt_watch_shape,
		desktop_session_opt_watch_input,
	};
	static const struct option long_options[]={
		{"display",required_argument,NULL,'d'},
		{"input",required_argument,NULL,'i'},
		{"input-display",required_argument,NULL,desktop_session_opt_input_display},
		{"mode",required_argument,NULL,'m'},
		{"watch-shape",required_argument,NULL,desktop_session_opt_watch_shape},
		{"watch-input",required_argument,NULL,desktop_session_opt_watch_input},
		{"theme",required_argument,NULL,'t'},
		{"nav",required_argument,NULL,desktop_session_opt_nav},
		{"dpi",required_argument,NULL,desktop_session_opt_dpi},
		{"cutout",required_argument,NULL,desktop_session_opt_cutout},
		{"hinge-display",required_argument,NULL,desktop_session_opt_hinge_display},
		{"kiosk",required_argument,NULL,desktop_session_opt_kiosk},
		{"bootmenu-default",required_argument,NULL,desktop_session_opt_bootmenu_default},
		{"bootmenu-timeout",required_argument,NULL,desktop_session_opt_bootmenu_timeout},
		{"touchpad-output",required_argument,NULL,desktop_session_opt_touchpad_output},
		{"exercise-launcher",no_argument,NULL,desktop_session_opt_exercise_launcher},
		{"no-notifications",no_argument,NULL,'n'},
		{"no-assistive",no_argument,NULL,desktop_session_opt_no_assistive},
		{"no-image-daemon",no_argument,NULL,desktop_session_opt_no_images},
		{"exercise-handheld",no_argument,NULL,desktop_session_opt_exercise_handheld},
		{"bootmenu",no_argument,NULL,desktop_session_opt_bootmenu},
		{"once",no_argument,NULL,desktop_session_opt_once},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;
	if(!options||argc<0||!argv){errno=EINVAL;return -1;}
	desktop_session_options_destroy(options);
	desktop_session_options_init(options);
	optind=1,optreset=1,opterr=0;
	while((option=getopt_long(argc,argv,"d:i:m:t:nh",long_options,NULL))!=-1)
		switch(option){
		case 'd':if(session_parse_display(options,optarg)<0)return -1;break;
		case 'i':if(session_parse_input(options,optarg)<0)return -1;break;
		case desktop_session_opt_input_display:
			if(session_parse_input_display(options,optarg)<0)return -1;
			break;
		case 'm':if(session_parse_mode(options,optarg)<0)return -1;break;
		case desktop_session_opt_watch_shape:
			if(session_parse_watch_shape(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_watch_input:
			if(session_parse_watch_input(options,optarg)<0)return -1;
			break;
		case 't':if(session_parse_theme(options,optarg)<0)return -1;break;
		case desktop_session_opt_nav:
			if(session_parse_nav(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_dpi:
			if(session_parse_dpi(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_cutout:
			if(session_parse_cutout(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_hinge_display:
			if(session_parse_hinge(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_kiosk:
			if(session_parse_kiosk(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_bootmenu_default:
			if(session_parse_bootmenu_default(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_bootmenu_timeout:
			if(session_parse_bootmenu_timeout(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_touchpad_output:
			if(session_parse_touchpad_output(options,optarg)<0)return -1;
			break;
		case desktop_session_opt_exercise_launcher:
			options->exercise_launcher=true;
			break;
		case 'n':options->no_notifications=true;break;
		case desktop_session_opt_no_assistive:options->no_assistive=true;break;
		case desktop_session_opt_no_images:options->no_images=true;break;
		case desktop_session_opt_exercise_handheld:options->exercise_handheld=true;break;
		case desktop_session_opt_bootmenu:options->bootmenu=true;break;
		case desktop_session_opt_once:options->once=true;break;
		case 'h':return 1;
		default:errno=EINVAL;return -1;
		}
	if(optind!=argc){errno=EINVAL;return -1;}
	if(options->display_count&&options->hinge[0]&&
		!session_has_display(options,options->hinge_display)){errno=EINVAL;return -1;}
	for(size_t index=0;options->display_count&&index<options->input_count;index++)
		if(options->inputs[index].display_bound&&!session_has_display(
			options,options->inputs[index].display_id
		)){errno=EINVAL;return -1;}
	return 0;
}
