/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include"../confd.h"
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

#define NS_DIR "/tmp/confd-namespaces"
#define STORAGE_DIR "/tmp/confd-storage"
#define LEGACY_DIR "/tmp/confd-legacy"
#define MALFORMED_DIR "/tmp/confd-malformed"
#define USER_UID 2001U
#define USER_GID 2001U
#define SHARED_UID 4001U

static unsigned watched,unwatched;
static int64_t restart_usage;

static bool ns_int(int bus,const char*ns,const char*path,int64_t wanted){
	ipcbus_value*v=NULL;
	int64_t number;
	bool ok=conf_get(bus,ns,path,&v)==0&&ipcbus_value_as_int(v,&number)&&number==wanted;
	ipcbus_value_free(v);
	return ok;
}

static bool info_int(const ipcbus_value*info,const char*key,int64_t wanted){
	int64_t number;
	return ipcbus_value_as_int(ipcbus_value_get(info,key),&number)&&number==wanted;
}

static int64_t ns_usage(int bus,const char*ns){
	ipcbus_value*info=NULL;
	int64_t number,usage=-1;
	if(conf_namespace_info(bus,ns,&info)==0&&
		ipcbus_value_as_int(ipcbus_value_get(info,"usage"),&number))usage=number;
	ipcbus_value_free(info);
	return usage;
}

static int ns_mode(int bus,const char*ns,const char*path,mode_t mode){
	ipcbus_value*args=ipcbus_value_map();
	int r=-1,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r)r=ipcbus_value_set(args,"value",ipcbus_value_int(mode));
	if(!r)r=conf_request(bus,"SetMode",args,ns,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;
	return r? -1:0;
}

static int ns_attribute(int bus,const char*ns,const char*path,const char*name,
	int64_t value,bool set){
	char method[32];
	ipcbus_value*args=ipcbus_value_map(),*result=NULL;
	int64_t number=value;
	int r=-1,saved;
	if(!args)return -1;
	if(snprintf(method,sizeof(method),"%s%s",set?"Set":"Get",name)>=
		(int)sizeof(method))goto done;
	if(!set&&value){r=-EINVAL;goto done;}
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r&&set)r=ipcbus_value_set(args,"value",ipcbus_value_int(value));
	if(!r)r=conf_request(bus,method,args,ns,set?NULL:&result);
	if(!r&&!set&&!ipcbus_value_as_int(result,&number))r=-EINVAL;
done:
	saved=errno;ipcbus_value_free(args);ipcbus_value_free(result);errno=saved;
	return r?-1:set?0:(int)number;
}

