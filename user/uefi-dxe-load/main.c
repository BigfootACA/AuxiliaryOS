/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"uefi-dxe-load-private.h"
#include"../app-title.h"
#include<gui/i18n.h>
#include<gui/desktop-entry.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define UEFI_DXE_WINDOW_WIDTH 760U
#define UEFI_DXE_WINDOW_HEIGHT 600U

static uefi_dxe_ui uefi_dxe_main;
extern int uefi_shell_main(int argc,char**argv);
extern int uefi_shell_worker(const char*path);

static void uefi_dxe_cleanup(void*opaque){
	uefi_dxe_ui_destroy(opaque);
}

static void uefi_dxe_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [FILE]\n"
		"Load UEFI drivers (DXE) into an EFI runtime and unload them.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int uefi_dxe_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int uefi_dxe_cli_load(const char*path){
	uefi_dxe_config*config;
	uefi_dxe_result result;
	char error[UEFI_DXE_ERROR_MAX];
	int bus=ipcbus_create();
	if(bus<0){fprintf(stderr,"%s\n",strerror(errno));return 1;}
	config=malloc(sizeof(*config));
	if(!config){fprintf(stderr,"%s\n",strerror(ENOMEM));ipcbus_destroy(bus);return 1;}
	uefi_dxe_config_init(config);
	if(uefi_dxe_set_path(config,path,error,sizeof(error))<0||
	   uefi_dxe_load(bus,config,&result,error,sizeof(error))<0){
		fprintf(stderr,"%s\n",error);
		free(config);
		ipcbus_destroy(bus);
		return 1;
	}
	char text[UEFI_DXE_RESULT_MAX];
	uefi_dxe_format_result(&result,text,sizeof(text));
	printf("%s\n",text);
	free(config);
	ipcbus_destroy(bus);
	return result.status?1:0;
}

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int uefi_dxe_app_e2e(void){
	aux_efi_domain_info*runtimes=calloc(UEFI_DXE_RUNTIMES_MAX,sizeof(*runtimes));
	char error[UEFI_DXE_ERROR_MAX];
	size_t count=0;
	int bus=ipcbus_create();
	if(bus<0||!runtimes){free(runtimes);return 1;}
	int result=uefi_dxe_scan(bus,runtimes,UEFI_DXE_RUNTIMES_MAX,&count,
		error,sizeof(error));
	if(result<0)fprintf(stderr,"uefi-dxe-load app e2e: %s\n",error);
	ipcbus_destroy(bus);
	free(runtimes);
	return result<0?1:0;
}
#endif

int main(int argc,char**argv){
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E"))return uefi_dxe_app_e2e();
#endif
	if(argc==3&&!strcmp(argv[1],"--shell-worker"))return uefi_shell_worker(argv[2]);
	if(argc>1&&!strcmp(argv[1],"--shell")){
		return uefi_shell_main(argc-1,argv+1);
	}
	if(argc==3&&!strcmp(argv[1],"--load"))return uefi_dxe_cli_load(argv[2]);
	enum{UEFI_DXE_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,UEFI_DXE_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	user_app_title desktop_title={0};
	struct aux_lv_app_host host={
		.domain="uefi-dxe-load",
		.build=uefi_dxe_ui_build,
		.event=uefi_dxe_ui_event,
		.cleanup=uefi_dxe_cleanup,
		.opaque=&uefi_dxe_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(uefi_dxe_parse_unsigned(
			optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output
		)<0){uefi_dxe_usage(argv[0]);return 2;}
		break;
	case UEFI_DXE_OPT_ONCE:host.once=true;break;
	case 'h':uefi_dxe_usage(argv[0]);return 0;
	default:uefi_dxe_usage(argv[0]);return 2;
	}
	if(optind+1<argc){uefi_dxe_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(user_app_title_load(&desktop_title,
		"/usr/share/auxiliaryos/apps/uefi-dxe-load.desktop",
		gui_i18n_get_locale())<0)return 1;
	uefi_dxe_ui_init(&uefi_dxe_main);
	if(optind<argc){
		if(strlen(argv[optind])>=sizeof(uefi_dxe_main.initial_path)){
			uefi_dxe_usage(argv[0]);
			user_app_title_free(&desktop_title);
			return 2;
		}
		strcpy(uefi_dxe_main.initial_path,argv[optind]);
	}
	host.title=uefi_dxe_main.title=desktop_title.text;
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=shell_prefs_scale(UEFI_DXE_WINDOW_WIDTH,dpi);
	host.height=shell_prefs_scale(UEFI_DXE_WINDOW_HEIGHT,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"uefi-dxe-load: %s\n",strerror(errno));
	uefi_dxe_ui_destroy(&uefi_dxe_main);
	user_app_title_free(&desktop_title);
	return rc<0?1:rc;
}
