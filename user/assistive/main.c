/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"assistive.h"
#include<errno.h>
#include <fcntl.h>
#include<getopt.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdbool.h>
#include<sys/window.h>
#include<sys/prctl.h>
#include <unistd.h>

#ifdef ASSISTIVE_TEST_TRACE
static FILE *fixture_trace(void)
{
	char line[1024], *next = NULL;
	FILE *cmd = fopen("/proc/cmdline", "r");
	int fd = -1;

	if (!cmd)
		return NULL;
	if (!fgets(line, sizeof(line), cmd))
		line[0] = 0;
	for (char *word = strtok_r(line, " \t\r\n", &next); word;
	     word = strtok_r(NULL, " \t\r\n", &next)) {
		if (strcmp(word, "ktest_assistive_trace=1"))
			continue;
		fd = open("/tmp/ktest-assistive-focus", O_WRONLY | O_CREAT |
			  O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		break;
	}
	fclose(cmd);
	if (fd < 0)
		return NULL;
	FILE *trace = fdopen(fd, "w");

	if (!trace)
		close(fd);
	return trace;
}
#endif

static assistive_consumer assistive_main;
static volatile sig_atomic_t assistive_stopping;
static volatile sig_atomic_t assistive_dump_requested;

static void assistive_signal(int signal_number){
	if(signal_number==SIGUSR1)assistive_dump_requested=1;
	else assistive_stopping=1;
}

static void assistive_usage(const char*name){
	printf(
		"Usage: %s [OPTION]...\n"
		"Claim the window accessibility owner role and announce semantic trees.\n\n"
		"  -d, --display=INDEX  use output INDEX (default: 0)\n"
		"      --once           dump once and exit\n"
		"      --print          print announcements to standard output\n"
		"  -h, --help           display this help and exit\n",
		name
	);
}

static int assistive_parse_unsigned(const char*text,unsigned maximum,unsigned*result){
	char*end;
	unsigned long value;

	if(!text||!text[0]||text[0]=='-')return -1;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||end==text||*end||value>maximum)return -1;
	*result=(unsigned)value;
	return 0;
}

static int assistive_parse_options(
	int argc,char**argv,unsigned*output,bool*once,bool*print
){
	enum{ASSISTIVE_OPT_ONCE=256,ASSISTIVE_OPT_PRINT};
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,ASSISTIVE_OPT_ONCE},
		{"print",no_argument,NULL,ASSISTIVE_OPT_PRINT},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	int option;

	*output=0;
	*once=false;
	*print=false;
	while((option=getopt_long(argc,argv,"d:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(assistive_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,output)<0)return -1;
		break;
	case ASSISTIVE_OPT_ONCE:*once=true;break;
	case ASSISTIVE_OPT_PRINT:*print=true;break;
	case 'h':assistive_usage(argv[0]);return 1;
	default:return -1;
	}
	return optind==argc?0:-1;
}

/* Until a speech or braille output takes them, the service keeps its announcements to itself. */
static void assistive_announce_quiet(void*opaque,const char*line){
	(void)opaque;
	(void)line;
}

static bool assistive_transient_error(int error){
	return error==EAGAIN||error==ETIMEDOUT||error==ECANCELED;
}

static bool assistive_has_role(const char*role){
	FILE*status=fopen("/proc/self/status","r");
	char line[256];
	bool result=false;
	if(!status)return false;
	while(fgets(line,sizeof(line),status))
		if(!strncmp(line,"AuxRole:\t",9)&&!strncmp(line+9,role,strlen(role))){
			result=true;
			break;
		}
	fclose(status);
	return result;
}

static void assistive_log_identity(void){
	FILE*status=fopen("/proc/self/status","r");
	char line[256];
	if(!status)return;
	while(fgets(line,sizeof(line),status))
		if(!strncmp(line,"Uid:\t",5)||!strncmp(line,"Gid:\t",5)||
			!strncmp(line,"AuxRole:\t",9))
			fprintf(stderr,"assistive: %s",line);
	fclose(status);
}

int assistive_applet_main(int argc,char**argv){
	unsigned output=0;
	bool once=false,print=false;
	int parsed,result=1;

	parsed=assistive_parse_options(argc,argv,&output,&once,&print);
	if(parsed>0)return 0;
	if(parsed<0){assistive_usage(argv[0]);return 2;}
	if(signal(SIGINT,assistive_signal)==SIG_ERR||
		signal(SIGTERM,assistive_signal)==SIG_ERR||
		signal(SIGUSR1,assistive_signal)==SIG_ERR){
		fprintf(stderr,"assistive: signal: %s\n",strerror(errno));
		return 1;
	}
	/* Only a service can trade its role for this one; anyone else is judged by the claim. */
	if(assistive_has_role("service")){
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ACCESSIBILITY,0,0,0)<0){
			fprintf(stderr,"assistive: accessibility role promotion: %s\n",strerror(errno));
			assistive_log_identity();
			return 1;
		}
		execv("/bin/assistive",argv);
		fprintf(stderr,"assistive: accessibility exec: %s\n",strerror(errno));
		return 1;
	}
	assistive_consumer_init(&assistive_main);
	if(!once&&!print&&!assistive_has_role("accessibility"))
		assistive_consumer_set_announce(&assistive_main,assistive_announce_quiet,NULL);
