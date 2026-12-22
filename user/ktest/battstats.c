// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../ktools/battstats-model.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

#define CLI_REPORT "/run/test-battstats"

extern bool service_report(const char*unit,const char*output,const char*marker,char*text,size_t size);

static int read_cpu(int bus,int64_t first,int64_t second,int64_t*out){
	ipcbus_writer w;
	ipcbus_result reply={0};
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	ipcbus_write_int(&w,first);
	ipcbus_write_int(&w,second);
	ipcbus_write_array_end(&w);
	int r=ipcbus_call_method_writer(bus,APP_CPU_PATH,APP_CPU_METHOD,&w,&reply);
	ipcbus_writer_fini(&w);
	if(r<0)return errno;
	r=reply.status<0?-reply.status:reply.status;
	ipcbus_view app=ipcbus_view_get(reply.value,"app_ms");
	if(!r&&(!ipcbus_view_int(ipcbus_view_get(reply.value,"busy_ms"),out)||
	   ipcbus_view_count(app)!=2||!ipcbus_view_int(ipcbus_view_at(app,0),out+1)||
	   !ipcbus_view_int(ipcbus_view_at(app,1),out+2)))r=EPROTO;
	ipcbus_result_release(bus,&reply);
	return r;
}

static uint64_t now_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;
	return (uint64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}

static void test_cpu(void(*check)(bool,const char*)){
	const uid_t uid=APP_UID_END-1,unused=APP_UID_END-2;
	int64_t start[3]={0},end[3]={0};
	int bus=ipcbus_create(),status;
	int r=bus<0?errno:read_cpu(bus,uid,unused,start);
	check(r==0,"battstats reads cumulative App and total CPU counters");
	if(r){if(bus>=0)ipcbus_destroy(bus);return;}
	check(read_cpu(bus,uid,uid,end)==EINVAL,"battstats CPU counters reject duplicate UIDs");
	check(read_cpu(bus,APP_UID_END,unused,end)==EINVAL,"battstats CPU counters reject non-App UIDs");
	pid_t pid=fork();
	if(pid==0){
		if(setuid(uid))_exit(1);
		/* A descendant leaving before the next read still counts. */
		pid_t child=fork();
		if(child==0){
			uint64_t at=now_ms();
			if(!at)_exit(2);
			while(now_ms()-at<150){ }
			int client=ipcbus_create();
			if(client<0)_exit(3);
			int denied=read_cpu(client,uid,unused,end);
			_exit(denied==EACCES||denied==EPERM?0:4);
		}
		if(child<0||waitpid(child,&status,0)!=child||status)_exit(5);
		_exit(0);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&status==0,
		"battstats denies cross-App CPU queries from an unprivileged App");
	r=read_cpu(bus,uid,unused,end);
	check(!r&&end[1]>start[1]&&end[2]==start[2]&&end[0]-start[0]>=end[1]-start[1],
		"battstats charges exited descendants to their own UID only");
	ipcbus_destroy(bus);
}

static ipcbus_view gauge(ipcbus_writer*w,bool present,const char*status,int64_t ua,int64_t uv){
	const void*data=NULL;size_t len=0;
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"present");ipcbus_write_bool(w,present);
	ipcbus_write_key(w,"status");ipcbus_write_string(w,status);
	ipcbus_write_key(w,"current_now");ipcbus_write_int(w,ua);
	ipcbus_write_key(w,"voltage_now");ipcbus_write_int(w,uv);
	ipcbus_write_map_end(w);
	if(ipcbus_writer_finish(w,&data,&len))return (ipcbus_view){0};
	return ipcbus_view_root(data,len,NULL);
}

static ipcbus_view charger(ipcbus_writer*w,int online){
	const void*data=NULL;size_t len=0;
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"online");
	if(online<0)ipcbus_write_null(w);
	else ipcbus_write_bool(w,online);
	ipcbus_write_map_end(w);
	if(ipcbus_writer_finish(w,&data,&len))return (ipcbus_view){0};
	return ipcbus_view_root(data,len,NULL);
}

