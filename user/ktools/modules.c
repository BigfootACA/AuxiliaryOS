/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ktools.h"
#include<ipcbus.h>

static int module_call(int bus,const char*method,const char*name,const char*args,ipcbus_result*result){
	ipcbus_writer writer;
	uint64_t buffer[192];
	ipcbus_writer_init(&writer,buffer,sizeof(buffer));
	ipcbus_write_map_begin(&writer);
	if(name){ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,name);}
	if(args){ipcbus_write_key(&writer,"args");ipcbus_write_string(&writer,args);}
	ipcbus_write_map_end(&writer);
	result->timeout_ms=30000;
	if(ipcbus_call_method_writer(bus,"/kernel/modules",method,&writer,result)<0)return errno;
	int r=result->status<0?-result->status:result->status;
	return r;
}

static void module_event(int bus,int subscription,const ipcbus_message*message,void*private){
	(void)subscription;(void)private;
	const char*alias=ipcbus_view_string(message->value,NULL);
	if(!alias)return;
	ipcbus_result result={0};
	int r=module_call(bus,"Probe",alias,NULL,&result);
	if(r&&r!=ENOENT)fprintf(stderr,"modprobe: %s: %s\n",alias,strerror(r));
	ipcbus_result_release(bus,&result);
}

int modules_main(int argc,char**argv){
	bool listing=!strcmp(ktool_name,"lsmod");
	bool remove=!strcmp(ktool_name,"rmmod");
	bool probe=!strcmp(ktool_name,"modprobe");
	bool watch=probe&&argc==2&&!strcmp(argv[1],"--watch");
	for(int i=1;i<argc&&strcmp(argv[i],"--");i++){
		if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")){
			printf("Usage: %s%s\n",ktool_name,listing?"":remove?" NAME":" NAME [PARAM=VALUE ...]");
			if(probe)puts("       modprobe --watch");
			puts("  -h, --help  display this help");
			return 0;
		}
	}
	if((listing&&argc!=1)||(!listing&&!watch&&argc<2)||(remove&&argc!=2)){
		fprintf(stderr,"usage: %s%s\n",ktool_name,listing?"":remove?" NAME":" NAME [PARAM=VALUE ...]");
		return 2;
	}
	int bus=ipcbus_create();
	if(bus<0){perror(ktool_name);return 1;}
	if(watch){
		if(ipcbus_subscribe(bus,"/kernel/modules","Alias",module_event,NULL)<0){perror(ktool_name);ipcbus_destroy(bus);return 1;}
		ipcbus_result result={0};
		int r=module_call(bus,"Autoload",NULL,NULL,&result);
		ipcbus_result_release(bus,&result);
		if(r){fprintf(stderr,"modprobe: %s\n",strerror(r));ipcbus_destroy(bus);return 1;}
		puts("modprobe: ready");
		fflush(stdout);
		while(ipcbus_poll(bus,-1)>=0);
		perror(ktool_name);ipcbus_destroy(bus);return 1;
	}
	char path[256],args[1024]={0};
	const char*name=listing?NULL:argv[1];
	const char*method=listing?"List":remove?"Remove":"Load";
	if(probe){
		if(strchr(name,':'))method="Probe";
		else{
			if(strchr(name,'/')||strlen(name)>63){ipcbus_destroy(bus);return 2;}
			snprintf(path,sizeof(path),"/lib/modules/%s.ko",name);
			name=path;
		}
	}
	for(int i=2;i<argc;i++){
		size_t used=strlen(args),length=strlen(argv[i]);
		if(length+used+2>sizeof(args)){ipcbus_destroy(bus);return 2;}
		if(used)args[used++]=' ';
		memcpy(args+used,argv[i],length+1);
	}
	ipcbus_result result={0};
	int r=module_call(bus,method,name,args,&result);
	if(probe&&r==EEXIST)r=0;
	if(r)fprintf(stderr,"%s: %s\n",ktool_name,strerror(r));
	else if(listing){
		printf("Module\tSize\tUsed by\n");
		for(size_t i=0;i<ipcbus_view_count(result.value);i++){
			ipcbus_view entry=ipcbus_view_at(result.value,i);
			const char*module=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
			int64_t size=0,refs=0;
			ipcbus_view_int(ipcbus_view_get(entry,"size"),&size);
			ipcbus_view_int(ipcbus_view_get(entry,"refs"),&refs);
			printf("%s\t%lld\t%lld\n",module?module:"?",(long long)size,(long long)refs);
		}
	}
	ipcbus_result_release(bus,&result);
	ipcbus_destroy(bus);
	return r?1:0;
}
