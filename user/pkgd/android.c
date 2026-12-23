/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Android shell compatibility for the package service. This covers the
 * package operations with an ipcbus equivalent; broadcast and instrument
 * have none.
 */
#include"pkgd.h"
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static int pm_error(const char*what,int status,int error){
	if(status<0)fprintf(stderr,"Error: %s: %s\n",what,strerror(-status));
	else fprintf(stderr,"Error: %s: %s\n",what,strerror(error));
	return 1;
}

static int list_packages(bool show_path,bool third_party,bool system_only){
	int bus=ipcbus_create(),result=0,status=0;ipcbus_result reply={0};
	if(bus<0)return pm_error("package service",0,errno);
	if(ipcbus_call_method(bus,PKGD_PATH,"List",NULL,&reply)<0||reply.status<0){
		status=reply.status<0?(int)-reply.status:errno;
		ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);
		return pm_error("list packages",reply.status,status);
	}
	for(size_t i=0;i<ipcbus_view_count(reply.value);i++){
		ipcbus_view item=ipcbus_view_at(reply.value,i),value;
		const char*id,*path,*type;
		bool system;
		value=ipcbus_view_get(item,"id");id=ipcbus_view_string(value,NULL);
		value=ipcbus_view_get(item,"path");path=ipcbus_view_string(value,NULL);
		value=ipcbus_view_get(item,"type");type=ipcbus_view_string(value,NULL);
		if(!id||!path)continue;
		system=type&&!strcmp(type,"system");
		if((third_party&&system)||(system_only&&!system))continue;
		if(show_path)printf("package:%s=%s\n",path,id);
		else printf("package:%s\n",id);
	}
	ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);
	return result;
}

static int package_path(const char*id){
	int bus=ipcbus_create(),result=1;ipcbus_result reply={0};
	if(bus<0)return pm_error("package service",0,errno);
	if(ipcbus_call_method(bus,PKGD_PATH,"List",NULL,&reply)<0||reply.status<0){
		int status=reply.status<0?(int)-reply.status:errno;
		ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);
		return pm_error("path",reply.status,status);
	}
	for(size_t i=0;i<ipcbus_view_count(reply.value);i++){
		ipcbus_view item=ipcbus_view_at(reply.value,i);
		const char*found=ipcbus_view_string(ipcbus_view_get(item,"id"),NULL);
		const char*path=ipcbus_view_string(ipcbus_view_get(item,"path"),NULL);
		if(found&&path&&!strcmp(found,id)){printf("package:%s\n",path);result=0;break;}
	}
	ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);
	if(result)fprintf(stderr,"Error: package %s not found\n",id);
	return result;
}

static int mutation(const char*method,const char*id,bool force){
	int bus=ipcbus_create(),result=1;ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};bool kept=false;
	if(bus<0)return pm_error("package service",0,errno);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_key(&writer,"id");
	ipcbus_write_string(&writer,id);
	if(force){ipcbus_write_key(&writer,"force");ipcbus_write_bool(&writer,true);}
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,method,&writer,&reply)<0||reply.status<0){
		int status=reply.status<0?(int)-reply.status:errno;
		fprintf(stderr,"Failure [%s]\n",strerror(status));
		goto done;
	}
	if(ipcbus_view_bool(ipcbus_view_get(reply.value,"settingsKept"),&kept)&&kept)
		fprintf(stderr,"Warning: the settings of %s are read-only and were kept\n",id);
	puts("Success");result=0;
done:
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);
	ipcbus_destroy(bus);return result;
}

static int install_package(const char*path){
	int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC),bus=-1,result=1;
	ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	if(fd<0){fprintf(stderr,"Failure [%s]\n",strerror(errno));return 1;}
	if((bus=ipcbus_create())<0)goto done;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"Install",&writer,&reply)<0||reply.status<0){
		int status=reply.status<0?(int)-reply.status:errno;
		fprintf(stderr,"Failure [%s]\n",strerror(status));
	}else{puts("Success");result=0;}
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);
done:
	if(bus>=0)ipcbus_destroy(bus);
	close(fd);return result;
}

