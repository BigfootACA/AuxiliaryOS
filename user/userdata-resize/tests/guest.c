/* SPDX-License-Identifier: LGPL-3.0-or-later */
int resize_entry(int argc,char **argv);
#define main resize_entry
#include "../main.c"
#undef main
#include <sys/mount.h>

static int cut_before;

int __real_userdata_resize_next(const struct userdata_resize_record *record,
	const struct userdata_resize_observation *observed,enum userdata_resize_action *action);
int __wrap_userdata_resize_next(const struct userdata_resize_record *record,
	const struct userdata_resize_observation *observed,enum userdata_resize_action *action);

int __wrap_userdata_resize_next(const struct userdata_resize_record *record,
	const struct userdata_resize_observation *observed,enum userdata_resize_action *action){
	int error=__real_userdata_resize_next(record,observed,action);
	if(!error&&(int)*action==cut_before){
		printf("userdata-resize-cut %d\n",cut_before);
		fflush(stdout);
		for(;;)pause();
	}
	return error;
}

int main(void){
	char target[16],directory[64],line[32];
	FILE *args=fopen("/resize-args","r");
	if(!args){perror("open resize fixture arguments");return 1;}
	int fields=fgets(line,sizeof(line),args)?sscanf(line,"%15s %d",target,&cut_before):0;
	fclose(args);
	if(fields!=2)return 1;
	if(mkdir("/resize-journal",0700)<0||
		mount("/dev/vdb","/resize-journal","ext4",0,NULL)<0){
		perror("mount resize journal disk");
		return 1;
	}
	snprintf(directory,sizeof(directory),"/resize-journal/%s",target);
	if(mkdir(directory,0700)<0&&errno!=EEXIST){perror("mkdir resize journal");return 1;}
	char *argv[]={"/usr/bin/userdata-resize","/dev/vda","/kernel/block/vda",
		"/kernel/block/vda1",directory,"1",target,NULL};
	if(cut_before>=0)return resize_entry(7,argv);
	execv(argv[0],argv);
	perror("exec userdata-resize");
	return 1;
}
