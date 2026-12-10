/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"boot-linux-private.h"
#include"../app-title.h"
#include<gui/i18n.h>
#include<gui/desktop-entry.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<sys/stat.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define BOOT_LINUX_WINDOW_WIDTH 760U
#define BOOT_LINUX_WINDOW_HEIGHT 600U

static boot_linux_ui boot_linux_main;

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int boot_linux_app_e2e(void){
	linux_boot_config config;
	char error[LINUX_BOOT_ERROR_MAX];
	const char*fixture=getenv("AUXILIARYOS_APP_E2E_BOOT_KERNEL");
	const char*root_fixture=getenv("AUXILIARYOS_APP_E2E_BOOT_ROOT");
	const char*dtb_kernel=getenv("AUXILIARYOS_APP_E2E_BOOT_DTB_KERNEL");
	const char*dtb=getenv("AUXILIARYOS_APP_E2E_BOOT_DTB");
	if(!fixture||!fixture[0])fixture="/sys";
	linux_boot_config_init(&config);
	config.use_initrd=false;
	if(linux_boot_set_paths(&config,"/nonexistent/boot-linux","",error,
		sizeof(error))<0||linux_boot_run(&config,error,sizeof(error))>=0){
		fprintf(stderr,"boot-linux app e2e: errno=%d error=%s\n",errno,error);
		return 1;
	}
	if(errno!=ENOENT){fprintf(stderr,"boot-linux app e2e: errno=%d error=%s\n",errno,error);return 1;}
	if(linux_boot_set_paths(&config,fixture,"",error,sizeof(error))<0||
		linux_boot_run(&config,error,sizeof(error))>=0){
		return 1;
	}
	if(!strcmp(fixture,"/sys"))return errno==EINVAL?0:1;
	if(errno!=ENOEXEC)return 1;
	linux_boot_config_init(&config);
	config.use_initrd=false;
	if(linux_boot_set_paths(&config,"/sys","",error,sizeof(error))<0||
		linux_boot_run(&config,error,sizeof(error))>=0||errno!=EINVAL)return 1;
	if(root_fixture){
		linux_boot_config_init(&config);
		config.use_initrd=false;
		if(linux_boot_set_paths(&config,root_fixture,"",error,sizeof(error))<0||
			linux_boot_run(&config,error,sizeof(error))>=0||errno!=EACCES)return 1;
	}
	if(dtb_kernel&&dtb&&dtb[0]){
		linux_boot_config_init(&config);
		config.use_initrd=false;
		config.use_dtb=true;
		if(linux_boot_set_paths(&config,dtb_kernel,"",error,sizeof(error))<0||
			linux_boot_set_dtb(&config,dtb,error,sizeof(error))<0||
			linux_boot_run(&config,error,sizeof(error))>=0)return 1;
		return errno==ENOEXEC?0:1;
	}
	return 0;
}
#endif

static void boot_linux_cleanup(void*opaque){
	boot_linux_ui_destroy(opaque);
}

static void boot_linux_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Boot a Linux kernel with an optional device tree.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int boot_linux_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;
	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

int main(int argc,char**argv){
#if defined(AUXILIARYOS_APP_E2E_TEST)
	if(getenv("AUXILIARYOS_APP_E2E"))return boot_linux_app_e2e();
#endif
	enum{BOOT_LINUX_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,BOOT_LINUX_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	user_app_title desktop_title={0};
	struct aux_lv_app_host host={
		.domain="boot-linux",
		.build=boot_linux_ui_build,
		.event=boot_linux_ui_event,
		.cleanup=boot_linux_cleanup,
		.opaque=&boot_linux_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(boot_linux_parse_unsigned(
			optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output
		)<0){boot_linux_usage(argv[0]);return 2;}
		break;
	case BOOT_LINUX_OPT_ONCE:host.once=true;break;
	case 'h':boot_linux_usage(argv[0]);return 0;
	default:boot_linux_usage(argv[0]);return 2;
	}
	if(optind!=argc){boot_linux_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(user_app_title_load(&desktop_title,
		"/usr/share/auxiliaryos/apps/boot-linux.desktop",
		gui_i18n_get_locale())<0)return 1;
	boot_linux_ui_init(&boot_linux_main);
	host.title=boot_linux_main.title=desktop_title.text;
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=shell_prefs_scale(BOOT_LINUX_WINDOW_WIDTH,dpi);
	host.height=shell_prefs_scale(BOOT_LINUX_WINDOW_HEIGHT,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"boot-linux: %s\n",strerror(errno));
	boot_linux_ui_destroy(&boot_linux_main);
	user_app_title_free(&desktop_title);
	return rc<0?1:rc;
}
