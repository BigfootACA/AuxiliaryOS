/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<getopt.h>

static void bluetoothctl_usage(void){
	puts("Usage: bluetoothctl [COMMAND] [ARGUMENT...]\n"
	     "Query Bluetooth controllers exposed through /sys/class/bluetooth.\n\n"
	     "  list                    list controllers\n"
	     "  show [CONTROLLER]       show controller state (the default)\n"
	     "  power on|off\n"
	     "                          change the radio kill switch\n"
	     "      --sysroot DIR       read sysfs below DIR\n"
	     "  -h, --help              display this help\n"
	     "  -V, --version           display version information");
}

static char*read_trimmed(const char*dir,const char*name){
	char path[KTOOL_PATH_MAX],*text,*start,*end;
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return NULL;
	if(!(text=ktool_sysfs_read(path,NULL)))return NULL;
	start=text,end=start+strlen(start);
	while(isspace((unsigned char)*start))start++;
	while(end>start&&isspace((unsigned char)end[-1]))*--end=0;
	if(start!=text)memmove(text,start,strlen(start)+1);
	return text;
}

static int controller_info(const char*name,bool heading){
	char dir[KTOOL_PATH_MAX],path[KTOOL_PATH_MAX],*address,*label;
	long long powered=0;
	if(snprintf(dir,sizeof(dir),"/sys/class/bluetooth/%s",name)>=(int)sizeof(dir))return -1;
	address=read_trimmed(dir,"address");
	if(!address)return -1;
	label=read_trimmed(dir,"name");
	if(snprintf(path,sizeof(path),"%s/powered",dir)<(int)sizeof(path))
		(void)ktool_sysfs_read_ll(path,&powered);
	printf("%sController %s\n",heading?"":"",address?address:name);
	printf("  Name: %s\n",label?label:name);
	printf("  Powered: %s\n",powered?"yes":"no");
	free(address),free(label);
	return 0;
}

static int rfkill_controller_info(const char*name,bool heading){
	char dir[KTOOL_PATH_MAX];
	char*type,*label;
	long long soft=1;
	if(snprintf(dir,sizeof(dir),"/sys/class/rfkill/%s",name)>=(int)sizeof(dir))return -1;
	if(!(type=read_trimmed(dir,"type")))return -1;
	if(strcmp(type,"bluetooth")){
		free(type);
		return 1;
	}
	free(type);
	label=read_trimmed(dir,"name");
	{
		char path[KTOOL_PATH_MAX];
		if(snprintf(path,sizeof(path),"%s/soft",dir)<(int)sizeof(path))
			(void)ktool_sysfs_read_ll(path,&soft);
	}
	printf("%sController %s\n",heading?"":"",label?label:name);
	printf("  Name: %s\n",label?label:name);
	printf("  Powered: %s\n",soft?"no":"yes");
	free(label);
	return 0;
}

static int rfkill_controllers(bool heading){
	char**names;
	size_t count=0,shown=0;
	if(!(names=ktool_sysfs_list("/sys/class/rfkill","rfkill",&count)))return -1;
	for(size_t i=0;i<count;i++){
		int r=rfkill_controller_info(names[i],heading);
		if(r==0)shown++;
	}
	ktool_sysfs_free_list(names,count);
	return (int)shown;
}

static int rfkill_controller_named(const char*name,bool heading){
	char**names;
	size_t count=0;
	int found=-1;
	if(!(names=ktool_sysfs_list("/sys/class/rfkill","rfkill",&count)))return -1;
	for(size_t i=0;i<count&&found<0;i++){
		char dir[KTOOL_PATH_MAX],*label;
		if(snprintf(dir,sizeof(dir),"/sys/class/rfkill/%s",names[i])>=(int)sizeof(dir))continue;
		label=read_trimmed(dir,"name");
		if(!strcmp(name,names[i])||(label&&!strcmp(name,label))){
			int r=rfkill_controller_info(names[i],heading);
			if(r==0)found=0;
			else if(r<0)found=r;
		}
		free(label);
	}
	ktool_sysfs_free_list(names,count);
	return found;
}

