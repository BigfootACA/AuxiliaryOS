// SPDX-License-Identifier: LGPL-3.0-or-later
#include"ipcbus-common.h"
#include"battstats-model.h"
#include<getopt.h>
#include<inttypes.h>
#include<time.h>

#define SUPPLY_ROOT "/kernel/power/supply"
#define BACKLIGHT_ROOT "/kernel/display/backlight"
#define MAX_INPUTS 8
#define NAME_SIZE 160

typedef struct battstats_options{
	char gauge[NAME_SIZE],inputs[MAX_INPUTS][NAME_SIZE],backlight[NAME_SIZE];
	size_t ninputs,napps;
	unsigned seconds,cpu_mw,backlight_mw;
	uid_t apps[APP_CPU_MAX_UIDS];
}battstats_options;

static int read_type(int bus,const char*path,bool battery){
	ipcbus_result result={0};
	if(ipcbus_read_property(bus,path,"Info",&result)<0)return errno;
	const char*type=ipcbus_view_string(ipcbus_view_get(result.value,"type"),NULL);
	bool valid=type&&(battery?!strcmp(type,"Battery"):
		!strcmp(type,"Mains")||!strcmp(type,"Wireless")||!strcmp(type,"UPS")||
		!strcmp(type,"USB")||!strncmp(type,"USB_",4)||!strcmp(type,"BrickID"));
	ipcbus_result_release(bus,&result);
	return valid?0:ENODEV;
}

static int read_supply(int bus,const char*path,uint64_t*gauge){
	ipcbus_result result={0};
	int r=read_type(bus,path,gauge!=NULL);
	if(r)return r;
	if(ipcbus_read_property(bus,path,"Values",&result)<0)return errno;
	r=gauge?battstats_gauge(result.value,gauge):battstats_offline(result.value);
	ipcbus_result_release(bus,&result);
	return r;
}

static int read_backlight(int bus,const battstats_options*opts,uint64_t*out){
	ipcbus_result result={0};
	int64_t max,actual;
	if(ipcbus_read_property(bus,opts->backlight,"Info",&result)<0)return errno;
	bool valid=ipcbus_view_int(ipcbus_view_get(result.value,"max_brightness"),&max);
	ipcbus_result_release(bus,&result);
	if(!valid)return ENODATA;
	if(ktool_ipcbus_read_int(bus,opts->backlight,"ActualBrightness",&actual)<0)return errno;
	char*state=ktool_ipcbus_read_string(bus,opts->backlight,"Power");
	if(!state)return errno;
	bool on=!strcmp(state,"on");
	int r=(!on&&strcmp(state,"off"))?ENODATA:
		battstats_backlight(max,actual,on,opts->backlight_mw,out);
	free(state);
	return r;
}

static bool read_counter(ipcbus_view value,uint64_t*out){
	int64_t n;
	if(!ipcbus_view_int(value,&n)||n<0)return false;
	*out=(uint64_t)n;
	return true;
}

static int read_cpu(int bus,const battstats_options*opts,battstats_sample*out){
	ipcbus_writer w;
	ipcbus_result result={0};
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<opts->napps;i++)ipcbus_write_int(&w,opts->apps[i]);
	ipcbus_write_array_end(&w);
	int r=ipcbus_call_method_writer(bus,APP_CPU_PATH,APP_CPU_METHOD,&w,&result);
	ipcbus_writer_fini(&w);
	if(r<0)return errno;
	r=result.status<0?-result.status:result.status;
	ipcbus_view apps=ipcbus_view_get(result.value,"app_ms");
	if(!r&&(!read_counter(ipcbus_view_get(result.value,"monotonic_ms"),&out->ms)||
	   !read_counter(ipcbus_view_get(result.value,"busy_ms"),&out->busy_ms)||
	   ipcbus_view_type(apps)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(apps)!=opts->napps))r=EPROTO;
	for(size_t i=0;!r&&i<opts->napps;i++)
		if(!read_counter(ipcbus_view_at(apps,i),&out->app_ms[i]))r=EPROTO;
	ipcbus_result_release(bus,&result);
	return r;
}

static int read_generation(int bus,const battstats_options*opts,int64_t generation[2]){
	if(ktool_ipcbus_read_int(bus,SUPPLY_ROOT,"Generation",&generation[0])<0)return errno;
	if(opts->backlight[0]&&ktool_ipcbus_read_int(bus,BACKLIGHT_ROOT,"Generation",&generation[1])<0)return errno;
	return 0;
}

static int read_sample(int bus,const battstats_options*opts,const int64_t generation[2],
	battstats_sample*out){
	int64_t after[2]={0};
	int r;
	*out=(battstats_sample){0};
	for(size_t i=0;i<opts->ninputs;i++)
		if((r=read_supply(bus,opts->inputs[i],NULL)))return r;
	if((r=read_supply(bus,opts->gauge,&out->battery_uw)))return r;
	if(opts->backlight[0]&&(r=read_backlight(bus,opts,&out->backlight_uw)))return r;
	if((r=read_cpu(bus,opts,out)))return r;
	if((r=read_generation(bus,opts,after)))return r;
	return memcmp(after,generation,sizeof(after))?EAGAIN:0;
}