static int ns_rename(int bus,const char*ns,const char*path,const char*to){
	ipcbus_value*args=ipcbus_value_map();
	int r=-1,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r)r=ipcbus_value_set(args,"to",ipcbus_value_string(to));
	if(!r)r=conf_request(bus,"Rename",args,ns,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

static int ns_default(int bus,const char*ns,const char*path,ipcbus_value*value){
	ipcbus_value*args=ipcbus_value_map();
	int r=-1,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r)r=ipcbus_value_set(args,"value",value);
	else ipcbus_value_free(value);
	if(!r)r=conf_request(bus,"SetDefault",args,ns,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

static int ns_include(int bus,const char*ns,const char*path){
	ipcbus_value*args=ipcbus_value_map();
	int r=-1,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r)r=conf_request(bus,"Include",args,ns,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

static int ns_mime(int bus,const char*ns,const char*media,const char*app){
	ipcbus_value*args=ipcbus_value_map();
	int r=-1,saved;
	if(!args)return -1;
	r=ipcbus_value_set(args,"mediaType",ipcbus_value_string(media));
	if(!r&&app)r=ipcbus_value_set(args,"appId",ipcbus_value_string(app));
	if(!r)r=conf_request(bus,app?"SetMimeDefault":"DeleteMimeDefault",args,ns,NULL);
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

static bool ns_mime_is(int bus,const char*ns,const char*media,const char*wanted){
	ipcbus_value*args=ipcbus_value_map(),*value=NULL;
	const char*actual=NULL;
	bool ok=false;
	int r;
	if(!args)return false;
	r=ipcbus_value_set(args,"mediaType",ipcbus_value_string(media));
	if(!r)r=conf_request(bus,"GetMimeDefault",args,ns,&value);
	if(!r)actual=ipcbus_value_as_string(value,NULL);
	if(!r&&actual)ok=!strcmp(actual,wanted);
	ipcbus_value_free(args);ipcbus_value_free(value);
	return ok;
}

static void storage_remove(const char*path){
	struct entry{uint64_t ino;int64_t off;uint16_t reclen;uint8_t type;char name[];};
	union{uint64_t align;char bytes[1024];}buf;
	int fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	ssize_t n;
	if(fd<0)return;
	while((n=getdents64(fd,buf.bytes,sizeof(buf.bytes)))>0)
		for(ssize_t off=0;off<n;){
			struct entry*entry=(void*)(buf.bytes+off);
			size_t base=offsetof(struct entry,name);
			char full[CONF_PATH_MAX];
			struct stat st;
			if(entry->reclen<base+1||entry->reclen>(size_t)(n-off))break;
			off+=entry->reclen;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			if(snprintf(full,sizeof(full),"%s/%s",path,entry->name)<(int)sizeof(full)){
				if(!lstat(full,&st)&&S_ISDIR(st.st_mode))storage_remove(full);
				else unlink(full);
			}
		}
	close(fd);rmdir(path);
}

static bool storage_write(const char*path,const char*text){
	FILE*file=fopen(path,"w");
	bool ok;
	if(!file)return false;
	ok=fputs(text,file)>=0;
	return fclose(file)==0&&ok;
}

static char*storage_read(const char*path){
	struct stat st;
	char*text;
	int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	ssize_t n;
	if(fd<0)return NULL;
	if(fstat(fd,&st)<0||st.st_size<0||st.st_size>4096){close(fd);return NULL;}
	if(!(text=malloc((size_t)st.st_size+1))){close(fd);return NULL;}
	n=read(fd,text,(size_t)st.st_size);close(fd);
	if(n!=(ssize_t)st.st_size){free(text);return NULL;}
	text[n]=0;return text;
}

static void storage_hex(const char*name,char*out,size_t size){
	static const char hex[]="0123456789abcdef";
	size_t used=0;
	for(const unsigned char*p=(const unsigned char*)name;*p&&used+2<size;p++){
		out[used++]=hex[*p>>4];out[used++]=hex[*p&15U];
	}
	out[used]=0;
}

static int store_set_int(confd_store*store,const char*path,int64_t value){
	ipcbus_writer writer;
	int r,saved;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_write_int(&writer,value)){ipcbus_writer_fini(&writer);errno=writer.error;return -1;}
	r=confd_set(store,path,ipcbus_view_root(writer.buf,writer.len,NULL),false);
	saved=errno;ipcbus_writer_fini(&writer);errno=saved;return r;
}

static bool store_int(confd_store*store,const char*path,int64_t wanted){
	ipcbus_value*value=confd_get(store,path,false);
	int64_t actual;
	bool ok=value&&ipcbus_value_as_int(value,&actual)&&actual==wanted;
	ipcbus_value_free(value);return ok;
}

static bool manifest_rejected(const char*text){
	confd_store system={0};
	confd_namespace_registry registry;
	bool rejected=false;
	storage_remove(MALFORMED_DIR);
	if(mkdir(MALFORMED_DIR,0700)==0&&
		mkdir(MALFORMED_DIR "/generations",0700)==0&&
		mkdir(MALFORMED_DIR "/generations/00000000000000000001",0700)==0&&
		storage_write(MALFORMED_DIR "/generations/00000000000000000001/namespaces.json",text)&&
		storage_write(MALFORMED_DIR "/namespaces.current","00000000000000000001")){
		confd_namespace_registry_init(&registry,&system);
		rejected=confd_namespace_load(&registry,MALFORMED_DIR)<0;
		confd_namespace_registry_fini(&registry);
	}
	storage_remove(MALFORMED_DIR);
	return rejected;
}

void namespace_storage_tests(void(*check)(bool,const char*)){
	const char*system_parent[]={"system"};
	char current[CONF_PATH_MAX],generation_dir[CONF_PATH_MAX],data[CONF_PATH_MAX],id[64],hex[160];
	confd_namespace_registry registry;
	confd_store system={0};
	confd_namespace*ns;
	char*saved=NULL;
	storage_remove(STORAGE_DIR);storage_remove(LEGACY_DIR);storage_remove(MALFORMED_DIR);
	mkdir(STORAGE_DIR,0700);
	confd_namespace_registry_init(&registry,&system);
	check(confd_namespace_load(&registry,STORAGE_DIR)==0&&
		confd_namespace_create(&registry,"test/data",0,0,0700,CONF_NAMESPACE_DEFAULT_QUOTA,
		system_parent,1,false,false)&&
		(ns=confd_namespace_find(&registry,"test/data"))&&store_set_int(ns->store,"/key",31)==0&&
		confd_namespace_flush(&registry)==0,"namespace generation commits atomically");
	snprintf(current,sizeof(current),"%s/namespaces.current",STORAGE_DIR);
	saved=storage_read(current);
	check(saved!=NULL,"namespace generation pointer is durable");
	confd_namespace_registry_fini(&registry);

	confd_namespace_registry_init(&registry,&system);
	check(confd_namespace_load(&registry,STORAGE_DIR)==0&&
		(ns=confd_namespace_find(&registry,"test/data"))&&store_int(ns->store,"/key",31),
		"a committed namespace generation loads its metadata and data together");
	confd_namespace_registry_fini(&registry);

	snprintf(generation_dir,sizeof(generation_dir),"%s/generations",STORAGE_DIR);
	snprintf(data,sizeof(data),"%s/.tmp.crash",generation_dir);
	check(mkdir(data,0700)==0&&storage_write("/tmp/confd-storage/generations/.tmp.crash/namespaces.json","broken"),
		"leave an interrupted generation behind");
	confd_namespace_registry_init(&registry,&system);
	check(confd_namespace_load(&registry,STORAGE_DIR)==0,
		"an unpublished generation is ignored after a crash");
	confd_namespace_registry_fini(&registry);
	storage_remove(data);

	if(saved){
		check(storage_write(current,"not-a-generation")&&
			(confd_namespace_registry_init(&registry,&system),confd_namespace_load(&registry,STORAGE_DIR)<0),
			"a corrupt generation pointer fails closed");
		confd_namespace_registry_fini(&registry);
		snprintf(id,sizeof(id),"%s",saved);
		id[strcspn(id,"\n")]=0;
		snprintf(generation_dir,sizeof(generation_dir),"%s/generations/%s",STORAGE_DIR,id);
		storage_hex("test/data",hex,sizeof(hex));
		snprintf(data,sizeof(data),"%s/%s.json",generation_dir,hex);
		char*value_text=storage_read(data);
		check(value_text&&storage_write(data,"{broken")&&
			(confd_namespace_registry_init(&registry,&system),confd_namespace_load(&registry,STORAGE_DIR)<0),
			"corrupt namespace data fails closed");
		confd_namespace_registry_fini(&registry);
		if(value_text)storage_write(data,value_text);
		free(value_text);
		check(unlink(data)==0&&(confd_namespace_registry_init(&registry,&system),
			confd_namespace_load(&registry,STORAGE_DIR)<0),"missing namespace data fails closed");
		confd_namespace_registry_fini(&registry);
		check(storage_write(current,saved),"restore the committed generation pointer");
	}
	free(saved);

	mkdir(LEGACY_DIR,0700);
	check(storage_write(LEGACY_DIR "/namespaces.json",
		"{\"version\":1,\"namespaces\":[{\"name\":\"test/legacy\",\"owner\":0,"
		"\"group\":0,\"mode\":448,\"quota\":65536,\"readonly\":false,"
		"\"parents\":[\"system\"]}]}"),"write a root-level manifest without a generation pointer");
	confd_namespace_registry_init(&registry,&system);
	check(confd_namespace_load(&registry,LEGACY_DIR)<0&&errno==EINVAL,
		"root-level manifests are rejected instead of migrated");
	confd_namespace_registry_fini(&registry);
	snprintf(current,sizeof(current),"%s/namespaces.current",LEGACY_DIR);
	check(access(current,F_OK)<0,"loading does not publish a generation for a root-level manifest");
	check(manifest_rejected("{\"version\":1,\"namespaces\":[]}"),
		"obsolete namespace manifest versions are rejected");
	check(manifest_rejected("{\"version\":2,\"namespaces\":[{\"name\":\"test/bad\""),
		"malformed namespace metadata fails closed");
	check(manifest_rejected("{\"version\":2,\"namespaces\":["
		"{\"name\":\"test/dup\",\"owner\":0,\"group\":0,\"mode\":448,\"quota\":65536,"
		"\"readonly\":false,\"parents\":[\"system\"]},"
		"{\"name\":\"test/dup\",\"owner\":0,\"group\":0,\"mode\":448,\"quota\":65536,"
		"\"readonly\":false,\"parents\":[\"system\"]}]}"),
		"duplicate namespace metadata fails closed");
	check(manifest_rejected("{\"version\":2,\"namespaces\":["
		"{\"name\":\"test/cycle-a\",\"owner\":0,\"group\":0,\"mode\":448,\"quota\":65536,"
		"\"readonly\":false,\"parents\":[\"test/cycle-b\"]},"
		"{\"name\":\"test/cycle-b\",\"owner\":0,\"group\":0,\"mode\":448,\"quota\":65536,"
		"\"readonly\":false,\"parents\":[\"test/cycle-a\"]}]}"),
		"cyclic namespace parents fail closed");
	check(manifest_rejected("{\"version\":2,\"namespaces\":["
		"{\"name\":\"test/duplicate-parent\",\"owner\":0,\"group\":0,\"mode\":448,"
		"\"quota\":65536,\"readonly\":false,\"parents\":[\"system\",\"system\"]}]}"),
		"duplicate namespace parents fail closed");
	storage_remove(STORAGE_DIR);storage_remove(LEGACY_DIR);storage_remove(MALFORMED_DIR);
}

static void on_watched(int bus,int subscription,const ipcbus_message*message,void*userdata){
	(void)bus;(void)subscription;(void)userdata;
	if(message->type==IPCBUS_MSG_EVENT&&conf_changed(message,"/"))watched++;
}

static void on_unwatched(int bus,int subscription,const ipcbus_message*message,void*userdata){
	(void)bus;(void)subscription;(void)userdata;
	if(message->type==IPCBUS_MSG_EVENT&&conf_changed(message,"/"))unwatched++;
}

static int child_status(pid_t child){
	int status=0;
	if(child<=0||waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

void client_identity_tests(void(*check)(bool,const char*)){
	const char*system_parent[]={"system"};
	confd_store system={0};
	confd_namespace_registry registry;
	confd_client*client=NULL;
	int ready[2]={-1,-1},start[2]={-1,-1};
	pid_t child=-1;
	confd_namespace_registry_init(&registry,&system);
	if(!registry.system||confd_namespace_create(&registry,"app/identity",USER_UID,USER_GID,0700,
		CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false,false)!=0)goto done;
	if(pipe(ready)<0||pipe(start)<0)goto done;
	fflush(stdout);child=fork();
	if(!child){
		char byte='x';
		close(ready[0]);close(start[1]);
		if(setresgid(0,USER_GID,0)<0||setresuid(0,USER_UID,0)<0||
			write(ready[1],&byte,1)!=1)_exit(1);
		if(read(start[0],&byte,1)!=1)_exit(1);
		_exit(0);
	}
	close(ready[1]);ready[1]=-1;close(start[0]);start[0]=-1;
	check(child>0&&read(ready[0],&(char){0},1)==1&&
		confd_namespace_register_client(&registry,child,USER_UID,USER_UID,"app/identity")==0,
		"client bindings use the target process's effective uid");
	check(child>0&&confd_namespace_register_client(&registry,child,USER_UID,2002,"app/identity")<0&&errno==EACCES&&
		confd_namespace_of_client(&registry,child,USER_UID)==confd_namespace_find(&registry,"app/identity"),
		"a binding names the namespace's real owner");
	client=confd_namespace_client(&registry,child,USER_UID);
	check(client!=NULL,"a live process identity satisfies its binding");
	if(client){
		client->starttime++;
		check(confd_namespace_client(&registry,child,USER_UID)==NULL,
			"PID reuse cannot inherit a stale application binding");
		if(confd_namespace_register_client(&registry,child,USER_UID,USER_UID,"app/identity")<0)child=-1;
	}
	if(start[1]>=0)close(start[1]);
	if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
	check(confd_namespace_client(&registry,child,USER_UID)==NULL,
		"a dead process binding is discarded");
done:
	if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
	for(size_t i=0;i<2;i++){
		if(ready[i]>=0)close(ready[i]);
		if(start[i]>=0)close(start[i]);
	}
	confd_namespace_registry_fini(&registry);
}

static int isolation_child(void){
	int bus;
	ipcbus_value*v=NULL,*info=NULL,*list=NULL;
	int64_t number;
	if(setgid(USER_GID)<0||setuid(USER_UID)<0)return 5;
	bus=ipcbus_create();
	if(bus<0)return 1;
	if(conf_get(bus,"test/owner2","/secret",&v)>=0||errno!=EACCES)return 2;
	ipcbus_value_free(v);v=NULL;
	if(conf_set(bus,"test/owner2","/secret",ipcbus_value_int(9))>=0||errno!=EACCES)return 3;
	if(conf_get(bus,"test/owner1","/secret",&v)<0||!ipcbus_value_as_int(v,&number)||number!=7)return 4;
	ipcbus_value_free(v);
	if(!ns_int(bus,"test/public","/shared",21))return 5;
	if(conf_set(bus,"test/public","/shared",ipcbus_value_int(22))>=0||errno!=EACCES)return 6;
	if(conf_set(bus,"system","/system-only",ipcbus_value_int(99))>=0||
		errno!=EACCES)return 10;
	if(conf_namespace_info(bus,"test/public",&info)<0||
		!ipcbus_value_as_string(ipcbus_value_get(info,"name"),NULL)||
		ipcbus_value_get(info,"owner")||ipcbus_value_get(info,"group")||
		ipcbus_value_get(info,"mode")||ipcbus_value_get(info,"quota")||
		ipcbus_value_get(info,"usage")||ipcbus_value_get(info,"readonly")||
		ipcbus_value_get(info,"parents"))return 7;
	ipcbus_value_free(info);info=NULL;
	if(conf_namespace_list(bus,&list)<0||!ipcbus_value_count(list))return 8;
	bool public_seen=false,leaked=false;
	for(size_t i=0;i<ipcbus_value_count(list);i++){
		ipcbus_value*entry=ipcbus_value_at(list,i);
		const char*name=ipcbus_value_as_string(ipcbus_value_get(entry,"name"),NULL);
		if(!name||strcmp(name,"test/public"))continue;
		public_seen=true;
		if(ipcbus_value_get(entry,"owner")||ipcbus_value_get(entry,"group")||
			ipcbus_value_get(entry,"mode")||ipcbus_value_get(entry,"quota")||
			ipcbus_value_get(entry,"usage")||
			ipcbus_value_get(entry,"parents"))leaked=true;
	}
	if(!public_seen||leaked)return 8;
	ipcbus_value_free(list);list=NULL;
	if(conf_namespace_info(bus,"test/owner1",&info)<0||
		!info_int(info,"owner",USER_UID)||!info_int(info,"group",USER_GID)||
		!info_int(info,"mode",0700)||!info_int(info,"quota",CONF_NAMESPACE_DEFAULT_QUOTA)||
		!ipcbus_value_get(info,"usage")||!ipcbus_value_get(info,"readonly")||
		!ipcbus_value_get(info,"parents"))return 9;
	ipcbus_value_free(info);
	return 0;
}

static int app_child(int sync_fd,int ready_fd){
	char byte;
	int bus;
	ipcbus_value*info=NULL,*v=NULL;
	const char*current=NULL;
	if(setgid(USER_GID)<0||setuid(USER_UID)<0)return 1;
	bus=ipcbus_create();
	if(bus<0||write(ready_fd,"x",1)!=1||read(sync_fd,&byte,1)!=1)return 1;
	if(conf_namespace_current(bus,&info)<0||
		!(current=ipcbus_value_as_string(ipcbus_value_get(info,"name"),NULL))||
		strcmp(current,"app/editor"))return 2;
	ipcbus_value_free(info);info=NULL;
	if(!ns_int(bus,NULL,"/user-only",41))return 31;
	if(!ns_int(bus,"","/user-only",41))return 34;
	if(conf_set(bus,"","/written-empty",ipcbus_value_int(45))<0||
		!ns_int(bus,NULL,"/written-empty",45))return 35;
	if(!ns_int(bus,NULL,"/system-only",42))return 32;
	if(!ns_int(bus,NULL,"/app-only",43))return 33;
	if(conf_set(bus,NULL,"/written",ipcbus_value_int(44))<0||
		!ns_int(bus,NULL,"/written",44))return 4;
	if(conf_get(bus,"app/other","/app-only",&v)>=0||errno!=EACCES)return 5;
	ipcbus_value_free(v);v=NULL;
	if(conf_set(bus,"defaults/demo","/theme",ipcbus_value_int(1))>=0||
		(errno!=EACCES&&errno!=EROFS))return 6;
	return 0;
}

/* One of two applications that run as the same user, which owns neither namespace. */
static int shared_child(int sync_fd,int ready_fd,const char*own,const char*other,int value){
	char byte;
	int bus;
	int64_t number=0;
	ipcbus_value*info=NULL,*v=NULL;
	const char*current=NULL;
	if(setgroups(0,NULL)<0||setgid(SHARED_UID)<0||setuid(SHARED_UID)<0)return 1;
	bus=ipcbus_create();
	if(bus<0||write(ready_fd,"x",1)!=1||read(sync_fd,&byte,1)!=1)return 1;
	if(!own)return conf_get(bus,other,"/own",&v)<0&&errno==EACCES&&
		conf_set(bus,other,"/own",ipcbus_value_int(1))<0&&errno==EACCES&&
		conf_watch(bus,other,on_watched,NULL)<0&&errno==EACCES?0:2;
	if(conf_namespace_current(bus,&info)<0||
		!(current=ipcbus_value_as_string(ipcbus_value_get(info,"name"),NULL))||strcmp(current,own))return 3;
	ipcbus_value_free(info);
	if(conf_set(bus,NULL,"/own",ipcbus_value_int(value))<0||
		conf_get(bus,own,"/own",&v)<0||!ipcbus_value_as_int(v,&number)||number!=value)return 4;
	ipcbus_value_free(v);v=NULL;
	if(conf_get(bus,other,"/own",&v)>=0||errno!=EACCES)return 5;
	if(conf_set(bus,other,"/own",ipcbus_value_int(9))>=0||errno!=EACCES)return 6;
	if(conf_watch(bus,other,on_watched,NULL)>=0||errno!=EACCES)return 7;
	if(conf_watch(bus,own,on_watched,NULL)<0)return 8;
	if(conf_namespace_set_readonly(bus,own,true)>=0||conf_namespace_delete(bus,own)>=0||
		conf_namespace_rename(bus,own,"app/shared-c")>=0||errno!=EACCES)return 9;
	return 0;
}

static void shared_user_tests(int bus,void(*check)(bool,const char*)){
	static const struct{const char*own,*other;uid_t owner;}cases[]={
		{"app/shared-a","app/shared-b",3001},{"app/shared-b","app/shared-a",3002},{NULL,"app/shared-a",0},
	};
	const char*parents[]={"system"};
	int sync[2],ready[2],status[3]={-1,-1,-1};
	char byte;
	check(!conf_namespace_create(bus,"app/shared-a",3001,3001,0700,CONF_NAMESPACE_DEFAULT_QUOTA,parents,1,false)&&
		!conf_namespace_create(bus,"app/shared-b",3002,3002,0700,CONF_NAMESPACE_DEFAULT_QUOTA,parents,1,false),
		"create the namespaces of two applications of one user");
	for(int i=0;i<3;i++){
		pid_t child;
		if(pipe(sync)<0||pipe(ready)<0)break;
		fflush(stdout);child=fork();
		if(!child){
			close(sync[1]);close(ready[0]);
			_exit(shared_child(sync[0],ready[1],cases[i].own,cases[i].other,61+i));
		}
		close(sync[0]);close(ready[1]);
		bool bound=child>0&&read(ready[0],&byte,1)==1;
		if(bound&&cases[i].own){
			bound=conf_namespace_register_client(bus,child,SHARED_UID,cases[i].own)<0&&errno==EACCES&&
				conf_namespace_register_client_for(bus,child,SHARED_UID,cases[1-i].owner,cases[i].own)<0&&
				errno==EACCES&&
				!conf_namespace_register_client_for(bus,child,SHARED_UID,cases[i].owner,cases[i].own);
		}
		if(bound)(void)write(sync[1],"x",1);
		close(sync[1]);close(ready[0]);
		status[i]=child_status(child);
		if(!bound)status[i]=-1;
		if(cases[i].own&&child>0)(void)conf_namespace_unregister_client(bus,child,SHARED_UID);
	}
	check(!status[0]&&!status[1]&&ns_int(bus,"app/shared-a","/own",61)&&ns_int(bus,"app/shared-b","/own",62),
		"applications that share a user reach only their own namespace");
	check(!status[2],"an unregistered process of that user reaches neither");
}

enum event_child_mode {EVENT_BOUND,EVENT_UNBOUND};

static void count_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	(void)bus;(void)subscription;(void)userdata;
	if(message->type==IPCBUS_MSG_EVENT&&conf_changed(message,"/"))watched++;
}

static int event_child(int mode,int go_fd,int ready_fd,int result_fd){
	char path[CONF_PATH_MAX],byte;
	ipcbus_value*info=NULL;
	int bus,subscription,code=0;
	if(setgid(USER_GID)<0||setuid(USER_UID)<0)return 1;
	if((bus=ipcbus_create())<0||write(ready_fd,"r",1)!=1||read(go_fd,&byte,1)!=1)return 1;
	if(mode==EVENT_UNBOUND){
		if(conf_watch(bus,"app/editor",count_event,NULL)>=0||errno!=EACCES)code|=0x100;
		if(confd_namespace_channel_path("app/editor",path,sizeof(path))<0)return 1;
		subscription=ipcbus_subscribe(bus,path,"Changed",count_event,NULL);
	}else{
		if(conf_namespace_current(bus,&info)<0)return 1;
		ipcbus_value_free(info);
		subscription=conf_watch(bus,"app/editor",count_event,NULL);
	}
	if(subscription<0||write(ready_fd,"r",1)!=1||read(go_fd,&byte,1)!=1)return 1;
	watched=0;
	/* The writer's reply precedes the pipe release, so its event is queued. */
	ipcbus_poll(bus,0);
	code|=watched>2?2:(int)watched;
	if(write(result_fd,&code,sizeof(code))!=sizeof(code))return 1;
	return 0;
}

static void run_event_case(int bus,int mode,bool unregister,bool expects_event,
	void(*check)(bool,const char*),const char*name){
	int go[2]={-1,-1},ready[2]={-1,-1},result[2]={-1,-1},code=-1,status=0;
	char byte='x';
	pid_t child=-1;
	if(pipe(go)<0||pipe(ready)<0||pipe(result)<0)goto done;
	fflush(stdout);child=fork();
	if(!child){
		close(go[1]);close(ready[0]);close(result[0]);
		_exit(event_child(mode,go[0],ready[1],result[1]));
	}
	close(go[0]);go[0]=-1;close(ready[1]);ready[1]=-1;close(result[1]);result[1]=-1;
	if(child>0&&read(ready[0],&byte,1)==1&&
		(mode==EVENT_UNBOUND||conf_namespace_register_client(bus,child,USER_UID,"app/editor")==0)&&
		write(go[1],"r",1)==1&&read(ready[0],&byte,1)==1){
		if(unregister)(void)conf_namespace_unregister_client(bus,child,USER_UID);
		(void)conf_set(bus,"app/editor","/event",ipcbus_value_int(expects_event?51:50));
		if(write(go[1],"r",1)==1)(void)read(result[0],&code,sizeof(code));
	}
	if(child>0)(void)waitpid(child,&status,0);
	check(child>0&&WIFEXITED(status)&&!WEXITSTATUS(status)&&code>=0&&
		!(code&0x100)&&((code&1)!=0)==expects_event,name);
done:
	for(size_t i=0;i<2;i++){
		if(go[i]>=0)close(go[i]);
		if(ready[i]>=0)close(ready[i]);
		if(result[i]>=0)close(result[i]);
	}
	if(child>0){kill(child,SIGKILL);waitpid(child,NULL,0);}
}

void confd_test_namespaces(int bus,void(*check)(bool,const char*)){
	const char*system_parent[]={"system"};
	const char*app_parent[]={"user/2001","system"};
	const char*base_parent[]={"test/base"};
	const char*ro_parent[]={"defaults/demo"};
	ipcbus_value*info=NULL;
	ipcbus_value*tombstone=NULL;
	char*growth=malloc(6001);
	int pipefd[2]={-1,-1},readypipe[2]={-1,-1};
	pid_t child;
	if(growth){
		memset(growth,'x',6000);growth[6000]=0;
	}
	check(conf_namespace_create(bus,"test/base",0,0,0755,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0&&
		conf_set(bus,"test/base","/inherited",ipcbus_value_int(11))==0&&
		conf_set(bus,"test/base","/only-base",ipcbus_value_int(5))==0&&
		conf_set(bus,"test/base","/delete-base",ipcbus_value_int(1))==0&&
		conf_set(bus,"test/base","/base-only",ipcbus_value_int(6))==0&&
		conf_set(bus,"test/base","/parent-default",ipcbus_value_int(12))==0&&
		conf_set(bus,"test/base","/parent-import",ipcbus_value_int(13))==0,
		"create a runtime namespace with its own tree");
	check(conf_namespace_create(bus,"test/child",0,0,0700,32768,base_parent,1,false)==0&&
		ns_int(bus,"test/child","/inherited",11)&&
		conf_set(bus,"test/child","/inherited",ipcbus_value_int(22))==0&&
		ns_int(bus,"test/child","/inherited",22)&&ns_int(bus,"test/base","/inherited",11),
		"layered reads fall back while writes stay in the selected namespace");
	int64_t child_usage=ns_usage(bus,"test/child");
	check(conf_delete(bus,"test/child","/delete-base")==0&&
		conf_get(bus,"test/child","/delete-base",&tombstone)<0&&errno==ENOENT&&
		ns_int(bus,"test/base","/delete-base",1)&&ns_usage(bus,"test/child")>child_usage,
		"a tombstone hides an inherited value without changing its parent");
	ipcbus_value_free(tombstone);tombstone=NULL;
	check(ns_default(bus,"test/child","/only-base",ipcbus_value_int(77))==0&&
		ns_int(bus,"test/child","/only-base",77)&&ns_int(bus,"test/base","/only-base",5),
		"default writes replace only the child value");
	check(ns_rename(bus,"test/child","/base-only","/moved")<0&&errno==ENOENT&&
		ns_int(bus,"test/base","/base-only",6),
		"rename cannot mutate an inherited parent value");
	check(conf_import(bus,"test/child","/imported","json","41")==0&&
		ns_int(bus,"test/child","/imported",41)&&
		conf_get(bus,"test/base","/imported",&tombstone)<0&&errno==ENOENT,
		"imports stay in the selected child namespace");
	ipcbus_value_free(tombstone);tombstone=NULL;
	int inherited_mode=ns_attribute(bus,"test/child","/base-only","Mode",0,false);
	int inherited_error=errno;
	check(inherited_mode<0&&inherited_error==ENOENT,
		"metadata writes cannot mutate an inherited parent node");
	check(ns_attribute(bus,"test/base","/base-only","Mode",0,false)==0700,
		"a child metadata attempt leaves the parent mode unchanged");
	check(ns_default(bus,"test/child","/parent-default",ipcbus_value_int(78))==0&&
		ns_int(bus,"test/child","/parent-default",78)&&
		ns_int(bus,"test/base","/parent-default",12),
		"defaults over an inherited path stay in the child namespace");
	check(conf_import(bus,"test/child","/parent-import","json","79")==0&&
		ns_int(bus,"test/child","/parent-import",79)&&
		ns_int(bus,"test/base","/parent-import",13),
		"imports over an inherited path stay in the child namespace");
	check(ns_mime(bus,"test/base","text/plain","baseapp")==0&&
		ns_mime(bus,"test/child","text/plain","childapp")==0&&
		ns_mime_is(bus,"test/base","text/plain","baseapp")&&
		ns_mime_is(bus,"test/child","text/plain","childapp"),
		"MIME overrides stay in the child namespace");
	check(conf_namespace_create(bus,"test/owner1",USER_UID,USER_GID,0700,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0&&
		conf_namespace_create(bus,"test/owner2",2002,2002,0700,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0&&
		conf_namespace_create(bus,"test/public",2002,2002,0777,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0&&
		conf_set(bus,"test/owner1","/secret",ipcbus_value_int(7))==0&&
		conf_set(bus,"test/public","/shared",ipcbus_value_int(21))==0&&
		ns_mode(bus,"test/public","/shared",0644)==0&&
		ns_mime(bus,"test/public","text/plain","editor")<0&&errno==EACCES,
		"namespace owners and modes are recorded independently");
	fflush(stdout);child=fork();
	if(!child)_exit(isolation_child());
	check(child_status(child)==0,"a user cannot read or write another owner's namespace");
	check(conf_set(bus,"system","/system-only",ipcbus_value_int(42))==0&&
		ns_mode(bus,"system","/system-only",0644)==0&&
		conf_namespace_create(bus,"user/2001",USER_UID,USER_GID,0700,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0&&
		conf_set(bus,"user/2001","/user-only",ipcbus_value_int(41))==0,
		"system defaults and per-user data are separate layers");
	ipcbus_value*legacy=NULL;
	int64_t legacy_value=0;
	check(conf_get(bus,CONF_NAMESPACE_SYSTEM,"/system-only",&legacy)==0&&
		ipcbus_value_as_int(legacy,&legacy_value)&&legacy_value==42,
		"an explicit system namespace reads system data");
	ipcbus_value_free(legacy);legacy=NULL;
	check(conf_namespace_create(bus,"app/editor",USER_UID,USER_GID,0700,CONF_NAMESPACE_DEFAULT_QUOTA,app_parent,2,false)==0&&
		conf_namespace_create(bus,"app/other",USER_UID,USER_GID,0700,CONF_NAMESPACE_DEFAULT_QUOTA,app_parent,2,false)==0&&
		conf_set(bus,"app/editor","/app-only",ipcbus_value_int(43))==0,
		"package namespaces can layer over user and system data");
	check(conf_namespace_create(bus,"app/renamed",USER_UID,USER_GID,0700,CONF_NAMESPACE_DEFAULT_QUOTA,app_parent,2,false)==0&&
		conf_set(bus,"app/renamed","/kept",ipcbus_value_int(7))==0&&
		conf_namespace_rename(bus,"app/renamed","app/other")<0&&errno==EEXIST&&
		conf_namespace_rename(bus,"app/renamed","user/2001")<0&&errno==EINVAL&&
		conf_namespace_rename(bus,"app/none","app/displaced")<0&&errno==ENOENT&&
		conf_namespace_rename(bus,"app/renamed","app/displaced")==0&&
		conf_namespace_create(bus,"app/renamed",2002,2002,0700,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0&&
		conf_get(bus,"app/renamed","/kept",&legacy)<0&&errno==ENOENT&&ns_int(bus,"app/displaced","/kept",7),
		"a renamed namespace takes its data along and leaves its name free");
	int ready[2]={-1,-1},go[2]={-1,-1};
	char byte='x';
	check(pipe(ready)==0&&pipe(go)==0,"open the pipes of the new owner");
	fflush(stdout);child=fork();
	if(!child){
		if(setgid(2003)<0||setuid(2003)<0||(bus=ipcbus_create())<0||
			write(ready[1],&byte,1)!=1||read(go[0],&byte,1)!=1)_exit(1);
		_exit(ns_int(bus,"app/displaced","/kept",7)&&
			conf_set(bus,"app/displaced","/kept",ipcbus_value_int(8))==0&&
			conf_namespace_set_owner(bus,"app/displaced",0,0)<0&&errno==EACCES?0:2);
	}
	close(ready[1]);close(go[0]);
	check(child>0&&read(ready[0],&byte,1)==1&&
		conf_namespace_register_client(bus,child,2003,"app/displaced")<0&&errno==EACCES,
		"another user is no client of an application's namespace");
	check(conf_namespace_set_owner(bus,"user/2001",2003,2003)<0&&errno==EINVAL&&
		conf_namespace_set_owner(bus,"app/none",2003,2003)<0&&errno==ENOENT&&
		conf_namespace_set_owner(bus,"app/displaced",2003,2003)==0&&
		conf_namespace_register_client(bus,child,2003,"app/displaced")==0,"root hands an application's settings over");
	(void)write(go[1],&byte,1);
	close(ready[0]);close(go[1]);
	check(child>0&&child_status(child)==0&&ns_int(bus,"app/displaced","/kept",8),
		"the new owner of a namespace reads and writes what is in it");
	check(conf_namespace_delete(bus,"app/renamed")==0&&conf_namespace_delete(bus,"app/displaced")==0,
		"remove the renamed namespaces");
	check(conf_namespace_create(bus,"defaults/demo",0,0,0755,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0&&
		conf_set(bus,"defaults/demo","/theme",ipcbus_value_int(9))==0&&
		conf_namespace_set_readonly(bus,"defaults/demo",true)==0,
		"root populates a defaults layer before making it read-only");
	check(conf_namespace_delete_writable(bus,"defaults/demo")<0&&errno==EROFS&&ns_int(bus,"defaults/demo","/theme",9),
		"a delete that spares read-only namespaces leaves it");
	check(conf_set(bus,"defaults/demo","/theme",ipcbus_value_int(10))<0&&errno==EROFS&&
		conf_delete(bus,"defaults/demo","/theme")<0&&errno==EROFS&&
		ns_mime(bus,"defaults/demo","text/plain","editor")<0&&errno==EROFS&&
		ns_mode(bus,"defaults/demo","/theme",0600)<0&&errno==EROFS&&
		ns_attribute(bus,"defaults/demo","/theme","Owner",2002,true)<0&&errno==EROFS&&
		ns_attribute(bus,"defaults/demo","/theme","Group",2002,true)<0&&errno==EROFS&&
		ns_default(bus,"defaults/demo","/theme",ipcbus_value_int(11))<0&&errno==EROFS&&
		ns_rename(bus,"defaults/demo","/theme","/renamed")<0&&errno==EROFS&&
		conf_import(bus,"defaults/demo","/theme","json","12")<0&&errno==EROFS&&
		conf_load(bus,"defaults/demo","/tmp/confd-ns-readonly","json",false)<0&&
		errno==EROFS,
		"read-only defaults reject every mutation category for root");
	check(conf_namespace_create(bus,"test/rouser",USER_UID,USER_GID,0700,CONF_NAMESPACE_DEFAULT_QUOTA,ro_parent,1,false)==0&&
		ns_int(bus,"test/rouser","/theme",9),
		"a runtime namespace reads through its defaults parent");
	if(pipe(pipefd)<0||pipe(readypipe)<0)child=-1;
	else{
		fflush(stdout);child=fork();
		if(!child){
			close(pipefd[1]);close(readypipe[0]);
			_exit(app_child(pipefd[0],readypipe[1]));
		}
		close(pipefd[0]);close(readypipe[1]);
		char ready;
		if(read(readypipe[0],&ready,1)!=1)child=-1;
		close(readypipe[0]);
	}
	check(child>0&&conf_namespace_register_client(bus,child,2002,"app/editor")<0&&errno==EACCES,
		"client registration rejects forged user identity");
	check(child>0&&conf_namespace_register_client(bus,child,USER_UID,"app/editor")==0,
		"pkgd can bind a launched process to its app namespace");
	if(child>0)write(pipefd[1],"x",1);
	if(pipefd[1]>=0)close(pipefd[1]);
	check(child_status(child)==0&&ns_int(bus,"app/editor","/written",44),
		"a registered app uses its app tree by default and cannot select another app");
	if(child>0)check(conf_namespace_unregister_client(bus,child,USER_UID)==0,
		"app namespace mappings can be removed with the process");
	run_event_case(bus,EVENT_BOUND,false,true,check,
		"a bound application receives its own namespace events");
	run_event_case(bus,EVENT_UNBOUND,false,false,check,
		"a same-uid process cannot authorize or receive another application's events");
	run_event_case(bus,EVENT_BOUND,true,false,check,
		"unregistering an application stops targeted event delivery");
	shared_user_tests(bus,check);
	check(conf_namespace_create(bus,"test/quota",0,0,0700,CONF_NAMESPACE_MIN_QUOTA,system_parent,1,false)==0&&
		growth&&conf_set(bus,"test/quota","/large",ipcbus_value_string(growth))<0&&errno==E2BIG&&
		conf_namespace_info(bus,"test/quota",&info)==0&&info_int(info,"quota",CONF_NAMESPACE_MIN_QUOTA),
		"namespace quotas reject oversized trees");
	ipcbus_value_free(info);info=NULL;free(growth);
	int64_t quota_usage=ns_usage(bus,"test/quota");
	check(quota_usage>0&&quota_usage<=(int64_t)CONF_NAMESPACE_MIN_QUOTA,
		"namespace metadata reports bounded quota usage");
	check(conf_namespace_create(bus,"test/limit",0,0,0700,CONF_NAMESPACE_MIN_QUOTA,system_parent,1,false)==0,
		"create a namespace for write-path quota checks");
	bool filled=false;
	for(unsigned i=0;i<64;i++){
		char path[32];
		snprintf(path,sizeof(path),"/fill%02u",i);
		if(conf_set(bus,"test/limit",path,ipcbus_value_int(i))<0){filled=errno==E2BIG;break;}
	}
	int64_t filled_usage=ns_usage(bus,"test/limit");
	check(filled&&ns_int(bus,"test/limit","/fill00",0)&&filled_usage>0&&
		filled_usage<=(int64_t)CONF_NAMESPACE_MIN_QUOTA,
		"fill a namespace to its quota boundary");
	check(ns_rename(bus,"test/limit","/fill00","/renamed")<0&&errno==E2BIG,
		"rename obeys the namespace quota");
	check(conf_import(bus,"test/limit","/imported","json","\"quota\"")<0&&errno==E2BIG,
		"import obeys the namespace quota");
	check(ns_default(bus,"test/limit","/defaulted",ipcbus_value_int(1))<0&&errno==E2BIG,
		"defaults obey the namespace quota");
	check(ns_mime(bus,"test/limit","text/plain","editor")<0&&errno==E2BIG,
		"MIME defaults obey the namespace quota");
	check(ns_attribute(bus,"test/limit","/fill00","Mode",0640,true)==0&&
		ns_attribute(bus,"test/limit","/fill00","Mode",0,false)==0640&&
		ns_usage(bus,"test/limit")==filled_usage,
		"metadata changes use quota accounting without growing the data tree");
	check(ns_attribute(bus,"test/limit","/fill00","Mode",01000,true)<0&&errno==EINVAL&&
		ns_attribute(bus,"test/limit","/fill00","Mode",0,false)==0640,
		"invalid metadata changes leave the namespace unchanged");
	check(storage_write("/tmp/confd-ns-load.json","{\"added\":true}")&&
		conf_load(bus,"test/limit","/tmp/confd-ns-load.json","json",false)<0&&
		errno==E2BIG&&
		ns_include(bus,"test/limit","/tmp/confd-ns-load.json")<0&&errno==E2BIG&&
		ns_int(bus,"test/limit","/fill00",0)&&
		conf_get(bus,"test/limit","/added",&tombstone)<0&&errno==ENOENT,
		"Load and Include obey the namespace quota");
	ipcbus_value_free(tombstone);tombstone=NULL;
	unlink("/tmp/confd-ns-load.json");
	check(ns_int(bus,"test/limit","/fill00",0),
		"rejected mutations leave the quota-boundary tree unchanged");
	int64_t before_mime=ns_usage(bus,"test/base");
	check(ns_mime(bus,"test/base","image/png","editor")==0&&
		ns_usage(bus,"test/base")>before_mime,
		"MIME defaults contribute to namespace usage");
	check(conf_namespace_create(bus,"test/watch",0,0,0700,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0&&
		conf_namespace_create(bus,"test/other",0,0,0700,CONF_NAMESPACE_DEFAULT_QUOTA,system_parent,1,false)==0,
		"create namespaces with separate watch streams");
	ipcbus_value*request_args=ipcbus_value_map(),*plain_args=ipcbus_value_map(),*selected=NULL;
	bool api_ok=request_args&&plain_args&&
		conf_set(bus,"test/watch","/api-key",ipcbus_value_int(51))==0&&
		conf_set(bus,"test/other","/api-key",ipcbus_value_int(52))==0&&
		conf_set(bus,"system","/api-key",ipcbus_value_int(53))==0&&
		ipcbus_value_set(request_args,"path",ipcbus_value_string("/api-key"))==0&&
		ipcbus_value_set(request_args,"ns",ipcbus_value_string("test/other"))==0&&
		ipcbus_value_set(plain_args,"path",ipcbus_value_string("/api-key"))==0;
	size_t request_count=request_args?ipcbus_value_count(request_args):0;
	const char*request_ns=request_args?ipcbus_value_as_string(ipcbus_value_get(request_args,"ns"),NULL):NULL;
	if(api_ok)api_ok=conf_request(bus,"Get",request_args,"test/watch",&selected)<0&&
		errno==EINVAL&&!selected;
	check(api_ok&&ipcbus_value_count(request_args)==request_count&&
		request_ns&&!strcmp(request_ns,"test/other"),
		"a generic ns argument is rejected without mutating the caller map");
	if(api_ok)api_ok=conf_request(bus,"Get",plain_args,"test/watch",&selected)==0&&
		ipcbus_value_as_int(selected,&legacy_value)&&legacy_value==51;
	ipcbus_value_free(selected);selected=NULL;
	if(api_ok)api_ok=conf_request(bus,"Get",plain_args,"",&selected)==0&&
		ipcbus_value_as_int(selected,&legacy_value)&&legacy_value==53;
	ipcbus_value_free(selected);selected=NULL;
	if(api_ok)api_ok=conf_request(bus,"Get",plain_args,NULL,&selected)==0&&
		ipcbus_value_as_int(selected,&legacy_value)&&legacy_value==53;
	ipcbus_value_free(selected);selected=NULL;
	check(api_ok,"the namespace parameter selects the request namespace");
	ipcbus_value_free(plain_args);ipcbus_value_free(request_args);
	watched=unwatched=0;
	int a=conf_watch(bus,"test/watch",on_watched,NULL);
	int b=conf_watch(bus,"test/other",on_unwatched,NULL);
	check(a>=0&&b>=0&&conf_set(bus,"test/other","/key",ipcbus_value_int(1))==0,
		"subscribe to each namespace's event channel");
	test_wait_while(!unwatched)if(ipcbus_poll(bus,100)<0)break;
	check(watched==0&&unwatched==1,"a change in one namespace does not reach another watch");
	check(conf_set(bus,"test/watch","/key",ipcbus_value_int(2))==0,"write to the watched namespace");
	test_wait_while(!watched)if(ipcbus_poll(bus,100)<0)break;
	check(watched==1&&unwatched==1,"the watched namespace delivers its own event");
	if(a>=0)ipcbus_close(a);
	if(b>=0)ipcbus_close(b);
	check(conf_namespace_flush(bus)==0&&(restart_usage=ns_usage(bus,"test/limit"))>0,
		"flush namespace metadata and data atomically");
}

void confd_test_namespaces_restart(int bus,void(*check)(bool,const char*)){
	ipcbus_value*info=NULL;
	ipcbus_value*tombstone=NULL;
	check(access(NS_DIR "/namespaces.json.tmp.dead",F_OK)==0&&
		ns_int(bus,"test/base","/inherited",11)&&ns_int(bus,"test/child","/inherited",22)&&
		ns_int(bus,"test/base","/only-base",5)&&ns_int(bus,"test/child","/only-base",77)&&
		ns_int(bus,"test/base","/base-only",6)&&ns_int(bus,"test/child","/base-only",6)&&
		ns_int(bus,"test/base","/delete-base",1)&&
		conf_get(bus,"test/child","/delete-base",&tombstone)<0&&errno==ENOENT,
		"namespace values, parents and tombstones survive a restart despite an interrupted write");
	ipcbus_value_free(tombstone);tombstone=NULL;
	check(ns_int(bus,"user/2001","/user-only",41)&&ns_int(bus,"defaults/demo","/theme",9)&&
		ns_int(bus,"test/rouser","/theme",9),
		"user, defaults and layered data survive a daemon restart");
	check(conf_namespace_info(bus,"test/owner2",&info)==0&&info_int(info,"owner",2002)&&
		info_int(info,"mode",0700),"namespace ownership and ACL survive a restart");
	ipcbus_value_free(info);info=NULL;
	check(conf_namespace_info(bus,"test/limit",&info)==0&&info_int(info,"usage",restart_usage),
		"namespace usage survives a restart unchanged");
	ipcbus_value_free(info);info=NULL;
	bool read_only=false;
	if(conf_namespace_info(bus,"defaults/demo",&info)==0&&info&&
		ipcbus_value_get(info,"readonly"))
		read_only=ipcbus_value_as_bool(ipcbus_value_get(info,"readonly"),&read_only);
	check(read_only,
		"read-only defaults remain read-only after restart");
	ipcbus_value_free(info);
}
