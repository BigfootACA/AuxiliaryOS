/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-private.h"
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

#define ACPI_WINDOW_WIDTH 760U
#define ACPI_WINDOW_HEIGHT 600U

static acpi_ui acpi_main;

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int acpi_app_e2e(void){
	acpi_table_entry*entries=calloc(ACPI_ENTRY_MAX,sizeof(*entries));
	size_t count=0,rejected=0;
	if(!entries||acpi_bus_scan(entries,ACPI_ENTRY_MAX,&count,&rejected)<0){
		if(errno==ENOENT){free(entries);return 0;}
		fprintf(stderr,"acpi app e2e: %s\n",strerror(errno));
		free(entries);
		return 1;
	}
	free(entries);
	return 0;
}
#endif

static void acpi_cleanup(void*opaque){
	acpi_ui_destroy(opaque);
}

static void acpi_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"List and save the ACPI tables of the running machine.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int acpi_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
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
	if(getenv("AUXILIARYOS_APP_E2E"))return acpi_app_e2e();
#endif
	enum{ACPI_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,ACPI_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	user_app_title desktop_title={0};
	struct aux_lv_app_host host={
		.domain="acpi",
		.build=acpi_ui_build,
		.event=acpi_ui_event,
		.cleanup=acpi_cleanup,
		.opaque=&acpi_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(acpi_parse_unsigned(
			optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output
		)<0){acpi_usage(argv[0]);return 2;}
		break;
	case ACPI_OPT_ONCE:host.once=true;break;
	case 'h':acpi_usage(argv[0]);return 0;
	default:acpi_usage(argv[0]);return 2;
	}
	if(optind!=argc){acpi_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(user_app_title_load(&desktop_title,
		"/usr/share/auxiliaryos/apps/acpi.desktop",
		gui_i18n_get_locale())<0)return 1;
	acpi_ui_init(&acpi_main);
	host.title=acpi_main.title=desktop_title.text;
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=shell_prefs_scale(ACPI_WINDOW_WIDTH,dpi);
	host.height=shell_prefs_scale(ACPI_WINDOW_HEIGHT,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"acpi: %s\n",strerror(errno));
	acpi_ui_destroy(&acpi_main);
	user_app_title_free(&desktop_title);
	return rc<0?1:rc;
}
