/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include<getopt.h>
#include<limits.h>
#include<sys/reboot.h>
#include<sys/prctl.h>
#include<ipcbus.h>

/* Only root writes under /run. */
#define SHUTDOWN_STATE "/run/shutdown.pid"

/*
 * Ask the service manager to end the system, which stops every service
 * first: false when there is no manager to ask.
 */
static bool ask_manager(int command){
	const char*action=command==RB_HALT_SYSTEM?"halt":command==RB_POWER_OFF?"poweroff":"reboot";
	ipcbus_result res={0};
	ipcbus_value*args;
	int bus=ipcbus_create(),r=-1;
	if(bus<0)return false;
	args=ipcbus_value_map();
	ipcbus_value_set(args,"action",ipcbus_value_string(action));
	if(!ipcbus_call_method(bus,"/system/esysmgr","Shutdown",args,&res)){
		r=res.status;
		ipcbus_result_release(bus,&res);
	}
	ipcbus_value_free(args);
	ipcbus_destroy(bus);
	return r==0;
}

static int power_action(int command,bool no_sync,bool force,const char*argument){
	if(!force&&!argument&&ask_manager(command))return 0;
	if(!no_sync)sync();
	if(argument?reboot_with_arg(command,argument):reboot(command)){
		perror_msg(NULL);
		return 1;
	}
	return 0;
}

int power_main(int argc,char**argv){
	static const struct option long_options[]={
		{"force",no_argument,NULL,'f'},
		{"halt",no_argument,NULL,1},
		{"help",no_argument,NULL,2},
		{"no-wall",no_argument,NULL,3},
		{"no-wtmp",no_argument,NULL,'d'},
		{"poweroff",no_argument,NULL,'p'},
		{"reboot",no_argument,NULL,4},
		{"wtmp-only",no_argument,NULL,'w'},
		{NULL,0,NULL,0},
	};
	int command=!strcmp(applet_name,"halt")?RB_HALT_SYSTEM:
		!strcmp(applet_name,"poweroff")?RB_POWER_OFF:RB_AUTOBOOT;
	bool no_sync=false,wtmp_only=false,force=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"dfnpw",long_options,NULL))!=-1)switch(option){
		case 'd':case 3:break;
		case 'f':force=true;break;
		case 'n':no_sync=true;break;
		case 'p':command=RB_POWER_OFF;break;
		case 'w':wtmp_only=true;break;
		case 1:command=RB_HALT_SYSTEM;break;
		case 2:return toolbox_print_help(applet_name)<0?1:0;
		case 4:command=RB_AUTOBOOT;break;
		default:return 1;
	}
	if(argc-optind>1){error_msg("too many arguments");return 1;}
	if(optind<argc&&command!=RB_AUTOBOOT){error_msg("unexpected argument '%s'",argv[optind]);return 1;}
	if(wtmp_only)return 0;
	return power_action(command,no_sync,force,optind<argc?argv[optind]:NULL);
}

static volatile int shutdown_cancelled;

static void shutdown_cancel_handler(int signal){
	(void)signal;
	shutdown_cancelled=1;
}

static unsigned shutdown_sleep(unsigned seconds){
	struct timespec request={.tv_sec=(time_t)seconds,.tv_nsec=0},remaining;
	while(nanosleep(&request,&remaining)<0){
		if(errno!=EINTR)return seconds;
		if(shutdown_cancelled)return (unsigned)remaining.tv_sec+
			(remaining.tv_nsec!=0);
		request=remaining;
	}
	return 0;
}

static int shutdown_state_write(pid_t pid,int command,time_t deadline){
	char state[96];
	int length,fd;
	if(unlink(SHUTDOWN_STATE)<0&&errno!=ENOENT)return -1;
	if((fd=open(SHUTDOWN_STATE,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0644))<0)return -1;
	length=snprintf(state,sizeof(state),"%d %d %lld\n",(int)pid,command,(long long)deadline);
	if(length<0||(size_t)length>=sizeof(state)||full_write(fd,state,(size_t)length)<0){
		int saved=errno;close(fd);errno=saved;return -1;
	}
	return close(fd);
}

