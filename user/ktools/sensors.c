/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<getopt.h>
#include<limits.h>

enum sensor_kind{
	SENSOR_TEMP,SENSOR_FAN,SENSOR_VOLTAGE,SENSOR_CURRENT,
	SENSOR_POWER,SENSOR_HUMIDITY,
};

typedef struct sensor_file{
	const char*prefix;
	const char*suffix;
	const char*unit;
	enum sensor_kind kind;
}sensor_file;

static const sensor_file sensor_files[]={
	{"temp","_input","C",SENSOR_TEMP},
	{"fan","_input","RPM",SENSOR_FAN},
	{"in","_input","V",SENSOR_VOLTAGE},
	{"curr","_input","A",SENSOR_CURRENT},
	{"power","_input","W",SENSOR_POWER},
	{"humidity","_input","%",SENSOR_HUMIDITY},
};

typedef struct sensors_options{
	bool raw,no_adapter,fahrenheit,json;
}sensors_options;

static void sensors_usage(void){
	puts("Usage: sensors [OPTION]...\n"
	     "Display hardware-monitor channels from /sys/class/hwmon.\n\n"
	     "  -A, --no-adapter     omit adapter lines\n"
	     "  -f, --fahrenheit     show temperatures in Fahrenheit\n"
	     "  -j, --json           write one JSON object per chip\n"
	     "  -u, --raw            show values in their sysfs units\n"
	     "      --sysroot DIR    read sysfs below DIR\n"
	     "  -h, --help           display this help");
}

static const sensor_file*sensor_match(const char*name,unsigned*channel){
	const char*number;
	for(size_t i=0;i<ARRAY_SIZE(sensor_files);i++){
		const sensor_file*kind=&sensor_files[i];
		size_t prefix=strlen(kind->prefix);
		if(strncmp(name,kind->prefix,prefix))continue;
		number=name+prefix;
		if(!*number)continue;
		char*end;
		errno=0;
		unsigned long value=strtoul(number,&end,10);
		if(errno||end==number||value>UINT_MAX||strcmp(end,kind->suffix))continue;
		*channel=(unsigned)value;
		return kind;
	}
	return NULL;
}

static char*sensor_label(const char*dir,const char*prefix,unsigned channel){
	char path[KTOOL_PATH_MAX],name[64],*text,*trimmed;
	if(snprintf(name,sizeof(name),"%s%u_label",prefix,channel)>=(int)sizeof(name))return NULL;
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return NULL;
	if(!(text=ktool_sysfs_read(path,NULL)))return NULL;
	trimmed=text;
	while(isspace((unsigned char)*trimmed))trimmed++;
	char*end=trimmed+strlen(trimmed);
	while(end>trimmed&&isspace((unsigned char)end[-1]))*--end=0;
	if(trimmed!=text)memmove(text,trimmed,strlen(trimmed)+1);
	return text;
}

static void sensor_json_string(const char*text){
	putchar('"');
	for(;text&&*text;text++){
		if(*text=='"'||*text=='\\')putchar('\\');
		if((unsigned char)*text<0x20)printf("\\u%04x",(unsigned char)*text);
		else putchar(*text);
	}
	putchar('"');
}

static void sensor_value(
	const sensors_options*o,const sensor_file*kind,long long value,bool first
){
	double shown=(double)value;
	if(!o->raw)switch(kind->kind){
		case SENSOR_TEMP:shown/=1000.0;break;
		case SENSOR_VOLTAGE:shown/=1000.0;break;
		case SENSOR_CURRENT:shown/=1000.0;break;
		case SENSOR_POWER:shown/=1000000.0;break;
		case SENSOR_HUMIDITY:shown/=1000.0;break;
		default:break;
	}
	if(kind->kind==SENSOR_TEMP&&o->fahrenheit)shown=shown*9.0/5.0+32.0;
	if(o->json){
		if(!first)putchar(',');
		printf("%.3f",shown);
	}else if(kind->kind==SENSOR_TEMP)
		printf("%+.1f%s",shown,o->fahrenheit?"F":"C");
	else if(kind->kind==SENSOR_VOLTAGE)printf("%.2f V",shown);
	else if(kind->kind==SENSOR_CURRENT)printf("%.2f A",shown);
	else if(kind->kind==SENSOR_POWER)printf("%.2f W",shown);
	else if(kind->kind==SENSOR_HUMIDITY)printf("%.1f %%",shown);
	else printf("%lld %s",value,kind->unit);
}

