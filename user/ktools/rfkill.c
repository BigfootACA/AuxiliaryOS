/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sysfs-common.h"
#include<getopt.h>
#include<limits.h>

typedef struct rfkill_entry{
	const char*device;
	char name[64];
	char type[32];
	unsigned id;
	bool soft,hard;
}rfkill_entry;

enum rfkill_column{
	RFKILL_COLUMN_ID,
	RFKILL_COLUMN_TYPE,
	RFKILL_COLUMN_DEVICE,
	RFKILL_COLUMN_SOFT,
	RFKILL_COLUMN_HARD,
	RFKILL_COLUMN_MAX,
};

static const struct{
	const char*name;
	const char*heading;
}rfkill_columns[RFKILL_COLUMN_MAX]={
	[RFKILL_COLUMN_ID]={"ID","ID"},
	[RFKILL_COLUMN_TYPE]={"TYPE","TYPE"},
	[RFKILL_COLUMN_DEVICE]={"DEVICE","DEVICE"},
	[RFKILL_COLUMN_SOFT]={"SOFT","SOFT"},
	[RFKILL_COLUMN_HARD]={"HARD","HARD"},
};

static void rfkill_usage(void){
	puts("Usage: rfkill [COMMAND] [OPTION]... [ID|TYPE]\n"
	     "Query or change radio kill switches.\n\n"
	     "  list, show              list switches (the default)\n"
	     "  block ID|TYPE           soft-block matching switches\n"
	     "  unblock ID|TYPE         clear soft blocks\n"
	     "  toggle ID|TYPE          reverse soft blocks\n"
	     "  -n, --noheadings        omit the header\n"
	     "  -o, --output LIST       select ID,TYPE,DEVICE,SOFT,HARD columns\n"
	     "      --sysroot DIR       read sysfs below DIR\n"
	     "  -h, --help              display this help");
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

static int read_state(const char*dir,const char*name,bool*blocked){
	char path[KTOOL_PATH_MAX],*text,*start,*end;
	if(snprintf(path,sizeof(path),"%s/%s",dir,name)>=(int)sizeof(path))return -1;
	if(!(text=ktool_sysfs_read(path,NULL)))return -1;
	start=text,end=start+strlen(start);
	while(isspace((unsigned char)*start))start++;
	while(end>start&&isspace((unsigned char)end[-1]))*--end=0;
	if(!strcmp(start,"1")||!strcmp(start,"blocked"))*blocked=true;
	else if(!strcmp(start,"0")||!strcmp(start,"unblocked"))*blocked=false;
	else{
		free(text);
		return errno=EINVAL,-1;
	}
	free(text);
	return 0;
}

static int read_entry(const char*name,unsigned fallback,rfkill_entry*entry){
	char dir[KTOOL_PATH_MAX],*value;
	long long index;
	if(snprintf(dir,sizeof(dir),"/sys/class/rfkill/%s",name)>=(int)sizeof(dir))return -1;
	memset(entry,0,sizeof(*entry));
	entry->device=name;
	entry->id=fallback;
	{
		char path[KTOOL_PATH_MAX];
		if(snprintf(path,sizeof(path),"%s/index",dir)<(int)sizeof(path)&&
			ktool_sysfs_read_ll(path,&index)==0&&index>=0&&index<=UINT_MAX)
			entry->id=(unsigned)index;
	}
	if(!(value=read_trimmed(dir,"name")))return -1;
	strlcpy(entry->name,value,sizeof(entry->name));
	free(value);
	if(!(value=read_trimmed(dir,"type")))return -1;
	strlcpy(entry->type,value,sizeof(entry->type));
	free(value);
	if(read_state(dir,"soft",&entry->soft)<0||read_state(dir,"hard",&entry->hard)<0)return -1;
	return 0;
}

static bool matches(const rfkill_entry*entry,unsigned id,const char*match){
	if(!match)return true;
	if(strcmp(match,entry->type)==0||strcmp(match,entry->name)==0||strcmp(match,entry->device)==0)return true;
	char*end;
	errno=0;
	unsigned long value=strtoul(match,&end,10);
	return !errno&&!*end&&end!=match&&value<=UINT_MAX&&value==id;
}

static int set_soft(const char*dir,bool blocked){
	char path[KTOOL_PATH_MAX];
	if(snprintf(path,sizeof(path),"%s/soft",dir)>=(int)sizeof(path))return -1;
	return ktool_sysfs_write(path,blocked?"1\n":"0\n");
}

static int parse_columns(const char*text,bool columns[RFKILL_COLUMN_MAX]){
	char copy[128],*save=NULL,*item;
	if(!text||!*text||strlen(text)>=sizeof(copy))return -1;
	strlcpy(copy,text,sizeof(copy));
	for(item=strtok_r(copy,",",&save);item;item=strtok_r(NULL,",",&save)){
		size_t i;
		for(i=0;i<RFKILL_COLUMN_MAX;i++)
			if(!strcasecmp(item,rfkill_columns[i].name))break;
		if(i==RFKILL_COLUMN_MAX)return -1;
		columns[i]=true;
	}
	return 0;
}

static void print_heading(const bool columns[RFKILL_COLUMN_MAX]){
	bool first=true;
	for(size_t i=0;i<RFKILL_COLUMN_MAX;i++){
		if(!columns[i])continue;
		printf("%s%-8s",first?"":" ",rfkill_columns[i].heading);
		first=false;
	}
	putchar('\n');
}

static void print_entry(const rfkill_entry*entry,size_t id,const bool columns[RFKILL_COLUMN_MAX]){
	bool first=true;
	for(size_t i=0;i<RFKILL_COLUMN_MAX;i++){
		if(!columns[i])continue;
		if(!first)putchar(' ');
		switch((enum rfkill_column)i){
			case RFKILL_COLUMN_ID:printf("%-8zu",id);break;
			case RFKILL_COLUMN_TYPE:printf("%-8s",entry->type);break;
			case RFKILL_COLUMN_DEVICE:printf("%-8s",entry->name);break;
			case RFKILL_COLUMN_SOFT:printf("%-8s",entry->soft?"blocked":"unblocked");break;
			case RFKILL_COLUMN_HARD:printf("%-8s",entry->hard?"blocked":"unblocked");break;
			default:break;
		}
		first=false;
	}
	putchar('\n');
}

int rfkill_main(int argc,char**argv){
	static const struct option long_options[]={
		{"noheadings",no_argument,NULL,'n'},
		{"output",required_argument,NULL,'o'},
		{"sysroot",required_argument,NULL,256},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*command=NULL,*match=NULL;
	bool headings=true;
	bool columns[RFKILL_COLUMN_MAX]={[RFKILL_COLUMN_ID]=true,[RFKILL_COLUMN_TYPE]=true,
		[RFKILL_COLUMN_DEVICE]=true,[RFKILL_COLUMN_SOFT]=true,[RFKILL_COLUMN_HARD]=true};
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"no:h",long_options,NULL))!=-1)
		switch(option){
			case 'n':headings=false;break;
			case 'o':
				memset(columns,0,sizeof(columns));
				if(parse_columns(optarg,columns)<0){
					ktool_error("unknown output column '%s'",optarg);return 1;
				}
			break;
			case 256:ktool_set_sysroot(optarg);break;
			case 'h':rfkill_usage();return 0;
			default:rfkill_usage();return 1;
		}
	if(optind<argc)command=argv[optind++];
	if(optind<argc)match=argv[optind++];
	if(optind!=argc||(command&&strcmp(command,"list")&&strcmp(command,"show")&&
		strcmp(command,"block")&&strcmp(command,"unblock")&&strcmp(command,"toggle"))){
		rfkill_usage();return 1;
	}
	if(!command)command="list";
	if(strcmp(command,"list")&&strcmp(command,"show")&&!match){
		ktool_error("%s needs an ID or TYPE",command);return 1;
	}
	char**names;
	size_t count=0,id=0,changed=0;
	int status=0;
	if(!(names=ktool_sysfs_list("/sys/class/rfkill","rfkill",&count))){
		if(errno==ENOENT)return 0;
		ktool_perror("/sys/class/rfkill");return 1;
	}
	if(headings&&(!strcmp(command,"list")||!strcmp(command,"show")))print_heading(columns);
	for(size_t i=0;i<count;i++,id++){
		rfkill_entry entry;
		if(id>UINT_MAX||read_entry(names[i],(unsigned)id,&entry)<0){
			ktool_perror(names[i]);
			status=1;
			continue;
		}
		if(!matches(&entry,entry.id,match))continue;
		if(!strcmp(command,"list")||!strcmp(command,"show")){
			print_entry(&entry,entry.id,columns);
			continue;
		}
		bool block=!strcmp(command,"block")||(!strcmp(command,"toggle")&&!entry.soft);
		char dir[KTOOL_PATH_MAX];
		if(snprintf(dir,sizeof(dir),"/sys/class/rfkill/%s",names[i])>=(int)sizeof(dir))continue;
		if(set_soft(dir,block)<0){
			ktool_perror(entry.name);
			status=1;
		}else changed++;
	}
	ktool_sysfs_free_list(names,count);
	if(strcmp(command,"list")&&strcmp(command,"show")&&!changed){
		if(!status)ktool_error("no matching radio switch");
		return 1;
	}
	return status;
}
