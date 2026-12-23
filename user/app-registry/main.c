/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-registry.h>
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>

static volatile sig_atomic_t app_registry_stopping;

static void app_registry_signal(int signal_number){
	(void)signal_number;
	app_registry_stopping=1;
}

int app_registry_main(int argc,char**argv){
	(void)argc;(void)argv;
	gui_app_registry registry={0};
	int result;
	if(signal(SIGINT,app_registry_signal)==SIG_ERR||
		signal(SIGTERM,app_registry_signal)==SIG_ERR||signal(SIGPIPE,SIG_IGN)==SIG_ERR){
		fprintf(stderr,"app-registry: signal: %s\n",strerror(errno));
		return 1;
	}
	/* Starting over reads the same directory: serve what it gave, and what gets registered. */
	if(gui_app_registry_load_dir(&registry,GUI_APP_REGISTRY_DIRECTORY)<0)
		fprintf(stderr,"app-registry: %s: %s\n",
			GUI_APP_REGISTRY_DIRECTORY,strerror(errno));
	result=gui_app_registry_serve(&registry,&app_registry_stopping);
	if(result<0)fprintf(stderr,"app-registry: %s\n",strerror(errno));
	gui_app_registry_clear(&registry);
	return result<0?1:0;
}
