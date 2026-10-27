/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<getopt.h>
#include<limits.h>
#include<time.h>

static void upower_usage(void){
	puts("Usage: upower [-d|--dump] [-e|--enumerate] [OPTION]...\n"
	     "Display power supplies from /sys/class/power_supply.\n\n"
	     "  -d, --dump           show every power supply (the default)\n"
	     "  -e, --enumerate      list device object paths\n"
	     "  -v, --version        display version\n"
	     "      --sysroot DIR    read sysfs below DIR\n"
	     "  -h, --help           display this help");
}

static char*read_trimmed(const char*dir,const char*name){
	char path[KTOOL_PATH_MAX],*text;
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return NULL;
	if(!(text=ktool_sysfs_read(path,NULL)))return NULL;
	char*start=text,*end;
	while(isspace((unsigned char)*start))start++;
	end=start+strlen(start);
	while(end>start&&isspace((unsigned char)end[-1]))*--end=0;
	if(start!=text)memmove(text,start,strlen(start)+1);
	return text;
}

static long long read_number(const char*dir,const char*name,bool*present){
	char path[KTOOL_PATH_MAX];
	long long value;
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return 0;
	if(ktool_sysfs_read_ll(path,&value)<0)return 0;
	if(present)*present=true;
	return value;
}

static const char*object_type(const char*type){
	if(type&&!strcasecmp(type,"Battery"))return "battery";
	if(type&&(!strcasecmp(type,"Mains")||!strcasecmp(type,"USB")||!strcasecmp(type,"Wireless")))
		return "line-power";
	return "unknown";
}

static const char*state_name(const char*status){
	if(!status)return "unknown";
	if(!strcasecmp(status,"Charging"))return "charging";
	if(!strcasecmp(status,"Discharging"))return "discharging";
	if(!strcasecmp(status,"Full"))return "fully-charged";
	if(!strcasecmp(status,"Not charging"))return "pending-charge";
	return "unknown";
}

static void format_time(char*out,size_t size,long long seconds){
	if(seconds<=0)strlcpy(out,"",size);
	else snprintf(out,size,"%.1f minutes",(double)seconds/60.0);
}

static long long multiply_saturated(long long left,long long right){
	long long product;
	if(left<0||right<0)return 0;
	if(__builtin_mul_overflow(left,right,&product))return LLONG_MAX;
	return product;
}

static bool scale_energy(long long charge,long long voltage,long long*energy){
	long long microwatt_hours;
	if(charge<0||voltage<=0||!energy)return false;
	microwatt_hours=multiply_saturated(charge,voltage);
	*energy=microwatt_hours==LLONG_MAX?LLONG_MAX:microwatt_hours/1000000;
	return true;
}

