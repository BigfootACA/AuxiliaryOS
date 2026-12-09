/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"file-manager-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<ipcbus.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

/* Window size at SHELL_PREFS_DPI_DEFAULT. */
#define FILES_WINDOW_WIDTH 960U
#define FILES_WINDOW_HEIGHT 640U

static void files_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [DIRECTORY]\n"
		"Open a graphical file manager window.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int files_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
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
	if(getenv("AUXILIARYOS_APP_E2E")){
		ipcbus_value*args=ipcbus_value_map();
		ipcbus_result answer={0};
		int bus=ipcbus_create(),status=-1;
		if(bus>=0&&args&&ipcbus_value_set(args,"target",
			ipcbus_value_string("/mnt/file-manager-e2e-missing"))==0&&
			ipcbus_call_method(bus,"/system/mount","Unmount",args,&answer)==0)
			status=answer.status;
		if(status!=-ENOENT)fprintf(stderr,"file-manager app e2e: %s\n",
			strerror(status<0?-status:(errno?:EIO)));
		ipcbus_result_release(bus,&answer);
		ipcbus_value_free(args);
		if(bus>=0)ipcbus_destroy(bus);
		return status==-ENOENT?0:1;
	}
#endif
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="file-manager",
		.title=N_("Files"),
		.application="file-manager",
		.build=files_build,
		.event=files_event,
		.back=files_back_step,
	};
	shell_prefs prefs;
	char*cwd=NULL;
	const char*path=NULL;
	int option,rc=1;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(files_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){files_usage(argv[0]);return 2;}
		break;
	case 'h':files_usage(argv[0]);return 0;
	default:files_usage(argv[0]);return 2;
	}
	if(argc-optind>1){files_usage(argv[0]);return 2;}
	path=optind<argc?argv[optind]:NULL;
	if(!path){
		if(!(cwd=malloc(GUI_FILE_MANAGER_PATH_MAX))){perror("file-manager");return 1;}
		path=getcwd(cwd,GUI_FILE_MANAGER_PATH_MAX);
		if(!path){perror("file-manager: getcwd");free(cwd);return 1;}
	}
	if(files_ui_init(gui_file_manager_posix_backend(),NULL,host.output,path)<0){
		perror("file-manager: open directory");
		goto out;
	}
	free(cwd),cwd=NULL;
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	{
		/* The base size grows with the density, within the output, and the window opens centred. */
		gui_window_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(FILES_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(FILES_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0)perror("file-manager");
	rc=rc<0?1:rc;
out:
	files_ui_destroy();
	free(cwd);
	return rc;
}
