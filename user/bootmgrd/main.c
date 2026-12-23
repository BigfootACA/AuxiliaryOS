/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmgrd.h"
#include<aux-log.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/wait.h>

static volatile sig_atomic_t bootmgrd_stopping;

static void bootmgrd_signal(int signal_number){
	(void)signal_number;
	bootmgrd_stopping=1;
}

static void bootmgrd_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Find what can be booted, again as disks come and go, and boot it\n"
		"for whoever asks over the IPC bus.\n\n"
		"  -p, --path=PATH  serve at PATH on the bus (default: %s)\n"
		"  -l, --list       scan, print each entry with its image and arguments, and exit\n"
		"      --help       display this help and exit\n",
		name,BOOTMGR_BUS_PATH
	);
}

static int bootmgrd_print(void){
	bootmenu_list list={0};
	if(bootmenu_scan(&list)<0){
		fprintf(stderr,"bootmgrd: %s\n",strerror(errno));
		return 1;
	}
	for(size_t index=0;index<list.count;index++){
		const bootmenu_entry*entry=&list.entries[index];
		printf("%s\t%s\t%s\t%s",entry->backend,entry->id,entry->title,entry->path);
		for(size_t at=0;at<entry->arguments_size;at+=strlen(entry->arguments+at)+1U)
			printf(" %s",entry->arguments+at);
		putchar('\n');
	}
	bootmenu_list_clear(&list);
	return 0;
}

/* esysmgr counts the service as running once it says so, after the first scan. */
static void bootmgrd_ready(void){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	char*end;
	long fd;
	if(!text||!text[0])return;
	errno=0;
	fd=strtol(text,&end,10);
	if(errno||*end||fd<0||fd>INT32_MAX)return;
	if(write((int)fd,"OK\n",3)!=3)aux_log(AUX_LOG_WARN,"bootmgrd","tell esysmgr: %s",strerror(errno));
	close((int)fd);
}

int bootmgrd_main(int argc,char**argv){
	enum{BOOTMGRD_OPT_HELP=256};
	static const struct option options[]={
		{"path",required_argument,NULL,'p'},
		{"list",no_argument,NULL,'l'},
		{"help",no_argument,NULL,BOOTMGRD_OPT_HELP},
		{NULL,0,NULL,0},
	};
	const char*path=BOOTMGR_BUS_PATH;
	static bootmgrd state;
	int option,result;
	while((option=getopt_long(argc,argv,"p:l",options,NULL))!=-1)switch(option){
	case 'p':
		if(optarg[0]!='/'){bootmgrd_usage(argv[0]);return 2;}
		path=optarg;
		break;
	case 'l':
		return bootmgrd_print();
	case BOOTMGRD_OPT_HELP:
		bootmgrd_usage(argv[0]);
		return 0;
	default:
		bootmgrd_usage(argv[0]);
		return 2;
	}
	if(optind!=argc){bootmgrd_usage(argv[0]);return 2;}
	if(signal(SIGINT,bootmgrd_signal)==SIG_ERR||signal(SIGTERM,bootmgrd_signal)==SIG_ERR||
		signal(SIGPIPE,SIG_IGN)==SIG_ERR){
		aux_log(AUX_LOG_ERR,"bootmgrd","signal: %s",strerror(errno));
		return 1;
	}
	if(bootmgrd_open(&state,path,NULL)<0){
		aux_log(AUX_LOG_ERR,"bootmgrd","%s: %s",path,strerror(errno));
		return 1;
	}
#ifdef BOOTMGRD_TEST_FIXTURES
	if(!access("/run/bootmgrd-firmware-selftest",F_OK)){
		extern int bootmgrd_firmware_test(void);
		unlink("/run/bootmgrd-firmware-selftest");
		pid_t test=fork();
		if(test<0){bootmgrd_close(&state);return 1;}
		if(!test)_exit(bootmgrd_firmware_test());
		/* Keep the official callbacks and default backend running as a service. */
	}
	if(!access("/run/bootmgrd-reset-selftest",F_OK)){
		extern int bootmgrd_shutdown_test(void);
		pid_t test=fork();
		if(test<0){bootmgrd_close(&state);return 1;}
		if(!test)_exit(bootmgrd_shutdown_test());
	}
#endif
	bootmgrd_ready();
	result=bootmgrd_run(&state,&bootmgrd_stopping);
	if(result<0)aux_log(AUX_LOG_ERR,"bootmgrd","%s",strerror(errno));
	bootmgrd_close(&state);
	return result<0?1:0;
}