static int capture(char*const argv[],char*out,size_t cap){
	int fd[2],status=0;
	if(pipe(fd))return -1;
	pid_t pid=fork();
	if(pid==0){
		close(fd[0]);
		if(dup2(fd[1],STDOUT_FILENO)<0||dup2(fd[1],STDERR_FILENO)<0)_exit(127);
		close(fd[1]);
		// power supply properties are only for the administrator's tools
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_ADMIN,0,0,0))_exit(126);
		execv(argv[0],argv);
		_exit(127);
	}
	close(fd[1]);
	size_t used=0;
	for(ssize_t n;used+1<cap;used+=(size_t)n){
		n=read(fd[0],out+used,cap-1-used);
		if(n<=0)break;
	}
	out[used]=0;
	close(fd[0]);
	if(pid<0||waitpid(pid,&status,0)!=pid||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

/* What test-battstats runs: only a unit with the admin grant may start the applet as admin. */
int ktest_battstats_cli(void){
	char out[512]={0};
	unsigned long long ms=0,battery=0,cpu=0,backlight=0,other=0;
	int status;
	/* Backlight IPCBus instances use numeric collection IDs. */
	char*good[]={"/bin/battstats","-b","battstats-gauge","-c","battstats-offline","-s","1",
		"-p","100","-l","1","-m","500","100000",NULL};
	char*plugged[]={"/bin/battstats","-b","battstats-gauge","-c","battstats-offline",
		"-c","battstats-online","-p","100","100000",NULL};
	char*missing[]={"/bin/battstats","-b","battstats-missing","-c","battstats-offline",
		"-p","100",NULL};
	status=capture(good,out,sizeof(out));
	bool balanced=status==0&&sscanf(out,
		"window_ms %llu\nbattery_uj %llu\ncpu_uj %llu\nbacklight_uj %llu\nunattributed_uj %llu",
		&ms,&battery,&cpu,&backlight,&other)==5&&ms>=1000&&
		battery==2000*ms&&backlight==200*ms&&battery==cpu+backlight+other&&strstr(out,"app_uid 100000 ");
	if(!balanced)fprintf(stderr,"battstats fixture exit=%d output=[%s]\n",status,out);
	bool refused=capture(plugged,out,sizeof(out))==1&&strstr(out,"external power is online")&&!strstr(out,"battery_uj");
	bool absent=capture(missing,out,sizeof(out))==1&&strstr(out,"estimate unavailable")&&!strstr(out,"battery_uj");
	int length=snprintf(out,sizeof(out),"Battstats: balanced=%d refused=%d absent=%d\n",balanced,refused,absent);
	int fd=open(CLI_REPORT,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	if(fd<0)return 1;
	bool written=write(fd,out,(size_t)length)==length;
	close(fd);
	return written&&balanced&&refused&&absent?0:1;
}

static void test_cli(void(*check)(bool,const char*)){
	char text[128];
	check(service_report("test-battstats",CLI_REPORT,"absent=",text,sizeof(text)),
		"the battstats applet unit reports its results");
	check(strstr(text,"balanced=1")!=NULL,
		"battstats applet reads real ipcbus fixture properties and reports a balanced window");
	check(strstr(text,"refused=1")!=NULL,
		"battstats applet refuses mixed offline and online inputs without a report");
	check(strstr(text,"absent=1")!=NULL,
		"battstats applet reports a missing gauge without a fabricated zero");
}

void ktest_battstats(void(*check)(bool,const char*)){
	ipcbus_writer w;
	uint64_t power=0;
	battstats_sample a={.ms=1000,.battery_uw=1000000,.backlight_uw=100000};
	battstats_sample b={.ms=2000,.battery_uw=3000000,.backlight_uw=300000,
		.busy_ms=400,.app_ms={200,100}};
	battstats_energy e;
	check(!battstats_gauge(gauge(&w,true,"Discharging",-500000,4000000),&power)&&power==2000000,
		"battstats converts bq-style signed current and voltage to draw");
	ipcbus_writer_fini(&w);
	check(battstats_gauge(gauge(&w,true,"Charging",-500000,4000000),&power)==ENODATA,
		"battstats rejects a charging gauge even with negative current");
	ipcbus_writer_fini(&w);
	check(battstats_gauge(gauge(&w,false,"Discharging",-500000,4000000),&power)==ENODATA,
		"battstats rejects an absent pack");
	ipcbus_writer_fini(&w);
	check(battstats_gauge(gauge(&w,true,"Discharging",500000,4000000),&power)==ENODATA,
		"battstats rejects contradictory current");
	ipcbus_writer_fini(&w);
	check(battstats_gauge(gauge(&w,true,"Discharging",INT64_MIN,4000000),&power)==ENODATA,
		"battstats rejects an out of range current before negating it");
	ipcbus_writer_fini(&w);
	check(!battstats_offline(charger(&w,0)),"battstats accepts a confirmed offline charger");
	ipcbus_writer_fini(&w);
	check(battstats_offline(charger(&w,1))==EBUSY,"battstats rejects an online charger");
	ipcbus_writer_fini(&w);
	check(battstats_offline(charger(&w,-1))==ENODATA,"battstats rejects an unknown charger state");
	ipcbus_writer_fini(&w);
	check(!battstats_backlight(100,60,true,500,&power)&&power==300000&&
		!battstats_backlight(100,60,false,500,&power)&&power==0,
		"battstats scales active backlight draw and excludes a powered-off backlight");
	check(battstats_backlight(100,101,true,500,&power)==ENODATA,
		"battstats rejects impossible backlight readings");
	check(!battstats_interval(&a,&b,2,1000,&e)&&!e.capped&&e.battery_uj==2000000&&
		e.cpu_uj==400000&&e.backlight_uj==200000&&e.other_uj==1400000&&
		e.app_uj[0]==200000&&e.app_uj[1]==100000,
		"battstats integrates endpoints and shares CPU energy without double counting");
	check(!battstats_interval(&a,&b,2,10000,&e)&&e.capped&&
		e.cpu_uj+e.backlight_uj+e.other_uj==e.battery_uj&&
		e.cpu_uj==1904761&&e.backlight_uj==95238&&e.app_uj[0]==952380,
		"battstats scales overbudget components down against battery draw");
	a.battery_uw=b.battery_uw=BATTSTATS_MAX_POWER_UW;
	b.ms=a.ms+BATTSTATS_MAX_INTERVAL_MS;b.busy_ms=2000000;
	check(!battstats_interval(&a,&b,2,BATTSTATS_MAX_MW,&e)&&e.capped&&
		e.cpu_uj>2499000000U&&e.cpu_uj+e.backlight_uj+e.other_uj==e.battery_uj,
		"battstats scaling does not overflow with large input");
	b.ms=4000;
	check(battstats_interval(&a,&b,2,1000,&e)==EAGAIN,"battstats rejects gaps between samples");
	b.ms=2000;b.busy_ms=250;
	check(battstats_interval(&a,&b,2,1000,&e)==ERANGE,"battstats rejects impossible App CPU shares");
	a.app_ms[1]=101;b.busy_ms=400;
	check(battstats_interval(&a,&b,2,1000,&e)==EAGAIN,"battstats rejects reset App counters");
	test_cpu(check);
	test_cli(check);
}