static int sensors_chip(
	const char*base,const char*chip,const sensors_options*options
){
	char dir[KTOOL_PATH_MAX],*name_text,*name;
	char**files;
	size_t count=0,shown=0;
	bool first=true,incomplete=false;
	if(snprintf(dir,sizeof(dir),"%s/%s",base,chip)>=(int)sizeof(dir))return -1;
	if(!(files=ktool_sysfs_list(dir,NULL,&count)))return -1;
	{
		char path[KTOOL_PATH_MAX];
		name_text=snprintf(path,sizeof(path),"%s/name",dir)<(int)sizeof(path)?
			ktool_sysfs_read(path,NULL):NULL;
	}
	if(!name_text)incomplete=true;
	name=name_text?name_text:(char*)chip;
	for(char*end=name+strlen(name);end>name&&isspace((unsigned char)end[-1]);)*--end=0;
	if(!options->json){
		printf("%s\n",name);
		if(!options->no_adapter)printf("Adapter: %s\n",name);
	}
	for(size_t i=0;i<count;i++){
		unsigned channel;
		const sensor_file*kind=sensor_match(files[i],&channel);
		if(!kind)continue;
		/* Only *_input is a value; labels and limits are read beside it. */
		{
			char path[KTOOL_PATH_MAX],label_name[64],*label;
			long long value;
			bool readable;
			if(snprintf(path,sizeof(path),"%s/%s",dir,files[i])>=(int)sizeof(path)){
				incomplete=true;
				continue;
			}
			label=sensor_label(dir,kind->prefix,channel);
			if(snprintf(label_name,sizeof(label_name),"%s%u",kind->prefix,channel)>=(int)sizeof(label_name)){
				free(label);
				incomplete=true;
				continue;
			}
			readable=ktool_sysfs_read_ll(path,&value)==0;
			if(!readable)incomplete=true;
			if(options->json){
				if(first)printf("{");
				else putchar(',');
				sensor_json_string(label?:label_name);
				putchar(':');
				if(readable)sensor_value(options,kind,value,first);
				else fputs("null",stdout);
			}else{
				printf("%s: ",label?:label_name);
				if(readable)sensor_value(options,kind,value,first);
				else fputs("unavailable",stdout);
				putchar('\n');
			}
			first=false;
			free(label);
			shown++;
		}
	}
	if(options->json){
		if(shown)puts("}");
	}
	free(name_text);
	ktool_sysfs_free_list(files,count);
	return incomplete?1:0;
}

int sensors_main(int argc,char**argv){
	static const struct option long_options[]={
		{"no-adapter",no_argument,NULL,'A'},
		{"fahrenheit",no_argument,NULL,'f'},
		{"raw",no_argument,NULL,'u'},
		{"json",no_argument,NULL,'j'},
		{"sysroot",required_argument,NULL,256},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	sensors_options options={0};
	char**chips;
	size_t count=0;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"Afujh",long_options,NULL))!=-1)
		switch(option){
			case 'A':options.no_adapter=true;break;
			case 'f':options.fahrenheit=true;break;
			case 'u':options.raw=true;break;
			case 'j':options.json=true;break;
			case 256:ktool_set_sysroot(optarg);break;
			case 'h':sensors_usage();return 0;
			default:sensors_usage();return 1;
		}
	if(optind!=argc){sensors_usage();return 1;}
	if(!(chips=ktool_sysfs_list("/sys/class/hwmon","hwmon",&count))){
		if(errno==ENOENT)return 0;
		ktool_perror("/sys/class/hwmon");
		return 1;
	}
	for(size_t i=0;i<count;i++){
		int r=sensors_chip("/sys/class/hwmon",chips[i],&options);
		if(r<0){
			ktool_perror(chips[i]);
			status=1;
		}else if(r)status=1;
	}
	ktool_sysfs_free_list(chips,count);
	return status;
}