static const char*first_controller(void){
	char**names;
	size_t count=0;
	const char*found=NULL;
	if(!(names=ktool_sysfs_list("/sys/class/bluetooth","hci",&count)))return NULL;
	if(count)found=names[0];
	/* The returned name belongs to the sorted list, so copy it before freeing. */
	if(found){
		static char controller[64];
		strlcpy(controller,found,sizeof(controller));
		found=controller;
	}
	ktool_sysfs_free_list(names,count);
	return found;
}

static int set_bluetooth_radio(bool enable){
	char**names;
	size_t count=0,changed=0;
	if(!(names=ktool_sysfs_list("/sys/class/rfkill","rfkill",&count))){
		if(errno==ENOENT)return errno=ENODEV,-1;
		return -1;
	}
	for(size_t i=0;i<count;i++){
		char dir[KTOOL_PATH_MAX],path[KTOOL_PATH_MAX],*type;
		if(snprintf(dir,sizeof(dir),"/sys/class/rfkill/%s",names[i])>=(int)sizeof(dir))continue;
		if(!(type=read_trimmed(dir,"type")))continue;
		if(strcmp(type,"bluetooth")){
			free(type);
			continue;
		}
		free(type);
		if(snprintf(path,sizeof(path),"%s/soft",dir)>=(int)sizeof(path))continue;
		if(ktool_sysfs_write(path,enable?"0\n":"1\n")==0)changed++;
	}
	ktool_sysfs_free_list(names,count);
	return changed?0:(errno=ENODEV,-1);
}

int bluetoothctl_main(int argc,char**argv){
	static const struct option long_options[]={
		{"sysroot",required_argument,NULL,256},
		{"help",no_argument,NULL,'h'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	const char*command=NULL,*argument=NULL;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"hV",long_options,NULL))!=-1)
		switch(option){
			case 256:ktool_set_sysroot(optarg);break;
			case 'h':bluetoothctl_usage();return 0;
			case 'V':puts("bluetoothctl 1.0 (ktools)");return 0;
			default:bluetoothctl_usage();return 1;
		}
	if(optind<argc)command=argv[optind++];
	if(optind<argc)argument=argv[optind++];
	if(optind!=argc){bluetoothctl_usage();return 1;}
	if(!command)command="show";
	if(!strcmp(command,"list")){
		char**names;
		size_t count=0;
		if(argument){bluetoothctl_usage();return 1;}
		if(!(names=ktool_sysfs_list("/sys/class/bluetooth","hci",&count))){
			if(errno==ENOENT){
				if(rfkill_controllers(false)<0)return 0;
				return 0;
			}
			ktool_perror("/sys/class/bluetooth");return 1;
		}
		if(!count){
			ktool_sysfs_free_list(names,count);
			if(rfkill_controllers(false)<0)return 0;
			return 0;
		}
		for(size_t i=0;i<count;i++)controller_info(names[i],false);
		ktool_sysfs_free_list(names,count);
		return 0;
	}
	if(!strcmp(command,"show")){
		const char*name=argument?:first_controller();
		if(!name){
			if(argument){ktool_error("No default controller available");return 1;}
			{
				int r=rfkill_controllers(true);
				if(r>0)return 0;
			}
			ktool_error("No default controller available");return 1;
		}
		if(controller_info(name,true)<0&&(!argument||rfkill_controller_named(name,true)!=0)){
			ktool_perror(name);return 1;
		}
		return 0;
	}
	if(!strcmp(command,"power")){
		bool enable;
		if(!argument||(strcmp(argument,"on")&&strcmp(argument,"off"))){
			bluetoothctl_usage();return 1;
		}
		enable=!strcmp(argument,"on");
		if(set_bluetooth_radio(enable)<0){ktool_perror("Bluetooth radio");return 1;}
		return 0;
	}
	bluetoothctl_usage();
	return 1;
}