/* The process may have ended and its number gone to another: only a shutdown is one. */
static bool shutdown_running(pid_t pid){
	char path[32],name[16];
	ssize_t length;
	int fd;
	snprintf(path,sizeof(path),"/proc/%d/comm",(int)pid);
	if((fd=open(path,O_RDONLY))<0)return false;
	length=read(fd,name,sizeof(name)-1);
	close(fd);
	if(length<0)return false;
	name[length]=0;
	return !strcmp(name,"shutdown\n");
}

/* Fails with ESRCH when what the state names is gone or is something else. */
static bool shutdown_state_read(pid_t*pid,int*command,time_t*deadline){
	char state[96],*end;
	long process,action;
	long long when;
	struct stat info;
	ssize_t length;
	int fd=open(SHUTDOWN_STATE,O_RDONLY|O_NOFOLLOW);
	if(fd<0)return false;
	/* What root alone wrote and can change. */
	if(fstat(fd,&info)<0||!S_ISREG(info.st_mode)||info.st_uid||(info.st_mode&022)){
		close(fd);errno=EPERM;return false;
	}
	length=read(fd,state,sizeof(state)-1);
	close(fd);
	if(length<0)return false;
	state[length]=0;
	process=strtol(state,&end,10);
	if(end==state){errno=EINVAL;return false;}
	action=strtol(end,&end,10);
	when=strtoll(end,&end,10);
	if(process<=0||process>INT_MAX){errno=EINVAL;return false;}
	if(!shutdown_running((pid_t)process)){errno=ESRCH;return false;}
	if(pid)*pid=(pid_t)process;
	if(command)*command=(int)action;
	if(deadline)*deadline=(time_t)when;
	return true;
}

static int shutdown_cancel(void){
	pid_t pid;
	if(!shutdown_state_read(&pid,NULL,NULL)){
		if(errno==ESRCH)(void)unlink(SHUTDOWN_STATE);
		else if(errno!=ENOENT){perror_msg(SHUTDOWN_STATE);return 1;}
		return 0;
	}
	if(kill(pid,SIGTERM)<0&&errno!=ESRCH){perror_msg(NULL);return 1;}
	if(unlink(SHUTDOWN_STATE)<0&&errno!=ENOENT){perror_msg(SHUTDOWN_STATE);return 1;}
	return 0;
}

static const char*shutdown_action_name(int command){
	return command==RB_AUTOBOOT?"reboot":command==RB_HALT_SYSTEM?"halt":"poweroff";
}

static int shutdown_show(void){
	pid_t pid;
	int command;
	time_t deadline;
	if(!shutdown_state_read(&pid,&command,&deadline)){
		if(errno==ESRCH)(void)unlink(SHUTDOWN_STATE);
		error_msg("no scheduled shutdown");
		return 1;
	}
	return printf("%s scheduled at %lld by process %d\n",
		shutdown_action_name(command),(long long)deadline,(int)pid)<0?1:0;
}

static bool shutdown_delay(const char*text,unsigned*delay,time_t*deadline){
	time_t now=time(NULL);
	unsigned long long value;
	if(now==(time_t)-1)return false;
	if(!text||!strcmp(text,"now"))value=0;
	else if(text[0]=='+'&&parse_ull(text+1,&value,10)&&value<=UINT_MAX/60)value*=60;
	else{
		char*colon=strchr(text,':'),*end;
		long hour,minute;
		int64_t seconds;
		struct tm current;
		if(!colon||strchr(colon+1,':')||!localtime_r(&now,&current))return false;
		hour=strtol(text,&end,10);
		if(end!=colon)return false;
		minute=strtol(colon+1,&end,10);
		if(*end||hour<0||hour>23||minute<0||minute>59)return false;
		seconds=(hour-current.tm_hour)*3600+
			(minute-current.tm_min)*60-current.tm_sec;
		if(seconds<0)seconds+=86400;
		value=(unsigned long long)seconds;
	}
	if(value>UINT_MAX)return false;
	*delay=(unsigned)value,*deadline=now+(time_t)value;
	return true;
}

