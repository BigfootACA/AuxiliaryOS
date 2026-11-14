/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include"ipcbus-common.h"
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

static void sensor_json_string(const char*text);

static void sensors_usage(void){
	puts("Usage: sensors [OPTION]...\n"
	     "Display native sensor channels.\n\n"
	     "  -A, --no-adapter     omit adapter lines\n"
	     "  -f, --fahrenheit     show temperatures in Fahrenheit\n"
	     "  -j, --json           write one JSON object per chip\n"
	     "  -u, --raw            show values in their sysfs units\n"
	     "      --hwmon          use the hwmon sysfs view\n"
	     "      --sysroot DIR    read hwmon sysfs below DIR\n"
	     "  -h, --help           display this help");
}

static int sensor_native_read(int bus,const char*path,size_t channel,bool raw,
	int64_t*value){
	ipcbus_writer writer;
	ipcbus_result*result=calloc(1,sizeof(*result));
	int status;
	if(!result)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"channels");
	ipcbus_write_array_begin(&writer);
	ipcbus_write_int(&writer,channel);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	status=ipcbus_call_method_writer(bus,path,"Read",&writer,result);
	ipcbus_writer_fini(&writer);
	if(status>=0&&!ipcbus_view_int(ipcbus_view_at(ipcbus_view_get(result->value,
		raw?"raw":"values"),0),value))status=-1,errno=EPROTO;
	ipcbus_result_release(bus,result);
	free(result);
	return status;
}

static const char*sensor_native_type(ipcbus_view types,int64_t type){
	for(size_t index=0;index<ipcbus_view_count(types);index++){
		ipcbus_view entry=ipcbus_view_at(types,index);
		int64_t current;
		if(ipcbus_view_int(ipcbus_view_get(entry,"type"),&current)&&current==type)
			return ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
	}
	return NULL;
}

static int sensors_native_chip(int bus,const char*path,ipcbus_view types,
	const sensors_options*options){
	ipcbus_result*results=calloc(2,sizeof(*results));
	const char*name;
	int status=0;
	if(!results){
		ktool_perror(path);
		if(options->json){sensor_json_string(path);fputs(":null",stdout);}
		return 1;
	}
	if(ipcbus_read_property(bus,path,"Info",&results[0])<0||
		ipcbus_read_property(bus,path,"Channels",&results[1])<0){
		ktool_error("%s: %s",path,strerror(errno));
		if(options->json){sensor_json_string(path);fputs(":null",stdout);}
		status=1;
		goto done;
	}
	name=ipcbus_view_string(ipcbus_view_get(results[0].value,"name"),NULL);
	if(!name)name=ktool_basename(path);
	if(options->json){sensor_json_string(name);putchar(':');putchar('{');}
	else{
		printf("%s\n",name);
		if(!options->no_adapter)printf("Adapter: %s\n",name);
	}
	ipcbus_view array=ipcbus_view_get(results[1].value,"channels");
	if(ipcbus_view_type(array)!=IPCBUS_TYPE_ARRAY){status=1;goto end;}
	bool first=true;
	for(size_t index=0;index<ipcbus_view_count(array);index++){
		ipcbus_view entry=ipcbus_view_at(array,index);
		const char*label=ipcbus_view_string(ipcbus_view_get(entry,"label"),NULL);
		const char*type_name;
		int64_t type,flags,value;
		char fallback[64];
		if(!ipcbus_view_int(ipcbus_view_get(entry,"type"),&type)||
			!ipcbus_view_int(ipcbus_view_get(entry,"flags"),&flags)){
			status=1;
			continue;
		}
		type_name=sensor_native_type(types,type);
		if(!type_name)type_name="channel";
		if(!label){
			snprintf(fallback,sizeof(fallback),"%s%zu",type_name,index);
			label=fallback;
		}
		bool available=sensor_native_read(bus,path,index,options->raw,&value)>=0;
		bool raw_only=!!(flags&1)&&!(flags&2);
		if(!available)status=1;
		if(options->json){
			if(!first)putchar(',');
			sensor_json_string(label);putchar(':');
			if(!available)fputs("null",stdout);
			else if(options->raw||raw_only)printf("%lld",(long long)value);
			else if(!strcmp(type_name,"temperature")&&options->fahrenheit)
				printf("%.6f",(double)value/1000000.0*9.0/5.0+32.0);
			else printf("%.6f",(double)value/1000000.0);
			first=false;
		}else{
			printf("%s: ",label);
			if(!available)puts("unavailable");
			else if(options->raw)printf("%lld\n",(long long)value);
			else if(raw_only)printf("%lld %s\n",(long long)value,type_name);
			else if(!strcmp(type_name,"temperature")&&options->fahrenheit)
				printf("%+.1f F\n",(double)value/1000000.0*9.0/5.0+32.0);
			else printf("%.6f %s\n",(double)value/1000000.0,type_name);
		}
	}
end:
	if(options->json)putchar('}');
	else putchar('\n');
done:
	ipcbus_result_release(bus,&results[1]);
	ipcbus_result_release(bus,&results[0]);
	free(results);
	return status;
}

static int sensors_native(const sensors_options*options){
	ipcbus_result*results=calloc(2,sizeof(*results));
	int bus,status=0;
	bool first=true;
	if(!results){ktool_perror("sensors");return 1;}
	if((bus=ktool_ipcbus_open())<0){ktool_perror("ipcbus");free(results);return 1;}
	if(ipcbus_read_property(bus,"/kernel/sensor","Sensors",&results[0])<0||
		ipcbus_read_property(bus,"/kernel/sensor","Types",&results[1])<0){
		ktool_perror("/kernel/sensor");
		status=1;
		goto done;
	}
	if(ipcbus_view_type(results[0].value)!=IPCBUS_TYPE_ARRAY||
		ipcbus_view_type(results[1].value)!=IPCBUS_TYPE_ARRAY){status=1;goto done;}
	if(options->json)putchar('{');
	for(size_t index=0;index<ipcbus_view_count(results[0].value);index++){
		const char*path=ipcbus_view_string(ipcbus_view_at(results[0].value,index),NULL);
		if(!path){status=1;continue;}
		if(options->json&&!first)putchar(',');
		if(sensors_native_chip(bus,path,results[1].value,options))status=1;
		first=false;
	}
	if(options->json)puts("}");
done:
	ipcbus_result_release(bus,&results[1]);
	ipcbus_result_release(bus,&results[0]);
	ktool_ipcbus_close(bus);
	free(results);
	return status;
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
		{"hwmon",no_argument,NULL,257},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	sensors_options options={0};
	bool hwmon=false,sysroot=false;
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
			case 256:ktool_set_sysroot(optarg);sysroot=true;break;
			case 257:hwmon=true;break;
			case 'h':sensors_usage();return 0;
			default:sensors_usage();return 1;
		}
	if(optind!=argc){sensors_usage();return 1;}
	if(!hwmon){
		if(sysroot){ktool_error("--sysroot requires --hwmon");return 1;}
		return sensors_native(&options);
	}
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
