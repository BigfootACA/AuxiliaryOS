/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<ipcbus.h>
#include"ktools.h"

#define STORAGE_PATH "/system/usb/storage"

static int query(int bus,const char*path,const char*name,ipcbus_result*res){
	if(ipcbus_call_method(bus,path,name,NULL,res)<0)return -1;
	if(res->status>=0)return 0;
	int e=-res->status;
	ipcbus_result_release(bus,res);
	errno=e;
	return -1;
}

static int list_luns(int bus){
	ipcbus_result result={0};
	if(query(bus,"/system/usb","Functions",&result)<0)return -1;
	size_t length;
	const char*value=ipcbus_view_string(result.value,&length);
	if(value)printf("Composition: %.*s\n",(int)length,value);
	ipcbus_result_release(bus,&result);
	if(query(bus,STORAGE_PATH,"Luns",&result)<0)return -1;
	for(size_t i=0;i<ipcbus_view_count(result.value);i++){
		ipcbus_view lun=ipcbus_view_at(result.value,i);
		int64_t id=0,bytes=0;
		bool ro=false,ejected=false;
		ipcbus_view_int(ipcbus_view_get(lun,"lun"),&id);
		ipcbus_view_int(ipcbus_view_get(lun,"bytes"),&bytes);
		ipcbus_view_bool(ipcbus_view_get(lun,"read_only"),&ro);
		ipcbus_view_bool(ipcbus_view_get(lun,"ejected"),&ejected);
		value=ipcbus_view_string(ipcbus_view_get(lun,"path"),&length);
		printf("%lld %.*s %lld bytes %s%s\n",(long long)id,(int)(value?length:0),value?:"",
			(long long)bytes,ro?"ro":"rw",ejected?" ejected":"");
	}
	ipcbus_result_release(bus,&result);
	if(query(bus,STORAGE_PATH,"Switch",&result)<0)return -1;
	int64_t generation=0,deadline=0,error=0;
	bool pending=false,testing=false;
	ipcbus_view_int(ipcbus_view_get(result.value,"generation"),&generation);
	ipcbus_view_int(ipcbus_view_get(result.value,"deadline_ms"),&deadline);
	ipcbus_view_int(ipcbus_view_get(result.value,"error"),&error);
	ipcbus_view_bool(ipcbus_view_get(result.value,"pending"),&pending);
	ipcbus_view_bool(ipcbus_view_get(result.value,"testing"),&testing);
	printf("Switch: %lld %s testing=%u deadline_ms=%lld error=%lld\n",
		(long long)generation,pending?"pending":"ready",testing?1U:0U,
		(long long)deadline,(long long)error);
	ipcbus_result_release(bus,&result);
	return 0;
}

static void print_usage(FILE*out){
	fputs("usbctl storage list\n"
	      "usbctl storage add LUN /path [ro|rw] [fixed]\n"
	      "usbctl storage remove LUN\nusbctl storage eject LUN\n"
	      "usbctl storage composition FUNCTIONS\n"
	      "usbctl storage test SECONDS FUNCTIONS\n"
	      "usbctl storage confirm GENERATION\n"
	      "FUNCTIONS: comma-separated names, e.g. ums,adb,cdc-ncm or uas,adb; default\n"
	      "Use a timed test for none.\n",out);
}

int usbctl_main(int argc,char**argv){
	ipcbus_writer w;
	ipcbus_result result={0};
	const char*method=NULL;
	char*end;
	long id;
	int bus,r=-1,error,exit_status=1,fd=-1;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--"))break;
		if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")){
			print_usage(stdout);
			return 0;
		}
	}
	if(argc>=2&&!strcmp(argv[1],"storage"))argv++,argc--;
	else goto usage;
	if(argc<2)goto usage;
	if(argc==2&&(!strcmp(argv[1],"-h")||!strcmp(argv[1],"--help"))){exit_status=0;goto usage;}
	if(!strcmp(argv[1],"list")&&argc==2){
		if((bus=ipcbus_create())<0)goto error;
		r=list_luns(bus);
		error=errno;
		ipcbus_destroy(bus);
		errno=error;
		if(r<0)goto error;
		return 0;
	}
	if(!strcmp(argv[1],"composition")&&argc==3){
		if((bus=ipcbus_create())<0)goto error;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_string(&w,argv[2]);
		r=ipcbus_call_method_writer(bus,"/system/usb","SetComposition",&w,&result);
		goto finish;
	}
	if((!strcmp(argv[1],"test")&&argc==4)||(!strcmp(argv[1],"confirm")&&argc==3)){
		bool test=!strcmp(argv[1],"test");
		errno=0;id=strtol(argv[2],&end,10);
		if(errno||!*argv[2]||*end||id<1||(test&&id>3600))goto usage;
		if((bus=ipcbus_create())<0)goto error;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,test?"seconds":"generation");ipcbus_write_int(&w,id);
		if(test){ipcbus_write_key(&w,"composition");ipcbus_write_string(&w,argv[3]);}
		ipcbus_write_map_end(&w);
		r=ipcbus_call_method_writer(bus,STORAGE_PATH,test?"TestComposition":"ConfirmComposition",&w,&result);
		if(r>=0&&!result.status&&test){
			int64_t generation;
			if(ipcbus_view_int(result.value,&generation))
				printf("Test %lld queued for %ld seconds; reconnect, then usbctl storage confirm %lld\n",
					(long long)generation,id,(long long)generation);
		}
		goto finish;
	}
	if(!strcmp(argv[1],"add")&&argc>=4&&argc<=6)method="AddLun";
	else if(!strcmp(argv[1],"remove")&&argc==3)method="RemoveLun";
	else if(!strcmp(argv[1],"eject")&&argc==3)method="Eject";
	if(!method)goto usage;
	errno=0;id=strtol(argv[2],&end,10);
	if(errno||!*argv[2]||*end||id<0||id>=16)goto usage;
	bool ro=true,removable=true;
	for(int i=4;i<argc;i++){
		if(!strcmp(argv[i],"rw"))ro=false;
		else if(!strcmp(argv[i],"ro"))ro=true;
		else if(!strcmp(argv[i],"fixed"))removable=false;
		else goto usage;
	}
	if(!strcmp(method,"AddLun")&&(fd=open(argv[3],
	   (ro?O_RDONLY:O_RDWR)|O_CLOEXEC|O_NONBLOCK|O_NOCTTY))<0)goto error;
	if((bus=ipcbus_create())<0)goto error;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"lun");ipcbus_write_int(&w,id);
	if(!strcmp(method,"AddLun")){
		ipcbus_write_key(&w,"file");ipcbus_write_fd(&w,fd);
		ipcbus_write_key(&w,"read_only");ipcbus_write_bool(&w,ro);
		ipcbus_write_key(&w,"removable");ipcbus_write_bool(&w,removable);
	}
	ipcbus_write_map_end(&w);
	r=ipcbus_call_method_writer(bus,STORAGE_PATH,method,&w,&result);
finish:
	ipcbus_writer_fini(&w);
	if(r>=0&&result.status<0){errno=-result.status;r=-1;}
	error=errno;
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	if(fd>=0)close(fd);
	errno=error;
	if(r>=0)return 0;
error:
	perror("usbctl storage");
	return 1;
usage:
	print_usage(stderr);
	return exit_status;
}
