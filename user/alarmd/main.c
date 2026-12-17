/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"alarmd.h"
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static volatile sig_atomic_t stopping;
static void stop(int signal_number){(void)signal_number;stopping=1;}

int alarmd_main(int argc,char**argv){
	const char*path=ALARMD_BUS_PATH;
	const char*rtc_path=ALARMD_RTC_BUS_PATH;
	const char*state_path=ALARMD_STATE_PATH;
	alarmd_service service;
	int r=0;
	for(int i=1;i<argc;i++){
		if((!strcmp(argv[i],"--path")||!strcmp(argv[i],"-p"))&&i+1<argc)path=argv[++i];
		else if((!strcmp(argv[i],"--rtc")||!strcmp(argv[i],"-r"))&&i+1<argc)rtc_path=argv[++i];
		else{fprintf(stderr,"Usage: %s [--path PATH] [--rtc PATH]\n",argv[0]);return 2;}
	}
	if(signal(SIGINT,stop)==SIG_ERR||signal(SIGTERM,stop)==SIG_ERR||signal(SIGPIPE,SIG_IGN)==SIG_ERR)return 1;
	r=alarmd_service_init(&service,&(alarmd_service_config){.path=path,.state_path=state_path});
	if(r){fprintf(stderr,"alarmd: %s\n",strerror(r));return 1;}
	if((r=alarmd_service_open_rtc(&service,rtc_path))){
		if(!service.storage_error&&(r==ENODEV||r==EOPNOTSUPP)){
			fprintf(stderr,"alarmd: no RTC alarm support: %s\n",strerror(r));
			(void)alarmd_service_ready();
			r=0;
		}else fprintf(stderr,"alarmd: %s\n",strerror(r));
		alarmd_rtc_close(&service);
		alarmd_service_destroy(&service);
		return r?1:0;
	}
	while(!stopping&&service.running)if(alarmd_service_step(&service,-1)<0){r=errno?:EIO;break;}
	if(r)fprintf(stderr,"alarmd: %s\n",strerror(r));
	alarmd_service_destroy(&service);
	alarmd_rtc_close(&service);
	return r?1:0;
}

int main(int argc,char**argv){
	return alarmd_main(argc,argv);
}
