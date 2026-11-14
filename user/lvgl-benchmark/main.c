/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"bench.h"
#include"report.h"
#include<gui/i18n.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define BENCH_WINDOW_WIDTH 960U
#define BENCH_WINDOW_HEIGHT 600U
#define BENCH_REPEAT_MAX 100U

static struct{
	unsigned first,count,repeats;
	lvgl_bench_mode mode;
	const char*json;
	bool fullscreen,still;
	int start_error,json_error;
}app={.count=0,.repeats=1,.mode=LVGL_BENCH_MODE_ALL,.fullscreen=true};

static void usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Run the LVGL benchmark and report rendering performance.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"  -s, --scene=NAME     run one scene by name or index\n"
		"  -r, --repeat=COUNT   run the selection COUNT times (default: 1)\n"
		"      --mode=MODE       report all or slow-but-common cases (default: all)\n"
		"  -j, --json=FILE      write a machine-readable result\n"
		"  -w, --window         run in a window instead of full screen\n"
		"  -f, --fullscreen     run full screen (default)\n"
		"      --list-scenes    list scene names and exit\n"
		"      --still          hold one seeded scene for pixel comparisons\n"
		"  -h, --help           display this help and exit\n\n"
		"Rendering selects a validated gfx2d engine automatically.\n"
		"AUX_LV_GFX2D=0 forces software; 1 forces the gfx2d adapter.\n",
		name
	);
}

static int parse_unsigned(const char*text,unsigned minimum,unsigned maximum,unsigned*out){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value<minimum||value>maximum)return -1;
	*out=(unsigned)value;
	return 0;
}

static void report_done(const lvgl_bench_report*report,void*opaque){
	(void)opaque;
	lvgl_bench_report_text(report);
	if(app.json)app.json_error=lvgl_bench_report_json(report,app.json);
	aux_lv_app_request_quit();
}

static void build(lv_obj_t*screen,void*opaque){
	(void)screen,(void)opaque;
	if(app.still)lv_rand_set_seed(1U);
	app.start_error=lvgl_bench_start(app.first,app.count,app.repeats,app.mode,report_done,NULL);
	if(!app.start_error&&app.still)lvgl_bench_freeze();
	if(app.start_error<0){
		fprintf(stderr,"lvgl-benchmark: start: %s\n",strerror(-app.start_error));
		aux_lv_app_request_quit();
	}
}

static enum aux_lv_app_back_result back(void*opaque){
	(void)opaque;
	return app.fullscreen?AUX_LV_APP_BACK_QUIT:AUX_LV_APP_BACK_UNHANDLED;
}

int main(int argc,char**argv){
	enum{
		OPT_LIST_SCENES=256,
		OPT_MODE,
		OPT_STILL,
	};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"scene",required_argument,NULL,'s'},
		{"repeat",required_argument,NULL,'r'},
		{"mode",required_argument,NULL,OPT_MODE},
		{"json",required_argument,NULL,'j'},
		{"window",no_argument,NULL,'w'},
		{"fullscreen",no_argument,NULL,'f'},
		{"list-scenes",no_argument,NULL,OPT_LIST_SCENES},
		{"still",no_argument,NULL,OPT_STILL},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="lvgl-benchmark",
		.title=N_("LVGL Benchmark"),
		.fullscreen=true,
		.build=build,
		.back=back,
	};
	shell_prefs prefs;
	gui_window_caps caps;
	const char*scene=NULL;
	unsigned all=lvgl_bench_scene_count();
	uint32_t dpi;
	int option,rc;
	setvbuf(stdout,NULL,_IONBF,0);
	while((option=getopt_long(argc,argv,"d:s:r:j:wfh",options,NULL))!=-1)switch(option){
	case 'd':
		if(parse_unsigned(optarg,0,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){usage(argv[0]);return 2;}
		break;
	case 's':scene=optarg;break;
	case 'r':
		if(parse_unsigned(optarg,1,BENCH_REPEAT_MAX,&app.repeats)<0){usage(argv[0]);return 2;}
		break;
	case OPT_MODE:
		if(!strcmp(optarg,"all"))app.mode=LVGL_BENCH_MODE_ALL;
		else if(!strcmp(optarg,"slow"))app.mode=LVGL_BENCH_MODE_SLOW;
		else{usage(argv[0]);return 2;}
		break;
	case 'j':app.json=optarg;break;
	case 'w':app.fullscreen=false;break;
	case 'f':app.fullscreen=true;break;
	case OPT_STILL:app.still=true;break;
	case OPT_LIST_SCENES:
		for(unsigned i=0;i<all;i++)printf("%u\t%s\n",i,lvgl_bench_scene_name(i));
		return 0;
	case 'h':usage(argv[0]);return 0;
	default:usage(argv[0]);return 2;
	}
	if(optind!=argc){usage(argv[0]);return 2;}
	app.first=0,app.count=all;
	if(scene&&strcasecmp(scene,"all")){
		int index=lvgl_bench_scene_find(scene);
		if(index<0){
			fprintf(stderr,"lvgl-benchmark: unknown scene: %s\n",scene);
			return 2;
		}
		app.first=(unsigned)index,app.count=1;
	}
	if(!app.count){fprintf(stderr,"lvgl-benchmark: no benchmark scenes\n");return 1;}
	if(app.mode==LVGL_BENCH_MODE_SLOW&&scene&&strcasecmp(scene,"all")){
		fprintf(stderr,"lvgl-benchmark: --mode slow needs the all-scenes selection\n");
		return 2;
	}
	if(app.still&&(app.count!=1||app.repeats!=1||app.json)){
		fprintf(stderr,"lvgl-benchmark: --still needs one scene without repeat or JSON\n");
		return 2;
	}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	if(!caps.width||!caps.height){
		fprintf(stderr,"lvgl-benchmark: output %u: %s\n",host.output,strerror(errno?errno:ENODEV));
		return 1;
	}
	host.fullscreen=app.fullscreen,host.dpi=dpi;
	if(app.fullscreen)host.width=caps.width,host.height=caps.height;
	else{
		host.width=shell_prefs_scale(BENCH_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(BENCH_WINDOW_HEIGHT,dpi);
		if(host.width>caps.width)host.width=caps.width;
		if(host.height>caps.height)host.height=caps.height;
		host.x=(int64_t)(caps.width-host.width)/2;
		host.y=(int64_t)(caps.height-host.height)/2;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"lvgl-benchmark: %s\n",strerror(errno));
	if(app.start_error<0)return 1;
	if(rc<0||app.json_error<0)return 1;
	return rc;
}
