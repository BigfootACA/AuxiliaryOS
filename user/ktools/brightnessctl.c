/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<getopt.h>
#include<limits.h>

static void brightness_usage(void){
	puts("Usage: brightnessctl [OPTION]... [VALUE]\n"
	     "Read or set a backlight through /sys/class/backlight.\n\n"
	     "  -l, --list             list backlights\n"
	     "  -d, --device NAME      select a backlight\n"
	     "  -c, --class CLASS      device class (backlight)\n"
	     "  -s, --save             save the current brightness\n"
	     "  -r, --restore          restore the saved brightness\n"
	     "  -g, --get              print the current value\n"
	     "  -m, --machine-readable print device, brightness and maximum\n"
	     "      --raw              print only the brightness\n"
	     "      --save-file FILE   use FILE instead of /var/lib/brightnessctl\n"
	     "      --sysroot DIR      read sysfs below DIR\n"
	     "  -h, --help             display this help\n\n"
	     "VALUE is an absolute number, a percentage, +N, -N, +N%, -N% or max.");
}

static int read_ll(const char*dir,const char*name,long long*value){
	char path[KTOOL_PATH_MAX];
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return -1;
	return ktool_sysfs_read_ll(path,value);
}

static int write_ll(const char*dir,const char*name,long long value){
	char path[KTOOL_PATH_MAX],text[32];
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return -1;
	snprintf(text,sizeof(text),"%lld\n",value);
	return ktool_sysfs_write(path,text);
}

static int find_device(const char*requested,char*name,size_t size){
	char**names;
	size_t count=0;
	if(requested){
		if(!*requested||strchr(requested,'/')||strlen(requested)>=size)
			return errno=EINVAL,-1;
		strlcpy(name,requested,size);
		return 0;
	}
	if(!(names=ktool_sysfs_list("/sys/class/backlight",NULL,&count)))return -1;
	if(count)strlcpy(name,names[0],size);
	ktool_sysfs_free_list(names,count);
	if(!count)return errno=ENODEV,-1;
	return 0;
}

static bool parse_value(const char*text,long long maximum,long long current,long long*out){
	bool relative=false,percent=false,add=false;
	char number[32];
	unsigned long long parsed;
	long long value;
	if(!text)return false;
	if(!strcmp(text,"max")){*out=maximum;return true;}
	if(*text=='+')add=true,relative=true,text++;
	else if(*text=='-')relative=true,text++;
	size_t length=strlen(text);
	if(length&&text[length-1]=='%')percent=true,length--;
	if(!length||length>=sizeof(number))return false;
	memcpy(number,text,length);
	number[length]=0;
	if(!ktool_parse_u64(number,&parsed,10))return false;
	if(parsed>LLONG_MAX)return false;
	value=(long long)parsed;
	if(percent)value=value>=100?maximum:
		maximum/100*value+(maximum%100*value+50)/100;
	if(relative){
		if(value>maximum)value=maximum;
		value=add?(value>LLONG_MAX-current?LLONG_MAX:current+value):current-value;
	}
	if(value<0)value=0;
	if(value>maximum)value=maximum;
	*out=value;
	return true;
}

#define BRIGHTNESS_SAVE_DEFAULT "/var/lib/brightnessctl"

static int save_state(const char*file,const char*name,long long brightness){
	char data[192];
	/* The saved record is exactly "backlight NAME BRIGHTNESS\n". */
	int length=snprintf(data,sizeof(data),"backlight %s %lld\n",name,brightness);
	int fd;
	if(length<0||(size_t)length>=sizeof(data))return -1;
	if(!strcmp(file,BRIGHTNESS_SAVE_DEFAULT)){
		(void)mkdir("/var/lib",0755);
		(void)mkdir("/var/lib/brightnessctl",0755);
	}else if(strchr(file,'/')){
		char dir[KTOOL_PATH_MAX],*slash;
		strlcpy(dir,file,sizeof(dir));
		if((slash=strrchr(dir,'/')))slash[1]=0,(void)mkdir(dir,0755);
	}
	if((fd=open(file,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600))<0)return -1;
	if(ktool_write_all(fd,data,(size_t)length)<0){
		int saved=errno;
		close(fd);
		return errno=saved,-1;
	}
	return close(fd);
}

static int read_state_all(int fd,char*data,size_t capacity,size_t*length){
	size_t used=0;
	for(;;){
		ssize_t got;
		if(used==capacity){
			char extra;
			got=read(fd,&extra,1);
			if(got<0&&errno==EINTR)continue;
			if(got<0)return -1;
			if(got)return errno=EOVERFLOW,-1;
			*length=used;
			return 0;
		}
		got=read(fd,data+used,capacity-used);
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(!got){*length=used;return 0;}
		used+=(size_t)got;
	}
}

