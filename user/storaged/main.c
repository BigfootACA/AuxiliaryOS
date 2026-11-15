/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * storaged: the service that keeps the volumes of the system in order.
 */

#include"storaged-private.h"
#include<aux-log.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define STORAGED_TAG "storaged"

static volatile sig_atomic_t storaged_stopping;

static void storaged_signal(int number){
	(void)number;
	storaged_stopping=1;
}

static void storaged_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Watch the block devices of the system, mount the removable ones\n"
		"and format a device when asked to.\n\n"
		"  -p, --path=PATH  serve at PATH on the bus (default: %s)\n"
		"  -l, --list       print the volumes and exit\n"
		"      --help       display this help and exit\n",
		name,STORAGED_BUS_PATH
	);
}

static int storaged_print(int bus){
	storaged_volumes volumes={0};
	if(storaged_scan(bus,&volumes)<0){
		fprintf(stderr,"storaged: %s\n",strerror(errno));
		return 1;
	}
	for(size_t index=0;index<volumes.count;index++){
		const storaged_volume*volume=&volumes.entries[index];
		printf(
			"%s\t%s\t%s\t%llu\t%s\t%s\n",
			volume->device,volume->label[0]?volume->label:"-",
			volume->filesystem[0]?volume->filesystem:"-",
			(unsigned long long)volume->size,
			volume->removable?"removable":"fixed",
			volume->mount_point[0]?volume->mount_point:"-"
		);
	}
	storaged_volumes_clear(&volumes);
	return 0;
}

/* esysmgr counts the service as running once it says so. */
static void storaged_ready(void){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	long fd;
	if(!text||!text[0])return;
	errno=0;
	fd=strtol(text,&end,10);
	if(errno||*end||fd<0||fd>INT32_MAX)return;
	if(write((int)fd,"OK\n",3)!=3)
		aux_log(AUX_LOG_WARN,STORAGED_TAG,"tell esysmgr: %s",strerror(errno));
	close((int)fd);
}

int main(int argc,char**argv){
	enum{STORAGED_OPT_HELP=256};
	static const struct option options[]={
		{"path",required_argument,NULL,'p'},
		{"list",no_argument,NULL,'l'},
		{"help",no_argument,NULL,STORAGED_OPT_HELP},
		{NULL,0,NULL,0},
	};
	const char*path=STORAGED_BUS_PATH;
	storaged state;
	int option,result,bus;
	while((option=getopt_long(argc,argv,"p:l",options,NULL))!=-1)switch(option){
	case 'p':
		if(optarg[0]!='/'){storaged_usage(argv[0]);return 2;}
		path=optarg;
		break;
	case 'l':{
		if((bus=ipcbus_create())<0){
			fprintf(stderr,"storaged: %s\n",strerror(errno));
			return 1;
		}
		result=storaged_print(bus);
		ipcbus_destroy(bus);
		return result;
	}
	case STORAGED_OPT_HELP:
		storaged_usage(argv[0]);
		return 0;
	default:
		storaged_usage(argv[0]);
		return 2;
	}
	if(optind!=argc){storaged_usage(argv[0]);return 2;}
	if(signal(SIGINT,storaged_signal)==SIG_ERR||
	   signal(SIGTERM,storaged_signal)==SIG_ERR||
	   signal(SIGPIPE,SIG_IGN)==SIG_ERR){
		aux_log(AUX_LOG_ERR,STORAGED_TAG,"signal: %s",strerror(errno));
		return 1;
	}
	if(storaged_open(&state,path,NULL)<0){
		aux_log(AUX_LOG_ERR,STORAGED_TAG,"%s: %s",path,strerror(errno));
		return 1;
	}
	storaged_ready();
	result=storaged_run(&state,&storaged_stopping);
	if(result<0)aux_log(AUX_LOG_ERR,STORAGED_TAG,"%s",strerror(errno));
	storaged_close(&state);
	return result<0?1:0;
}
