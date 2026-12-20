/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"clipboard-private.h"
#include"../app-title.h"
#include<conf.h>
#include<gui/i18n.h>
#include<gui/desktop-entry.h>
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>

#if defined(AUXILIARYOS_APP_E2E_TEST)
static int clipboard_app_e2e(int argc,char**argv){
	clipboard_history history,loaded;
	ipcbus_value*value=NULL;
	int bus=-1,result=1,status=0;
	bool restart=argc==2&&!strcmp(argv[1],"--e2e-restart");
	clipboard_history_init(&history);clipboard_history_init(&loaded);
	if((bus=ipcbus_create())<0)goto done;
	if(restart){
		if(conf_get(bus,CONF_NAMESPACE_SYSTEM,CLIPBOARD_SETTING,&value)<0||
			clipboard_history_from_value(&loaded,value)<0||loaded.count!=1||
			strcmp(clipboard_history_at(&loaded,0),"clipboard-e2e"))goto done;
		result=0;goto done;
	}
	if(clipboard_history_push(&history,"clipboard-e2e",14)<0||
		!(value=clipboard_history_to_value(&history))||
		conf_set(bus,CONF_NAMESPACE_SYSTEM,CLIPBOARD_SETTING,value)<0)goto done;
	ipcbus_value_free(value);value=NULL;ipcbus_destroy(bus);bus=-1;
	{
		pid_t child=fork();
		if(child==0){
			char*const args[]={(char*)argv[0],(char*)"--e2e-restart",NULL};
			execv(argv[0],args);_exit(127);
		}
		if(child<0||waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status))goto done;
	}
	result=0;
done:
	if(result)fprintf(stderr,"clipboard app e2e: %s\n",strerror(errno?:EIO));
	ipcbus_value_free(value);if(bus>=0)ipcbus_destroy(bus);
	clipboard_history_destroy(&history);clipboard_history_destroy(&loaded);
	return result;
}
#endif

#define CLIPBOARD_WINDOW_WIDTH 640U
#define CLIPBOARD_WINDOW_HEIGHT 560U

static clipboard_ui clipboard_main;

static void clipboard_cleanup(void*opaque){
	clipboard_ui_destroy(opaque);
}

static int clipboard_save_state(ipcbus_value *map, void *opaque)
{
	clipboard_ui *ui = opaque;

	if (!ui || ui->selected == CLIPBOARD_SELECTED_NONE)
		return 0;
	return ipcbus_value_set(map, "selected",
				ipcbus_value_int((int64_t)ui->selected));
}

static void clipboard_restore_state(const ipcbus_value *map, void *opaque)
{
	clipboard_ui *ui = opaque;
	int64_t selected = 0;

	if (!ui || !map)
		return;
	if (ipcbus_value_as_int(ipcbus_value_get(map, "selected"), &selected) &&
	    selected >= 0)
		ui->selected = (size_t)selected;
}

static void clipboard_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Keep and reuse recent clipboard selections.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           render once and exit\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int clipboard_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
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
	if(getenv("AUXILIARYOS_APP_E2E"))return clipboard_app_e2e(argc,argv);
#endif
	enum{CLIPBOARD_OPT_ONCE=256};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,CLIPBOARD_OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	user_app_title desktop_title={0};
	struct aux_lv_app_host host={
		.domain="clipboard",
		.build=clipboard_ui_build,
		.event=clipboard_ui_event,
		.cleanup=clipboard_cleanup,
		.state_schema = 1,
		.save_state = clipboard_save_state,
		.restore_state = clipboard_restore_state,
		.opaque=&clipboard_main,
	};
	gui_window_caps caps;
	shell_prefs prefs;
	uint32_t dpi;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(clipboard_parse_unsigned(
			optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output
		)<0){clipboard_usage(argv[0]);return 2;}
		break;
	case CLIPBOARD_OPT_ONCE:host.once=true;break;
	case 'h':clipboard_usage(argv[0]);return 0;
	default:clipboard_usage(argv[0]);return 2;
	}
	if(optind!=argc){clipboard_usage(argv[0]);return 2;}
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	if(user_app_title_load(&desktop_title,
		"/usr/share/auxiliaryos/apps/clipboard.desktop",
		gui_i18n_get_locale())<0)return 1;
	clipboard_ui_init(&clipboard_main);
	host.title=clipboard_main.title=desktop_title.text;
	host.dpi=prefs.dpi;
	dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
	host.width=shell_prefs_scale(CLIPBOARD_WINDOW_WIDTH,dpi);
	host.height=shell_prefs_scale(CLIPBOARD_WINDOW_HEIGHT,dpi);
	if(caps.width&&host.width>caps.width)host.width=caps.width;
	if(caps.height&&host.height>caps.height)host.height=caps.height;
	host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
	host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	rc=aux_lv_app_run(&host);
	if(rc<0)fprintf(stderr,"clipboard: %s\n",strerror(errno));
	clipboard_ui_destroy(&clipboard_main);
	user_app_title_free(&desktop_title);
	return rc<0?1:rc;
}