static char*shutdown_message(int argc,char**argv,int start,int command){
	size_t length=0;
	char*message,*at;
	if(start>=argc)return strdup(command==RB_AUTOBOOT?
		"The system is going down for reboot NOW!":
		"The system is going down NOW!");
	for(int i=start;i<argc;i++){
		size_t add=strlen(argv[i])+(i>start);
		if(add>SIZE_MAX-length-1)return NULL;
		length+=add;
	}
	if(!(message=malloc(length+1)))return NULL;
	at=message;
	for(int i=start;i<argc;i++){
		if(i>start)*at++=' ';
		memcpy(at,argv[i],strlen(argv[i])),at+=strlen(argv[i]);
	}
	*at=0;
	return message;
}

static void shutdown_wall(const char*message){
	int fd=open("/dev/console",O_WRONLY);
	if(fd<0)return;
	(void)full_write(fd,"\nBroadcast message: ",20);
	(void)full_write(fd,message,strlen(message));
	(void)full_write(fd,"\n",1);
	(void)close(fd);
}

int shutdown_main(int argc,char**argv){
	static const struct option long_options[]={
		{"halt",no_argument,NULL,'H'},
		{"help",no_argument,NULL,1},
		{"no-wall",no_argument,NULL,2},
		{"poweroff",no_argument,NULL,'P'},
		{"reboot",no_argument,NULL,'r'},
		{"show",no_argument,NULL,3},
		{NULL,0,NULL,0},
	};
	int command=RB_POWER_OFF,option;
	bool cancel=false,show=false,warn_only=false,no_wall=false,halt=false;
	unsigned delay;
	time_t deadline;
	char*message;
	pid_t child;
	optind=0;
	while((option=getopt_long(argc,argv,"cHhPkr",long_options,NULL))!=-1)switch(option){
		case 'c':cancel=true;break;
		case 'H':halt=true;break;
		case 'h':case 'P':command=RB_POWER_OFF;break;
		case 'k':warn_only=true;break;
		case 'r':command=RB_AUTOBOOT;break;
		case 1:return toolbox_print_help("shutdown")<0?1:0;
		case 2:no_wall=true;break;
		case 3:show=true;break;
		default:return 1;
	}
	if(halt)command=RB_HALT_SYSTEM;
	if(cancel&&show){error_msg("--show and --cancel are mutually exclusive");return 1;}
	if(cancel)return shutdown_cancel();
	if(show)return shutdown_show();
	if(!shutdown_delay(optind<argc?argv[optind]:"now",&delay,&deadline)){
		error_msg("invalid time specification '%s'",optind<argc?argv[optind]:"");return 1;
	}
	if(optind<argc)optind++;
	if(!(message=shutdown_message(argc,argv,optind,command))){perror_msg(NULL);return 1;}
	if(!delay){
		if(!no_wall)shutdown_wall(message);
		free(message);
		return warn_only?0:power_action(command,false,false,NULL);
	}
	if(signal(SIGTERM,shutdown_cancel_handler)==SIG_ERR){perror_msg(NULL);free(message);return 1;}
	/* The name a cancel looks for, whichever way this was started. */
	(void)prctl(PR_SET_NAME,"shutdown",0,0,0);
	child=fork();
	if(child<0){perror_msg(NULL);free(message);return 1;}
	if(child>0){
		if(shutdown_state_write(child,command,deadline)<0){
			int saved=errno;(void)kill(child,SIGTERM);errno=saved;perror_msg(SHUTDOWN_STATE);free(message);return 1;
		}
		printf("%s scheduled at %lld\n",shutdown_action_name(command),(long long)deadline);
		free(message);return 0;
	}
	(void)setsid();
	while(delay&&!shutdown_cancelled){
		unsigned left=shutdown_sleep(delay);
		if(!left)break;
		delay=left;
	}
	if(shutdown_cancelled){(void)unlink(SHUTDOWN_STATE);free(message);return 0;}
	if(!no_wall)shutdown_wall(message);
	free(message);
	if(warn_only){(void)unlink(SHUTDOWN_STATE);return 0;}
	return power_action(command,false,false,NULL);
}
