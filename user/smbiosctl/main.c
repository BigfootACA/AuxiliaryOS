/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<stdio.h>
#include<stdint.h>
#include<string.h>
#include<ipcbus.h>

#define SMBIOS_BUS "/kernel/firmware/smbios"

static void show_table(ipcbus_view value){
	const char*source=ipcbus_view_string(ipcbus_view_get(value,"source"),NULL);
	int64_t size=0;
	size_t length=0;
	const uint8_t*p=ipcbus_view_blob(ipcbus_view_get(value,"table"),&length);
	(void)ipcbus_view_int(ipcbus_view_get(value,"size"),&size);
	printf("source=%s size=%lld\n",source?:"unknown",(long long)size);
	for(size_t at=0;p&&at+6<=length;){
		unsigned type=p[at],n=p[at+1],h=p[at+2]|p[at+3]<<8;
		if(n<4||n>length-at-2)break;
		printf("handle=%04x type=%u length=%u",h,type,n);
		size_t end=at+n;
		while(end+1<length&&(p[end]||p[end+1]))end++;
		for(size_t s=at+n;s<end&&p[s];){
			size_t left=end-s,i=0;
			while(i<left&&p[s+i])i++;
			printf(" [%.*s]",(int)i,(const char*)p+s);
			s+=i+1;
		}
		putchar('\n');
		at=end+2;
	}
}

static void print_usage(FILE*out){
	fputs("usage: smbiosctl load FILE.DTB | show | clear\n",out);
}

static int call(int bus,const char*name,const char*path){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	if(path){
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"path");
		ipcbus_write_string(&writer,path);
		ipcbus_write_map_end(&writer);
	}
	if(writer.error||((r=ipcbus_call_method_writer(bus,SMBIOS_BUS,name,&writer,&result))<0)){
		r=writer.error?:errno;
		ipcbus_writer_fini(&writer);
		errno=r;
		return -1;
	}
	ipcbus_writer_fini(&writer);
	if(result.status<0){
		errno=-result.status;
		ipcbus_result_release(bus,&result);
		return -1;
	}
	if(!strcmp(name,"Show"))show_table(result.value);
	ipcbus_result_release(bus,&result);
	return 0;
}

int smbiosctl_main(int argc,char**argv){
	int bus,r;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--"))break;
		if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")){
			print_usage(stdout);
			return 0;
		}
	}
	if(argc<2||argc>3||(!strcmp(argv[1],"load")?argc!=3:argc!=2)){
		print_usage(stderr);
		return 2;
	}
	if((bus=ipcbus_create())<0){perror("smbiosctl: IPCBUS");return 1;}
	if(!strcmp(argv[1],"load"))r=call(bus,"Load",argv[2]);
	else if(!strcmp(argv[1],"show"))r=call(bus,"Show",NULL);
	else if(!strcmp(argv[1],"clear"))r=call(bus,"Clear",NULL);
	else r=2;
	if(r<0)fprintf(stderr,"smbiosctl: %s\n",strerror(errno));
	ipcbus_destroy(bus);
	return r<0?1:r;
}
