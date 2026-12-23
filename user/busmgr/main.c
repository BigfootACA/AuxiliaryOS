/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include"selftest.h"
#include<gui/bus.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define BUSMGR_WINDOW_WIDTH 960U
#define BUSMGR_WINDOW_HEIGHT 680U
#define BUSMGR_MOBILE_WIDTH 720U

static void usage(const char*name){
	printf("Usage: %s [OPTION]...\n"
		"Inspect objects and services on the IPC bus.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --filter=TEXT   start with the object tree filtered by TEXT\n"
		"      --once          render once and exit\n"
		"  -h, --help          display this help and exit\n",name);
}

static int parse_u(const char*text,unsigned max,unsigned*out){
	char*end;
	unsigned long value;
	if(!text||!*text||*text=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>max)return -1;
	*out=(unsigned)value;
	return 0;
}

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int busmgr_app_e2e(void){
	busmgr_model*model=calloc(1,sizeof(*model));
	const busmgr_entry*operation=NULL;
	int bus=gui_bus(),result=-1;
	if(!model||bus<0)goto done;
	if(busmgr_model_init(model,bus,"/")<0)goto done;
	for(size_t i=0;i<model->count;i++){
		busmgr_entry*entry=&model->entries[i];
		if(entry->kind==IPCBUS_OBJ_METHOD&&!strcmp(entry->name,"Reprobe")){
			operation=entry;break;
		}
	}
	if(!operation){errno=ENOENT;goto done;}
	if(busmgr_call(model,operation->path,operation->name,
		BUSMGR_ARGUMENT_NONE,"",NULL)<0)goto done;
	while(model->call_pending){
		if(ipcbus_poll(bus,100)<0&&errno!=EINTR)goto done;
	}
	if(model->call_kind==BUSMGR_CALL_REMOTE_ERROR&&
		(model->call_status==EACCES||model->call_status==-EACCES)){
		errno=EACCES;goto done;
	}
	if(model->call_kind==BUSMGR_CALL_FAILED&&model->call_status==EACCES){
		errno=EACCES;goto done;
	}
	result=0;
done:
	if(result<0)fprintf(stderr,"busmgr app e2e: %s\n",strerror(errno?:EIO));
	if(model)busmgr_model_destroy(model);
	free(model);
	if(bus>=0)ipcbus_destroy(bus);
	return result<0?1:0;
}
#endif

int main(int argc,char**argv){
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E")){
		return busmgr_app_e2e();
	}
#endif
	enum{OPT_FILTER=256,OPT_ONCE,OPT_SELFTEST};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"filter",required_argument,NULL,OPT_FILTER},
		{"once",no_argument,NULL,OPT_ONCE},
		{"self-test",no_argument,NULL,OPT_SELFTEST},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.width=BUSMGR_WINDOW_WIDTH,.height=BUSMGR_WINDOW_HEIGHT,.domain="busmgr",
		.title=N_("Bus Manager"),.build=busmgr_ui_build,.event=busmgr_ui_event,
		.back=busmgr_ui_back,.opaque=&host,
	};
	busmgr_model*model;
	const char*filter=NULL;
	bool self_test=false;
	shell_prefs prefs;
	gui_window_caps caps;
	int option,bus,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(parse_u(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){usage(argv[0]);return 2;}
		break;
	case OPT_FILTER:filter=optarg;break;
	case OPT_ONCE:host.once=true;break;
	case OPT_SELFTEST:self_test=true;break;
	case 'h':usage(argv[0]);return 0;
	default:usage(argv[0]);return 2;
	}
	if(optind!=argc){usage(argv[0]);return 2;}
	if(!(model=calloc(1,sizeof(*model)))){
		fprintf(stderr,"busmgr: %s\n",strerror(errno));
		return 1;
	}
	if((bus=gui_bus())<0){
		fprintf(stderr,"busmgr: %s\n",strerror(errno));
		free(model);
		return 1;
	}
	if(self_test)return busmgr_selftest(bus);
	if ((host.once ? busmgr_model_init(model, bus, "/") :
	     busmgr_model_init_deferred(model, bus, "/")) < 0) {
		fprintf(stderr,"busmgr: %s\n",strerror(errno));
		busmgr_model_destroy(model);
		free(model);
		return 1;
	}
	if(filter)(void)busmgr_set_filter(model,filter);
	busmgr_ui_init(model);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	{
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(BUSMGR_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(BUSMGR_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
		model->mobile=host.width<shell_prefs_scale(BUSMGR_MOBILE_WIDTH,dpi);
	}
	rc=aux_lv_app_run(&host);
	busmgr_ui_destroy();
	busmgr_model_destroy(model);
	free(model);
	if(rc<0){
		fprintf(stderr,"busmgr: %s\n",strerror(errno));
		return 1;
	}
	return rc;
}
