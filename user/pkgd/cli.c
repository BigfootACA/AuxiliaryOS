/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<errno.h>
#include<fcntl.h>
#include<stdc/ipcbus.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/window.h>
#include<unistd.h>

static int call_mutation(const char*method,const char*key,const char*value){
	int bus=ipcbus_create(),result=1;ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	if(bus<0){perror("pkg");return 1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,key);ipcbus_write_string(&writer,value);ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,method,&writer,&reply)>=0&&reply.status>=0)result=0;
	else fprintf(stderr,"pkg: %s %s: %s\n",method,value,
		reply.status<0?strerror((int)-reply.status):strerror(errno));
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);ipcbus_destroy(bus);
	return result;
}

static int install(const char*path,bool override){
	struct stat st;int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC),bus=-1,result=1;
	ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	if(fd<0||fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<22||
	   (uint64_t)st.st_size>PKGD_ARCHIVE_MAX){perror("pkg install");if(fd>=0)close(fd);return 1;}
	if((bus=ipcbus_create())<0){perror("pkg install");close(fd);return 1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);
	ipcbus_write_key(&writer,"override");ipcbus_write_bool(&writer,override);ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"Install",&writer,&reply)>=0&&reply.status>=0)result=0;
	else fprintf(stderr,"pkg: install %s: %s\n",path,
		reply.status<0?strerror((int)-reply.status):strerror(errno));
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);ipcbus_destroy(bus);close(fd);
	return result;
}

static int call_list(void){
	int bus=ipcbus_create(),result=1;ipcbus_result reply={0};
	if(bus<0){perror("pkg");return 1;}
	setbuf(stdout,NULL);setbuf(stderr,NULL);
	if(ipcbus_call_method(bus,PKGD_PATH,"List",NULL,&reply)<0||reply.status<0){
		fprintf(stderr,"pkg: list failed: %s\n",reply.status<0?strerror((int)-reply.status):strerror(errno));
		goto done;
	}
	puts("id\tversion\tcode\tsha256");
	size_t count=ipcbus_view_count(reply.value);
	for(size_t i=0;i<count;i++){
		ipcbus_view item=ipcbus_view_at(reply.value,i);
		size_t id_length,version_length,hash_length;int64_t code;
		const char*id=ipcbus_view_string(ipcbus_view_get(item,"id"),&id_length);
		const char*version=ipcbus_view_string(ipcbus_view_get(item,"version"),&version_length);
		const char*hash=ipcbus_view_string(ipcbus_view_get(item,"sha256"),&hash_length);
		if(!id||!version||!hash||!ipcbus_view_int(ipcbus_view_get(item,"code"),&code))continue;
		printf("%.*s\t%.*s\t%lld\t%.*s\n",(int)id_length,id,(int)version_length,version,
			(long long)code,(int)hash_length,hash);
	}
	result=0;
done:
	ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);return result;
}

/* Without --display the application opens on the display of the caller. */
static int launch(char**args){
	int bus,result=1;ipcbus_writer writer;ipcbus_result reply={0};
	int64_t display=-1;bool once=false;const char*id,*activity;
	for(;*args&&!strncmp(*args,"--",2);args++){
		char*end;
		if(!strcmp(*args,"--once")){once=true;continue;}
		if(strcmp(*args,"--display")||!*++args||**args<'0'||**args>'9')return -1;
		errno=0;display=strtoll(*args,&end,10);
		if(errno||*end||display>WINDOW_OUTPUT_INDEX_MAX)return -1;
	}
	if(!(id=*args++))return -1;
	if((activity=*args))args++;
	if((bus=ipcbus_create())<0){perror("pkg launch");return 1;}
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	if(display>=0){ipcbus_write_key(&writer,"display");ipcbus_write_int(&writer,display);}
	if(once){ipcbus_write_key(&writer,"once");ipcbus_write_bool(&writer,true);}
	ipcbus_write_key(&writer,"id");ipcbus_write_string(&writer,id);
	ipcbus_write_key(&writer,"activity");ipcbus_write_string(&writer,activity?activity:"");
	if(*args){
		ipcbus_write_key(&writer,"args");ipcbus_write_array_begin(&writer);
		for(;*args;args++)ipcbus_write_string(&writer,*args);
		ipcbus_write_array_end(&writer);
	}
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"Launch",&writer,&reply)>=0&&reply.status>=0)result=0;
	else fprintf(stderr,"pkg: launch %s: %s\n",id,
		reply.status<0?strerror((int)-reply.status):strerror(errno));
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);ipcbus_destroy(bus);
	return result;
}