static int dump_supply(const char*name){
	char dir[KTOOL_PATH_MAX],path[KTOOL_PATH_MAX],object[160];
	char*type,*status=NULL,*manufacturer=NULL,*model=NULL,*serial=NULL,*technology=NULL;
	bool present_value=false,have_present=false,have_energy=false,have_energy_full=false;
	long long capacity=0,energy=0,energy_full=0,power=0;
	long long current=0,voltage=0,seconds=0,present=0;
	if(snprintf(dir,sizeof(dir),"/sys/class/power_supply/%s",name)>=(int)sizeof(dir))return -1;
	type=read_trimmed(dir,"type");
	status=read_trimmed(dir,"status");
	manufacturer=read_trimmed(dir,"manufacturer");
	model=read_trimmed(dir,"model_name");
	serial=read_trimmed(dir,"serial_number");
	technology=read_trimmed(dir,"technology");
	bool have_capacity=false;
	capacity=read_number(dir,"capacity",&have_capacity);
	present=read_number(dir,"present",&have_present);
	present_value=have_present?present!=0:true;
	energy=read_number(dir,"energy_now",&have_energy);
	energy_full=read_number(dir,"energy_full",&have_energy_full);
	power=read_number(dir,"power_now",NULL);
	current=read_number(dir,"current_now",NULL);
	voltage=read_number(dir,"voltage_now",NULL);
	if(!have_energy||!have_energy_full){
		long long charge=0,charge_full=0,scaled;
		bool have_charge=false,have_charge_full=false;
		if(!have_energy)charge=read_number(dir,"charge_now",&have_charge);
		if(!have_energy_full)charge_full=read_number(dir,"charge_full",&have_charge_full);
		if(have_charge&&scale_energy(charge,voltage,&scaled))
			energy=scaled,have_energy=true;
		if(have_charge_full&&scale_energy(charge_full,voltage,&scaled))
			energy_full=scaled,have_energy_full=true;
	}
	if(status&&have_energy&&have_energy_full&&energy_full>=energy&&
	   (!strcasecmp(status,"Discharging")||!strcasecmp(status,"Charging"))){
		long long remaining=energy_full-energy;
		if(power>0)seconds=multiply_saturated(remaining,3600)/power;
		else if(current>0&&voltage>0){
			long long watts=multiply_saturated(current,voltage)/1000000;
			if(watts>0)seconds=multiply_saturated(remaining,3600)/watts;
		}
	}
	snprintf(object,sizeof(object),"/org/freedesktop/UPower/devices/%s_%s",object_type(type),name);
	printf("Device: %s\n",object);
	printf("  native-path:          %s\n",name);
	printf("  power supply:         yes\n");
	printf("  updated:              %lld seconds ago\n",0LL);
	(void)path;
	printf("  present:              %s\n",have_present?(present_value?"yes":"no"):"unknown");
	printf("  state:                %s\n",state_name(status));
	if(have_capacity)printf("  percentage:           %lld%%\n",capacity);
	else puts("  percentage:           unavailable");
	if(manufacturer)printf("  vendor:               %s\n",manufacturer);
	if(model)printf("  model:                %s\n",model);
	if(serial)printf("  serial:               %s\n",serial);
	if(technology)printf("  technology:           %s\n",technology);
	if(have_energy_full&&energy_full>0&&energy>=0){
		printf("  energy-full:          %.4f Wh\n",(double)energy_full/1000000.0);
		printf("  energy:               %.4f Wh\n",(double)energy/1000000.0);
	}
	if(!strcasecmp(state_name(status),"discharging")&&seconds>0){
		char text[64];format_time(text,sizeof(text),seconds);
		printf("  time to empty:        %s\n",text);
	}else if(!strcasecmp(state_name(status),"charging")&&seconds>0){
		char text[64];format_time(text,sizeof(text),seconds);
		printf("  time to full:         %s\n",text);
	}
	putchar('\n');
	free(type),free(status),free(manufacturer),free(model),free(serial),free(technology);
	return have_capacity?0:1;
}

int upower_main(int argc,char**argv){
	static const struct option long_options[]={
		{"dump",no_argument,NULL,'d'},
		{"enumerate",no_argument,NULL,'e'},
		{"version",no_argument,NULL,'v'},
		{"sysroot",required_argument,NULL,256},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	bool enumerate=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"devh",long_options,NULL))!=-1)
		switch(option){
			case 'd':break;
			case 'e':enumerate=true;break;
			case 'v':puts("upower 1.0 (ktools)");return 0;
			case 256:ktool_set_sysroot(optarg);break;
			case 'h':upower_usage();return 0;
			default:upower_usage();return 1;
		}
	if(optind!=argc){upower_usage();return 1;}
	char**names;
	size_t count=0;
	if(!(names=ktool_sysfs_list("/sys/class/power_supply",NULL,&count))){
		if(errno==ENOENT)return 0;
		ktool_perror("/sys/class/power_supply");return 1;
	}
	int status_code=0;
	for(size_t i=0;i<count;i++){
		if(enumerate){
			char dir[KTOOL_PATH_MAX],*type;
			if(snprintf(dir,sizeof(dir),"/sys/class/power_supply/%s",names[i])>=(int)sizeof(dir))continue;
			type=read_trimmed(dir,"type");
			printf("/org/freedesktop/UPower/devices/%s_%s\n",object_type(type),names[i]);
			free(type);
		}else status_code|=dump_supply(names[i]);
	}
	ktool_sysfs_free_list(names,count);
	return status_code?1:0;
}