static int measure(int bus,const battstats_options*opts){
	battstats_sample a,b;
	battstats_energy sum={0};
	int64_t generation[2]={0};
	int r=read_generation(bus,opts,generation);
	if(r||(r=read_sample(bus,opts,generation,&a)))return r;
	uint64_t start=a.ms;
	for(unsigned s=0;s<opts->seconds;s++){
		struct timespec left={.tv_sec=1};
		while(nanosleep(&left,&left)<0)if(errno!=EINTR)return errno;
		if((r=read_sample(bus,opts,generation,&b)))return r;
		battstats_energy e;
		if((r=battstats_interval(&a,&b,opts->napps,opts->cpu_mw,&e)))return r;
		sum.battery_uj+=e.battery_uj;
		sum.cpu_uj+=e.cpu_uj;
		sum.backlight_uj+=e.backlight_uj;
		sum.other_uj+=e.other_uj;
		sum.capped|=e.capped;
		for(size_t i=0;i<opts->napps;i++)sum.app_uj[i]+=e.app_uj[i];
		a=b;
	}
	printf("window_ms %"PRIu64"\nbattery_uj %"PRIu64"\ncpu_uj %"PRIu64"\n",
		a.ms-start,sum.battery_uj,sum.cpu_uj);
	if(opts->backlight[0])printf("backlight_uj %"PRIu64"\n",sum.backlight_uj);
	printf("unattributed_uj %"PRIu64"\ncapped %s\n",sum.other_uj,sum.capped?"yes":"no");
	uint64_t other_cpu=sum.cpu_uj;
	for(size_t i=0;i<opts->napps;i++){
		printf("app_uid %u cpu_uj %"PRIu64"\n",(unsigned)opts->apps[i],sum.app_uj[i]);
		other_cpu-=sum.app_uj[i];
	}
	printf("other_cpu_uj %"PRIu64"\n",other_cpu);
	return ferror(stdout)?EIO:0;
}

static bool number(const char*arg,unsigned min,unsigned max,unsigned*out){
	uint64_t value;
	if(!arg||arg[0]<'0'||arg[0]>'9'||!ktool_parse_u64(arg,&value,10)||
	   value<min||value>max)return false;
	*out=(unsigned)value;
	return true;
}

static bool name_path(char*path,const char*root,const char*name){
	if(!name[0]||strchr(name,'/')||!strcmp(name,".")||!strcmp(name,".."))return false;
	int len=snprintf(path,NAME_SIZE,"%s/%s",root,name);
	return len>0&&len<NAME_SIZE;
}

static void usage(FILE*out){
	fputs("Usage: battstats -b BATTERY -c INPUT [-c INPUT...] -p CPU_MW\n"
	      "                 [-s SECONDS] [-l BACKLIGHT -m MAX_BACKLIGHT_MW] [APP_UID...]\n"
	      "Estimate battery, CPU and optional backlight energy over 1-60 seconds.\n"
	      "Name the power supply objects for the battery gauge and all external inputs.\n"
	      "Use calibrated mW per busy CPU core and at maximum backlight brightness.\n",out);
}

int battstats_main(int argc,char**argv){
	static const struct option long_options[]={
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	battstats_options opts={.seconds=5};
	int c;
	while((c=getopt_long(argc,argv,"b:c:p:s:l:m:h",long_options,NULL))!=-1)switch(c){
		case 'b':if(opts.gauge[0]||!name_path(opts.gauge,SUPPLY_ROOT,optarg))goto bad;break;
		case 'c':
			if(opts.ninputs==MAX_INPUTS||!name_path(opts.inputs[opts.ninputs],SUPPLY_ROOT,optarg))goto bad;
			for(size_t i=0;i<opts.ninputs;i++)if(!strcmp(opts.inputs[i],opts.inputs[opts.ninputs]))goto bad;
			opts.ninputs++;
			break;
		case 'p':if(!number(optarg,1,BATTSTATS_MAX_MW,&opts.cpu_mw))goto bad;break;
		case 's':if(!number(optarg,1,60,&opts.seconds))goto bad;break;
		case 'l':if(opts.backlight[0]||!name_path(opts.backlight,BACKLIGHT_ROOT,optarg))goto bad;break;
		case 'm':if(!number(optarg,1,BATTSTATS_MAX_MW,&opts.backlight_mw))goto bad;break;
		case 'h':usage(stdout);return 0;
		default:goto bad;
	}
	if(!opts.gauge[0]||!opts.ninputs||!opts.cpu_mw||(!!opts.backlight[0]!=!!opts.backlight_mw))goto bad;
	for(int i=optind;i<argc;i++){
		unsigned uid;
		if(opts.napps==APP_CPU_MAX_UIDS||!number(argv[i],APP_UID_BASE,APP_UID_END-1,&uid))goto bad;
		for(size_t j=0;j<opts.napps;j++)if(opts.apps[j]==uid)goto bad;
		opts.apps[opts.napps++]=uid;
	}
	int bus=ktool_ipcbus_open();
	int r=bus<0?errno:measure(bus,&opts);
	ktool_ipcbus_close(bus);
	if(!r)return 0;
	ktool_error("estimate unavailable: %s",r==EBUSY?"external power is online":strerror(r));
	return 1;
bad:
	usage(stderr);
	return 2;
}