static int load_state(const char*file,const char*name,long long*brightness){
	char data[192],stored_name[128];
	char*number,*end,*at;
	size_t length,name_length;
	long long value;
	int fd;
	if(!brightness)return errno=EINVAL,-1;
	if((fd=open(file,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)return -1;
	if(read_state_all(fd,data,sizeof(data)-1,&length)<0){
		int saved=errno;
		close(fd);
		return errno=saved,-1;
	}
	{
		int saved=errno;
		close(fd);
		errno=saved;
	}
	data[length]=0;
	if(length<=sizeof("backlight ")||
	   strncmp(data,"backlight ",sizeof("backlight ")-1))
		return errno=ENODATA,-1;
	number=strchr(data+sizeof("backlight ")-1,' ');
	name_length=number?number-(data+sizeof("backlight ")-1):0;
	if(!name_length||name_length>=sizeof(stored_name))return errno=ENODATA,-1;
	memcpy(stored_name,data+sizeof("backlight ")-1,name_length);
	stored_name[name_length]=0;
	if(strcmp(stored_name,name)||number[1]<'0'||number[1]>'9')
		return errno=ENODATA,-1;
	errno=0;
	value=strtoll(number+1,&end,10);
	if(errno==ERANGE)return -1;
	if(errno||end==number+1||!isspace((unsigned char)*end))
		return errno=ENODATA,-1;
	for(at=end;at<data+length;at++)
		if(!isspace((unsigned char)*at))return errno=ENODATA,-1;
	if(value<0)return errno=ENODATA,-1;
	*brightness=value;
	return 0;
}

int brightnessctl_main(int argc,char**argv){
	static const struct option long_options[]={
		{"list",no_argument,NULL,'l'},
		{"device",required_argument,NULL,'d'},
		{"class",required_argument,NULL,'c'},
		{"save",no_argument,NULL,'s'},
		{"restore",no_argument,NULL,'r'},
		{"get",no_argument,NULL,'g'},
		{"machine-readable",no_argument,NULL,'m'},
		{"raw",no_argument,NULL,257},
		{"save-file",required_argument,NULL,258},
		{"sysroot",required_argument,NULL,256},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*device=NULL,*class="backlight",*value_text=NULL;
	const char*save_file=BRIGHTNESS_SAVE_DEFAULT;
	bool list=false,machine=false,raw=false,save=false,restore=false,get=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"ld:c:srgm",long_options,NULL))!=-1)
		switch(option){
			case 'l':list=true;break;
			case 'd':device=optarg;break;
			case 'c':class=optarg;break;
			case 's':save=true;break;
			case 'r':restore=true;break;
			case 'g':get=true;break;
			case 'm':machine=true;break;
			case 257:raw=true;break;
			case 258:save_file=optarg;break;
			case 256:ktool_set_sysroot(optarg);break;
			case 'h':brightness_usage();return 0;
			default:brightness_usage();return 1;
		}
	if(optind<argc)value_text=argv[optind++];
	if(optind!=argc){brightness_usage();return 1;}
	if(save&&restore){ktool_error("--save and --restore are mutually exclusive");return 1;}
	if((save||restore)&&value_text){ktool_error("a value cannot be used with --save or --restore");return 1;}
	if(strcmp(class,"backlight")){
		ktool_error("class '%s' is not a backlight",class);return 1;
	}
	char**names;
	size_t count=0;
	if(list){
		int status=0;
		if(!(names=ktool_sysfs_list("/sys/class/backlight",NULL,&count))){
			if(errno==ENOENT)return 0;
			ktool_perror("/sys/class/backlight");return 1;
		}
		for(size_t i=0;i<count;i++){
			char dir[KTOOL_PATH_MAX];
			long long brightness=0,maximum=0;
			if(snprintf(dir,sizeof(dir),"/sys/class/backlight/%s",names[i])>=(int)sizeof(dir))continue;
			if(read_ll(dir,"brightness",&brightness)<0||read_ll(dir,"max_brightness",&maximum)<0){
				ktool_perror(names[i]);
				status=1;
				continue;
			}
			fputs("Device '",stdout),ktool_print_text(stdout,names[i]);
			printf("' of class 'backlight':\n  Current brightness: %lld (%lld%%)\n  Max brightness: %lld\n\n",
				brightness,maximum?brightness*100/maximum:0,maximum);
		}
		ktool_sysfs_free_list(names,count);
		return status;
	}
	char name[128],dir[KTOOL_PATH_MAX];
	long long brightness=0,maximum=0;
	if(find_device(device,name,sizeof(name))<0){
		ktool_perror("/sys/class/backlight");return 1;
	}
	if(snprintf(dir,sizeof(dir),"/sys/class/backlight/%s",name)>=(int)sizeof(dir))return 1;
	if(read_ll(dir,"brightness",&brightness)<0||read_ll(dir,"max_brightness",&maximum)<0){
		ktool_perror(name);return 1;
	}
	if(brightness<0||maximum<0||brightness>maximum){
		errno=EIO;
		ktool_perror(name);return 1;
	}
	if(restore){
		long long target;
		if(load_state(save_file,name,&target)<0){ktool_perror(save_file);return 1;}
		if(target<0||target>maximum){errno=ERANGE;ktool_perror(save_file);return 1;}
		if(write_ll(dir,"brightness",target)<0){ktool_perror(name);return 1;}
		brightness=target;
	}else if(value_text){
		long long target;
		if(!parse_value(value_text,maximum,brightness,&target)){
			ktool_error("invalid brightness '%s'",value_text);return 1;
		}
		if(write_ll(dir,"brightness",target)<0){ktool_perror(name);return 1;}
		brightness=target;
	}else if(save&&save_state(save_file,name,brightness)<0){
		ktool_perror(save_file);return 1;
	}
	if(get||raw)printf("%lld\n",brightness);
	else if(machine){
		ktool_print_text(stdout,name);
		printf(",%lld,%lld\n",brightness,maximum);
	}else{
		fputs("Device '",stdout),ktool_print_text(stdout,name);
		printf("' of class 'backlight':\n  Current brightness: %lld (%lld%%)\n  Max brightness: %lld\n",
			brightness,maximum?brightness*100/maximum:0,maximum);
	}
	return 0;
}