static int resolve_intent(const char *action, const char *mime,
			  const char *scheme)
{
	int bus = ipcbus_create(), result = 1;
	ipcbus_writer writer;
	ipcbus_result reply = {0};

	if (bus < 0) {
		perror("pkg resolve");
		return 1;
	}
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "action");
	ipcbus_write_string(&writer, action);
	if (mime && mime[0]) {
		ipcbus_write_key(&writer, "mime");
		ipcbus_write_string(&writer, mime);
	}
	if (scheme && scheme[0]) {
		ipcbus_write_key(&writer, "scheme");
		ipcbus_write_string(&writer, scheme);
	}
	ipcbus_write_map_end(&writer);
	if (ipcbus_call_method_writer(bus, PKGD_PATH, "ResolveIntent",
				      &writer, &reply) >= 0 &&
	    reply.status >= 0) {
		size_t n = ipcbus_view_count(reply.value);

		puts("id\tactivity\truntime");
		for (size_t i = 0; i < n; i++) {
			ipcbus_view it = ipcbus_view_at(reply.value, i);
			const char *id = ipcbus_view_string(
				ipcbus_view_get(it, "id"), NULL);
			const char *act = ipcbus_view_string(
				ipcbus_view_get(it, "activity"), NULL);
			const char *rt = ipcbus_view_string(
				ipcbus_view_get(it, "runtime"), NULL);

			if (id && act)
				printf("%s\t%s\t%s\n", id, act, rt ? rt : "");
		}
		result = 0;
	} else {
		fprintf(stderr, "pkg: resolve %s: %s\n", action,
			reply.status < 0 ? strerror((int)-reply.status) :
			strerror(errno));
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_writer_fini(&writer);
	ipcbus_destroy(bus);
	return result;
}

static int start_service(const char *id, const char *service)
{
	int bus = ipcbus_create(), result = 1;
	ipcbus_writer writer;
	ipcbus_result reply = {0};

	if (bus < 0) {
		perror("pkg start-service");
		return 1;
	}
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "id");
	ipcbus_write_string(&writer, id);
	ipcbus_write_key(&writer, "service");
	ipcbus_write_string(&writer, service);
	ipcbus_write_map_end(&writer);
	if (ipcbus_call_method_writer(bus, PKGD_PATH, "StartService",
				      &writer, &reply) >= 0 &&
	    reply.status >= 0) {
		result = 0;
	} else {
		fprintf(stderr, "pkg: start-service %s/%s: %s\n", id, service,
			reply.status < 0 ? strerror((int)-reply.status) :
			strerror(errno));
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_writer_fini(&writer);
	ipcbus_destroy(bus);
	return result;
}

static int send_broadcast(const char *action)
{
	int bus = ipcbus_create(), result = 1;
	ipcbus_writer writer;
	ipcbus_result reply = {0};

	if (bus < 0) {
		perror("pkg broadcast");
		return 1;
	}
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "action");
	ipcbus_write_string(&writer, action);
	ipcbus_write_map_end(&writer);
	if (ipcbus_call_method_writer(bus, PKGD_PATH, "Broadcast",
				      &writer, &reply) >= 0 &&
	    reply.status >= 0) {
		int64_t dispatched = 0;

		(void)ipcbus_view_int(ipcbus_view_get(reply.value,
						      "dispatched"),
				      &dispatched);
		printf("dispatched=%lld\n", (long long)dispatched);
		result = 0;
	} else {
		fprintf(stderr, "pkg: broadcast %s: %s\n", action,
			reply.status < 0 ? strerror((int)-reply.status) :
			strerror(errno));
	}
	ipcbus_result_release(bus, &reply);
	ipcbus_writer_fini(&writer);
	ipcbus_destroy(bus);
	return result;
}

int pkg_main(int argc,char**argv){
	if(argc==3&&!strcmp(argv[1],"install"))return install(argv[2],false);
	if(argc==4&&!strcmp(argv[1],"install")&&!strcmp(argv[2],"--override"))return install(argv[3],true);
	if(argc==2&&!strcmp(argv[1],"list"))return call_list();
	if(argc==3&&!strcmp(argv[1],"remove"))return call_mutation("Remove","id",argv[2]);
	if(argc>=3&&!strcmp(argv[1],"launch")){
		int result=launch(argv+2);
		if(result>=0)return result;
	}
	if (argc >= 3 && !strcmp(argv[1], "resolve"))
		return resolve_intent(argv[2], argc > 3 ? argv[3] : NULL,
				      argc > 4 ? argv[4] : NULL);
	if (argc == 4 && !strcmp(argv[1], "start-service"))
		return start_service(argv[2], argv[3]);
	if (argc == 3 && !strcmp(argv[1], "broadcast"))
		return send_broadcast(argv[2]);
	fprintf(stderr, "Usage: pkg install [--override] PATH|list|remove ID|"
		"launch [--display INDEX] [--once] ID [ACTIVITY [ARG...]]|resolve ACTION [MIME] [SCHEME]|"
		"start-service ID SERVICE|broadcast ACTION\n");
	return 2;
}