#ifdef ASSISTIVE_TEST_TRACE
	FILE *trace = fixture_trace();

	assistive_main.focus_trace = trace;
#endif
	if(assistive_consumer_open(&assistive_main,output)<0){
		fprintf(stderr,"assistive: window client open: %s\n",strerror(errno));
		assistive_log_identity();
		assistive_consumer_close(&assistive_main);
		return 1;
	}
	if(assistive_consumer_claim(&assistive_main)<0){
		fprintf(stderr,"assistive: accessibility claim: %s\n",strerror(errno));
		assistive_log_identity();
		assistive_consumer_close(&assistive_main);
		return 1;
	}
	for(;;){
		if(assistive_consumer_dump(&assistive_main)==0)break;
		if(!assistive_transient_error(errno)||assistive_stopping){
			fprintf(stderr,"assistive: accessibility dump: %s\n",strerror(errno));
			assistive_log_identity();
			assistive_consumer_close(&assistive_main);
			return assistive_stopping?0:1;
		}
		/* A bounded dump can still lose the race forever; process events now. */
		if(errno==EAGAIN){
			if(once){
				fprintf(stderr,"assistive: %s\n",strerror(errno));
				assistive_consumer_close(&assistive_main);
				return 1;
			}
			break;
		}
		if(assistive_consumer_poll(&assistive_main,250)<0&&
			!assistive_transient_error(errno)){
			fprintf(stderr,"assistive: %s\n",strerror(errno));
			assistive_consumer_close(&assistive_main);
			return 1;
		}
	}
	result=0;
	if(!once)while(!assistive_stopping&&!assistive_main.stop){
		if(assistive_dump_requested){
			if(assistive_consumer_dump(&assistive_main)==0)
				assistive_dump_requested=0;
			else if(!assistive_transient_error(errno)){
				assistive_dump_requested=0;
				fprintf(stderr,"assistive: %s\n",strerror(errno));
				result=1;
				break;
			}
		}
		int ready=assistive_consumer_poll(&assistive_main,250);
		if(ready==0)continue;
		if(ready<0){
			if(errno==EAGAIN||errno==ETIMEDOUT||errno==ECANCELED)continue;
			fprintf(stderr,"assistive: %s\n",strerror(errno));
			result=1;
			break;
		}
	}
	if(assistive_consumer_close(&assistive_main)<0&&result==0){
		fprintf(stderr,"assistive: %s\n",strerror(errno));
		result=1;
	}
#ifdef ASSISTIVE_TEST_TRACE
	if (trace)
		fclose(trace);
#endif
	return result;
}