int pm_main(int argc,char**argv){
	if(argc<2)goto usage;
	if(!strcmp(argv[1],"list")){
		bool show_path=false,third_party=false,system_only=false;
		if(argc<3||strcmp(argv[2],"packages"))goto usage;
		for(int i=3;i<argc;i++){
			if(!strcmp(argv[i],"-f"))show_path=true;
			else if(!strcmp(argv[i],"-3"))third_party=true;
			else if(!strcmp(argv[i],"-s"))system_only=true;
			else goto usage;
		}
		if(third_party&&system_only)goto usage;
		return list_packages(show_path,third_party,system_only);
	}
	if(!strcmp(argv[1],"path")&&argc==3)return package_path(argv[2]);
	if(!strcmp(argv[1],"install")&&(argc==3||(argc==4&&!strcmp(argv[2],"-r"))))
		return install_package(argv[argc-1]);
	if(!strcmp(argv[1],"uninstall")&&argc==3)return mutation("Remove",argv[2],false);
	if(!strcmp(argv[1],"clear")&&argc==3)return mutation("Clear",argv[2],false);
usage:
	fprintf(stderr,"Error: unsupported pm command\n");
	fprintf(stderr,"usage: pm list packages [-f|-3|-s] | path PKG | install [-r] FILE | uninstall PKG | clear PKG\n");
	return 1;
}

static int launch_activity(const char*component,const char*action,const char*data){
	char package[PKGD_ACTIVITY_ID_MAX],activity[PKGD_ACTIVITY_ID_MAX];
	const char*slash=strchr(component,'/');
	int bus,result=1;ipcbus_writer writer;ipcbus_result reply={0};
	if(!slash||slash==component||!slash[1]||(size_t)(slash-component)>=sizeof(package)||
	   strlen(slash+1)>=sizeof(activity))return pm_error("start -n",0,EINVAL);
	memcpy(package,component,(size_t)(slash-component));package[slash-component]=0;
	strcpy(activity,slash+1);
	if((bus=ipcbus_create())<0)return pm_error("package service",0,errno);
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,package);
	ipcbus_write_key(&writer,"activity");ipcbus_write_string(&writer,activity);
	if(action){ipcbus_write_key(&writer,"action");ipcbus_write_string(&writer,action);}
	if(data){ipcbus_write_key(&writer,"data");ipcbus_write_string(&writer,data);}
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"Launch",&writer,&reply)<0||reply.status<0){
		int status=reply.status<0?(int)-reply.status:errno;
		fprintf(stderr,"Error: Activity not started: %s\n",strerror(status));
	}else{
		printf("Starting: Intent { cmp=%s }\n",component);
		result=0;
	}
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);ipcbus_destroy(bus);
	return result;
}

int am_main(int argc,char**argv){
	const char*component=NULL,*action=NULL,*data=NULL;
	if(argc<2)goto usage;
	if(!strcmp(argv[1],"start")){
		for(int i=2;i<argc;i++){
			if(!strcmp(argv[i],"-n")&&i+1<argc)component=argv[++i];
			else if(!strcmp(argv[i],"-a")&&i+1<argc)action=argv[++i];
			else if(!strcmp(argv[i],"-d")&&i+1<argc)data=argv[++i];
			else goto usage;
		}
		if(!component)goto usage;
		return launch_activity(component,action,data);
	}
	if((!strcmp(argv[1],"force-stop")||!strcmp(argv[1],"kill"))&&argc==3)
		return mutation("Stop",argv[2],!strcmp(argv[1],"force-stop"));
	if(!strcmp(argv[1],"broadcast")){
		fprintf(stderr,"Error: broadcast is not supported\n");return 1;
	}
	if(!strcmp(argv[1],"instrument")){
		fprintf(stderr,"Error: instrument is not supported\n");return 1;
	}
usage:
	fprintf(stderr,"usage: am start -n PACKAGE/ACTIVITY [-a ACTION -d URI] | force-stop PKG | kill PKG\n");
	return 1;
}
