/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include"../confd.h"
#include"../../bootmenu/boot-item.h"
#include<aux/permissions.h>
#include<gui/shell-prefs.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<sys/window.h>
#include<unistd.h>

#define TEST_STORE "/tmp/confd-selftest.json"
#define TEST_OLD_STORE "/tmp/confd-old-config.json"
#define TEST_ROOT "/apps/1001"
#define NAMESPACE_DIR "/tmp/confd-namespaces"

static unsigned passed,failed,events;
static bool up;
extern void confd_test_values(int bus,void(*check)(bool,const char*));
extern void confd_test_boot_items(int bus,void(*check)(bool,const char*));
extern void confd_test_boot_item_list(int bus,void(*check)(bool,const char*));
extern void confd_test_boot_item_gui(int bus,void(*check)(bool,const char*));
extern void confd_test_boot_item_restart_prepare(int bus,void(*check)(bool,const char*));
extern void confd_test_boot_item_restart_verify(int bus,void(*check)(bool,const char*));
extern void confd_test_secrets(int bus,void(*check)(bool,const char*));
extern void confd_test_secrets_volatile(int bus,void(*check)(bool,const char*));
extern void confd_test_secrets_restart(int bus,void(*check)(bool,const char*));
extern void confd_test_namespaces(int bus,void(*check)(bool,const char*));
extern void confd_test_namespaces_restart(int bus,void(*check)(bool,const char*));
extern void confd_test_savedstate(void(*check)(bool,const char*));
extern void confd_test_savedstate_ipc(int bus,void(*check)(bool,const char*));
extern void client_identity_tests(void(*check)(bool,const char*));
extern void namespace_storage_tests(void(*check)(bool,const char*));

static void check(bool ok,const char*name){
	printf("confd selftest: %s: %s\n",ok?"ok":"FAIL",name);
	if(ok)passed++;else failed++;
}

static void on_up(int bus,int sub,const ipcbus_message*m,void*userdata){
	(void)bus,(void)sub,(void)userdata;
	if(m->type==IPCBUS_MSG_UP)up=true;
}

static void on_changed(int bus,int sub,const ipcbus_message*m,void*userdata){
	(void)bus,(void)sub,(void)userdata;
	if(m->type==IPCBUS_MSG_EVENT&&conf_changed(m,TEST_ROOT))events++;
}

static pid_t start_server(int bus){
	pid_t child;
	int watch;
	up=false;watch=ipcbus_watch_method(bus,CONF_BUS_PATH,"Get",on_up,NULL);
	fflush(stdout);child=fork();
	if(!child){
		char*const argv[]={"confd",NULL};
		unsetenv("ESYSMGR_STARTUP_FD");execv("/usr/bin/confd-test",argv);_exit(127);
	}
	test_wait_while(watch>=0&&child>0&&!up)ipcbus_poll(bus,100);
	if(watch>=0)ipcbus_close(watch);
	check(child>0&&up,"daemon publishes methods with no filesystem startup options");
	return child;
}

static void stop_server(pid_t child){
	int status=0;
	if(child<=0)return;
	kill(child,SIGTERM);
	check(waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),"memory-only daemon stops cleanly");
}

static bool get_int(int bus,const char*path,int64_t wanted){
	ipcbus_value*v=NULL;
	int64_t number;
	bool ok=conf_get(bus,CONF_NAMESPACE_SYSTEM,path,&v)==0&&ipcbus_value_as_int(v,&number)&&number==wanted;
	ipcbus_value_free(v);return ok;
}

static bool get_string(int bus,const char*path,const char*wanted){
	ipcbus_value*v=NULL;
	const char*text;
	bool ok=conf_get(bus,CONF_NAMESPACE_SYSTEM,path,&v)==0&&(text=ipcbus_value_as_string(v,NULL))&&!strcmp(text,wanted);
	ipcbus_value_free(v);return ok;
}

static int set_value(int bus,const char*path,ipcbus_value*v){
	int r=conf_set(bus,CONF_NAMESPACE_SYSTEM,path,v),saved=errno;
	ipcbus_value_free(v);errno=saved;return r;
}

static int run_capture(char*const argv[],char*out,size_t size){
	int pipefd[2],status=0;
	pid_t child;
	size_t used=0;
	if(!size||pipe(pipefd)<0)return -1;
	fflush(stdout);child=fork();
	if(child<0){close(pipefd[0]);close(pipefd[1]);return -1;}
	if(!child){
		close(pipefd[0]);
		if(dup2(pipefd[1],STDOUT_FILENO)<0)_exit(127);
		close(pipefd[1]);execv(argv[0],argv);_exit(127);
	}
	close(pipefd[1]);
	while(used+1<size){
		ssize_t got=read(pipefd[0],out+used,size-used-1);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)break;
		used+=(size_t)got;
	}
	out[used]=0;close(pipefd[0]);
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static int request(int bus,const char*method,const char*path,ipcbus_value*v,const char*to,ipcbus_value**out){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!args){ipcbus_value_free(v);return -1;}
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r&&v)r=ipcbus_value_set(args,"value",v);else ipcbus_value_free(v);
	if(!r&&to)r=ipcbus_value_set(args,"to",ipcbus_value_string(to));
	if(!r)r=conf_request(bus,method,args,CONF_NAMESPACE_SYSTEM,out);else errno=r,r=-1;
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

static int set_with_save(int bus,const char*path,int64_t number,ipcbus_value*save){
	ipcbus_value*args=ipcbus_value_map();
	int r,saved;
	if(!args){ipcbus_value_free(save);return -1;}
	r=ipcbus_value_set(args,"path",ipcbus_value_string(path));
	if(!r)r=ipcbus_value_set(args,"value",ipcbus_value_int(number));
	if(!r)r=ipcbus_value_set(args,"save",save);else ipcbus_value_free(save);
	if(!r)r=conf_request(bus,"Set",args,CONF_NAMESPACE_SYSTEM,NULL);else errno=r,r=-1;
	saved=errno;ipcbus_value_free(args);errno=saved;return r;
}

static int transaction_request(int bus,const ipcbus_value*expected,bool fail){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=10000};
	int result,saved;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"ns");ipcbus_write_string(&writer,CONF_NAMESPACE_SYSTEM);
	ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,"/transaction-test");
	ipcbus_write_key(&writer,"exists");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"expected");ipcbus_value_write(expected,&writer);
	ipcbus_write_key(&writer,"operations");ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,"/transaction-test/first");
	ipcbus_write_key(&writer,"value");ipcbus_write_int(&writer,2);
	ipcbus_write_key(&writer,"tree");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"save");ipcbus_write_bool(&writer,true);
	ipcbus_write_map_end(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,
		fail?"/transaction-test/missing":"/transaction-test/second");
	if(fail){ipcbus_write_key(&writer,"delete");ipcbus_write_bool(&writer,true);}
	else{
		ipcbus_write_key(&writer,"value");ipcbus_write_int(&writer,3);
		ipcbus_write_key(&writer,"tree");ipcbus_write_bool(&writer,false);
		ipcbus_write_key(&writer,"save");ipcbus_write_bool(&writer,true);
	}
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);ipcbus_write_map_end(&writer);
	if(writer.error){errno=writer.error;ipcbus_writer_fini(&writer);return -1;}
	result=ipcbus_call_method_writer(bus,CONF_BUS_PATH,"Transaction",&writer,&reply);
	saved=errno;ipcbus_writer_fini(&writer);
	if(result<0){errno=saved;return -1;}
	result=reply.status;ipcbus_result_release(bus,&reply);
	if(result<0)return -(errno=-result);
	return 0;
}

static void transaction_tests(int bus){
	ipcbus_value*expected=NULL;
	pid_t child;
	int status=0;
	bool ready=set_value(bus,"/transaction-test/first",ipcbus_value_int(1))==0&&
		conf_get(bus,CONF_NAMESPACE_SYSTEM,"/transaction-test",&expected)==0;
	check(ready,"prepare an atomic configuration transaction");
	if(!ready){ipcbus_value_free(expected);return;}
	check(transaction_request(bus,expected,true)<0&&errno==ENOENT&&
		get_int(bus,"/transaction-test/first",1),
		"a failed transaction leaves earlier operations unapplied");
	child=fork();
	if(!child){
		int client;
		if(setgid(1001)<0||setuid(1001)<0||(client=ipcbus_create())<0)_exit(1);
		if(transaction_request(client,expected,false)>=0||errno!=EACCES)_exit(2);
		ipcbus_destroy(client);_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status)&&
		get_int(bus,"/transaction-test/first",1),"an unprivileged client cannot invoke a transaction");
	check(transaction_request(bus,expected,false)==0&&
		get_int(bus,"/transaction-test/first",2)&&get_int(bus,"/transaction-test/second",3),
		"a transaction commits all validated operations");
	check(transaction_request(bus,expected,false)<0&&errno==EAGAIN&&
		get_int(bus,"/transaction-test/first",2),"a stale transaction leaves newer data intact");
	ipcbus_value_free(expected);
	check(conf_delete(bus,CONF_NAMESPACE_SYSTEM,"/transaction-test")==0,
		"remove the transaction fixture");
}

static bool write_file(const char*path,const char*text){
	FILE*f=fopen(path,"w");
	if(!f)return false;
	bool ok=fputs(text,f)>=0;
	return fclose(f)==0&&ok;
}

static void remove_tree(const char*path){
	struct entry{uint64_t ino;int64_t off;uint16_t reclen;uint8_t type;char name[];};
	union{uint64_t align;char bytes[1024];}buf;
	struct stat st;
	int fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	ssize_t n;
	if(fd<0)return;
	while((n=getdents64(fd,buf.bytes,sizeof(buf.bytes)))>0)
		for(ssize_t off=0;off<n;){
			struct entry*entry=(void*)(buf.bytes+off);
			size_t base=offsetof(struct entry,name);
			char full[CONF_PATH_MAX];
			if(entry->reclen<base+1||entry->reclen>(size_t)(n-off))break;
			off+=entry->reclen;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			if(snprintf(full,sizeof(full),"%s/%s",path,entry->name)<(int)sizeof(full)){
				if(!lstat(full,&st)&&S_ISDIR(st.st_mode))remove_tree(full);
				else unlink(full);
			}
		}
	close(fd);rmdir(path);
}

static void clear_namespace_dir(void){
	remove_tree(NAMESPACE_DIR);
}

static void permissions(int bus){
	ipcbus_value*v=ipcbus_value_map();
	int status=0;
	pid_t child;
	check(conf_set_tree(bus,CONF_NAMESPACE_SYSTEM,"/apps",v)==0&&
		request(bus,"SetMode","/apps",ipcbus_value_int(0755),NULL,NULL)==0&&
		conf_set_tree(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT,v)==0&&
		request(bus,"SetOwner",TEST_ROOT,ipcbus_value_int(1001),NULL,NULL)==0&&
		request(bus,"SetGroup",TEST_ROOT,ipcbus_value_int(1001),NULL,NULL)==0,
		"root provisions an app directory with per-node ownership");
	ipcbus_value_free(v);
	check(set_value(bus,"/shared/key",ipcbus_value_int(3))==0&&
		request(bus,"SetGroup","/shared",ipcbus_value_int(1001),NULL,NULL)==0&&
		request(bus,"SetMode","/shared",ipcbus_value_int(0770),NULL,NULL)==0&&
		request(bus,"SetGroup","/shared/key",ipcbus_value_int(1001),NULL,NULL)==0&&
		request(bus,"SetMode","/shared/key",ipcbus_value_int(0660),NULL,NULL)==0,
		"group access is independent of app path prefixes");
	check(set_value(bus,"/network/config/runtime_probe",ipcbus_value_int(42))==0,
		"a runtime config child can be created after the read ACL is applied");
	fflush(stdout);child=fork();
	if(!child){
		int b;
		ipcbus_value*out=NULL;
		shell_prefs prefs;
		if(setgid(1001)<0||setuid(1001)<0||(b=ipcbus_create())<0)_exit(1);
		if(set_value(b,TEST_ROOT "/owned",ipcbus_value_int(7))<0||!get_int(b,TEST_ROOT "/owned",7))_exit(2);
		if(set_value(b,"/apps/1002/key",ipcbus_value_int(1))>=0||errno!=EACCES)_exit(3);
		if(set_value(b,"/shared/key",ipcbus_value_int(8))<0||!get_int(b,"/shared/key",8))_exit(4);
		if(set_with_save(b,"/shared/key",9,ipcbus_value_bool(false))>=0||
		   errno!=EACCES||!get_int(b,"/shared/key",8))_exit(15);
		if(conf_delete(b,CONF_NAMESPACE_SYSTEM,"/desktop")>=0||errno!=EACCES)_exit(5);
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/desktop/shell/lock_pin_hash",&out)>=0||errno!=EACCES)_exit(6);
		if(shell_prefs_load(&prefs,NULL)>=0||errno!=EACCES)_exit(15);
		if(conf_save(b,CONF_NAMESPACE_SYSTEM,TEST_STORE,NULL)>=0||errno!=EACCES)_exit(7);
		if(conf_load(b,CONF_NAMESPACE_SYSTEM,TEST_STORE,NULL,false)>=0||errno!=EACCES)_exit(8);
		if(request(b,"SetOwner",TEST_ROOT,ipcbus_value_int(1002),NULL,NULL)>=0||errno!=EACCES)_exit(9);
		if(request(b,"SetGroup",TEST_ROOT,ipcbus_value_int(1002),NULL,NULL)>=0||errno!=EACCES)_exit(10);
		if(request(b,"SetMode",TEST_ROOT,ipcbus_value_int(0750),NULL,NULL)<0)_exit(11);
		if(conf_export(b,CONF_NAMESPACE_SYSTEM,"/","json",&out)<0)_exit(12);
		if(strstr(ipcbus_value_as_string(out,NULL),"desktop"))_exit(13);
		ipcbus_value_free(out);
		if(ipcbus_create_channel(b,CONF_BUS_PATH "/spoof","Changed")>=0)_exit(14);
		ipcbus_destroy(b);_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"actual peer uid/gid enforce traversal, group writes, ownership and privileged I/O");
	if(status)printf("confd selftest: permission child status %d\n",status);
	fflush(stdout);child=fork();
	if(!child){
		gid_t groups[]={AUX_CONFIG_READ_GID};
		int b;ipcbus_value*out=NULL;
		if(setgroups(1,groups)<0||setgid(1001)<0||setuid(1001)<0||
			(b=ipcbus_create())<0)_exit(1);
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/desktop/shell/theme",&out)<0)_exit(2);
		ipcbus_value_free(out);out=NULL;
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/network/config",&out)<0)_exit(3);
		ipcbus_value_free(out);out=NULL;
		if(!get_int(b,"/network/config/runtime_probe",42))_exit(16);
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/gui/clipboard/history",&out)>=0||
			errno!=EACCES)_exit(4);
		ipcbus_value_free(out);out=NULL;
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/desktop/shell/lock_pin_hash",&out)>=0||
			errno!=EACCES)_exit(5);
		if(conf_set(b,CONF_NAMESPACE_SYSTEM,"/network/config",ipcbus_value_null())>=0||
			errno!=EACCES)_exit(6);
		ipcbus_destroy(b);_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"config-read permits ordinary settings but never the legacy PIN hash");
	fflush(stdout);child=fork();
	if(!child){
		gid_t groups[]={WINDOW_GUI_CLIENT_GID};
		int b;ipcbus_value*out=NULL;
		shell_prefs prefs;
		if(setgroups(1,groups)<0||setgid(1001)<0||setuid(1001)<0||
			(b=ipcbus_create())<0)_exit(1);
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/desktop/shell/theme",&out)<0)_exit(2);
		ipcbus_value_free(out);out=NULL;
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/desktop/shell",&out)<0||
			!ipcbus_value_get(out,"dpi")||ipcbus_value_get(out,"lock_enabled")||
			ipcbus_value_get(out,"idle_lock_sec")||ipcbus_value_get(out,"lock_pin_hash"))_exit(3);
		ipcbus_value_free(out);out=NULL;
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/desktop/shell/lock_enabled",&out)>=0||
			errno!=EACCES)_exit(4);
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/desktop/shell/lock_pin_hash",&out)>=0||
			errno!=EACCES)_exit(5);
		if(set_value(b,"/desktop/shell/dpi",ipcbus_value_int(96))>=0||errno!=EACCES)_exit(6);
		if(shell_prefs_load(&prefs,NULL)<0)_exit(7);
		ipcbus_destroy(b);_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"a GUI client reads appearance settings only");
	if(status)printf("confd selftest: gui client child status %d\n",status);
	check(write_file(TEST_OLD_STORE,
		"{\"$confd\":[0,0,493,true,false,false,-1,true,{"
		"\"network\":[0,0,448,true,false,false,-1,true,{"
		"\"config\":[0,0,448,true,false,false,-1,true,{"
		"\"value\":[0,0,384,true,false,false,3,false,1]}]}],"
		"\"desktop\":[0,0,448,true,false,false,-1,true,{"
		"\"shell\":[0,0,448,true,false,false,-1,true,{"
		"\"lock_pin_hash\":[0,0,384,true,false,false,5,false,\"\"]}]}]}]}")&&
		conf_load(bus,CONF_NAMESPACE_SYSTEM,TEST_OLD_STORE,NULL,false)==0,
		"load a saved store with pre-policy configuration modes");
	fflush(stdout);child=fork();
	if(!child){
		gid_t groups[]={AUX_CONFIG_READ_GID};
		int b;ipcbus_value*out=NULL;
		if(setgroups(1,groups)<0||setgid(1001)<0||setuid(1001)<0||
			(b=ipcbus_create())<0)_exit(1);
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/network/config",&out)<0)_exit(2);
		ipcbus_value_free(out);out=NULL;
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/desktop/shell/lock_pin_hash",&out)>=0||
			errno!=EACCES)_exit(3);
		if(conf_set(b,CONF_NAMESPACE_SYSTEM,"/network/config",ipcbus_value_null())>=0||
			errno!=EACCES)_exit(4);
		ipcbus_destroy(b);_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"config-read survives loading a pre-policy saved store");
	unlink(TEST_OLD_STORE);
	check(conf_load(bus,CONF_NAMESPACE_SYSTEM,CONFD_DEFAULTS,NULL,true)==0,
		"restore shipped defaults after the saved-store ACL test");
	check(request(bus,"SetMode","/shared",ipcbus_value_int(0700),NULL,NULL)==0,"remove group traversal");
	child=fork();
	if(!child){
		int b;
		ipcbus_value*out=NULL;
		if(setgid(1001)<0||setuid(1001)<0||(b=ipcbus_create())<0)_exit(1);
		if(conf_get(b,CONF_NAMESPACE_SYSTEM,"/shared/key",&out)>=0||errno!=EACCES)_exit(2);
		ipcbus_destroy(b);_exit(0);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status),
		"readable leaf cannot bypass a non-searchable parent");
}

static void api(int bus){
	ipcbus_value*v=NULL,*map;
	int64_t count=0;
	int sub=conf_watch(bus,CONF_NAMESPACE_SYSTEM,on_changed,NULL);
	check(sub>=0,"subscribe before writes");
	check(set_value(bus,TEST_ROOT "/integer",ipcbus_value_int(INT64_MAX))==0&&
		get_int(bus,TEST_ROOT "/integer",INT64_MAX),"int64 round trip");
	map=ipcbus_value_map();ipcbus_value_set(map,"leaf",ipcbus_value_int(1));
	check(conf_set(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT "/map",map)==0&&
		conf_get(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT "/map/leaf",&v)<0&&errno==ENOTDIR,
		"a map leaf is distinct from a directory");
	check(conf_set_tree(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT "/directory",map)==0&&get_int(bus,TEST_ROOT "/directory/leaf",1),
		"explicit tree updates create directories");
	ipcbus_value_free(map);
	test_wait_while(events<3)ipcbus_poll(bus,100);
	check(events==3,"successful updates emit matching Changed events");
	check(request(bus,"Count",TEST_ROOT,NULL,NULL,&v)==0&&ipcbus_value_as_int(v,&count)&&count==4,
		"Count returns visible immediate children");
	ipcbus_value_free(v);v=NULL;
	check(conf_list(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT,&v)==0&&ipcbus_value_count(v)==4,"List returns immediate children");
	bool dir=false;
	check(ipcbus_value_as_bool(ipcbus_value_get(v,"map"),&dir)&&!dir&&
		ipcbus_value_as_bool(ipcbus_value_get(v,"directory"),&dir)&&dir,"List reports actual node kinds");
	ipcbus_value_free(v);v=NULL;
	check(request(bus,"Rename",TEST_ROOT "/directory",NULL,TEST_ROOT "/renamed",NULL)==0&&
		get_int(bus,TEST_ROOT "/renamed/leaf",1)&&conf_get(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT "/directory",&v)<0&&errno==ENOENT,
		"Rename moves descendants and removes the old name atomically");
	check(request(bus,"Rename",TEST_ROOT "/renamed",NULL,TEST_ROOT "/renamed/loop",NULL)<0&&errno==EINVAL,
		"Rename rejects cycles");
	check(request(bus,"Rename",TEST_ROOT "/renamed",NULL,TEST_ROOT "/integer",NULL)<0&&errno==EEXIST,
		"Rename refuses an existing destination");
	check(request(bus,"SetDefault",TEST_ROOT "/integer",ipcbus_value_int(4),NULL,NULL)==0&&
		get_int(bus,TEST_ROOT "/integer",INT64_MAX),"SetDefault keeps an existing value");
	check(request(bus,"SetDefault",TEST_ROOT "/default",ipcbus_value_bool(true),NULL,NULL)==0&&
		set_value(bus,TEST_ROOT "/default",ipcbus_value_int(1))<0&&errno==EINVAL,
		"SetDefault declares the type of a new value");
	check(request(bus,"SetDefault","/schema/deep/key",ipcbus_value_int(1),NULL,NULL)==0&&
		set_value(bus,"/schema",ipcbus_value_bool(false))<0&&errno==EINVAL,
		"ancestor replacement cannot discard a deeper schema");
	check(conf_delete(bus,CONF_NAMESPACE_SYSTEM,"/schema")==0,"delete a directory with declared descendants");
	check(request(bus,"GetGroup",TEST_ROOT,NULL,NULL,&v)==0&&ipcbus_value_as_int(v,&count)&&count==1001,
		"GetGroup reads node metadata");
	ipcbus_value_free(v);v=NULL;
	check(request(bus,"GetMode",TEST_ROOT,NULL,NULL,&v)==0&&ipcbus_value_as_int(v,&count)&&count==0750,
		"GetMode reads node metadata");
	ipcbus_value_free(v);v=NULL;
	bool save=false;
	check(request(bus,"GetSave",TEST_ROOT,NULL,NULL,&v)==0&&ipcbus_value_as_bool(v,&save)&&save,
		"GetSave reads the persistence flag");
	ipcbus_value_free(v);v=NULL;
	check(conf_delete(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT "/renamed")==0&&conf_get(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT "/renamed/leaf",&v)<0&&errno==ENOENT,
		"Delete removes a directory and descendants");
	check(set_value(bus,"/apps//bad",ipcbus_value_int(1))<0&&errno==EINVAL,"noncanonical paths fail");
	map=ipcbus_value_map();ipcbus_value_set(map,"bad",ipcbus_value_fd(0));
	check(conf_set_tree(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT,map)<0&&errno==EOPNOTSUPP&&get_int(bus,TEST_ROOT "/integer",INT64_MAX),
		"unsupported batch is rejected without changing the tree");
	ipcbus_value_free(map);
	if(sub>=0)ipcbus_close(sub);
}

static void files(int bus){
	ipcbus_value*v=NULL;
	check(write_file("/tmp/confd-first.conf","merge {\n value = 1\n untouched = 2\n removed = true\n}\n")&&
		conf_load(bus,CONF_NAMESPACE_SYSTEM,"/tmp/confd-first.conf",NULL,true)==0,"simple-init dotted keys and blocks load defaults");
	check(write_file("/tmp/confd-late.yaml","merge:\n  value: 9\n  untouched: 8\n  removed: false\n  new: 10\n")&&
		set_value(bus,"/merge/value",ipcbus_value_int(3))==0&&conf_delete(bus,CONF_NAMESPACE_SYSTEM,"/merge/removed")==0&&
		conf_load(bus,CONF_NAMESPACE_SYSTEM,"/tmp/confd-late.yaml",NULL,false)==0&&get_int(bus,"/merge/value",3)&&
		get_int(bus,"/merge/untouched",8)&&get_int(bus,"/merge/new",10)&&
		conf_get(bus,CONF_NAMESPACE_SYSTEM,"/merge/removed",&v)<0&&errno==ENOENT,
		"late storage load preserves runtime values and deletions while overriding earlier loads");
	check(write_file("/tmp/confd-second.json","{\"merge\":{\"untouched\":11}}")&&
		conf_load(bus,CONF_NAMESPACE_SYSTEM,"/tmp/confd-second.json",NULL,false)==0&&get_int(bus,"/merge/untouched",11),
		"later files override earlier file values");
	check(write_file("/tmp/confd-second.json","{\"merge\":{\"untouched\":\"bad\"}}")&&
		conf_load(bus,CONF_NAMESPACE_SYSTEM,"/tmp/confd-second.json",NULL,false)<0&&errno==EINVAL&&get_int(bus,"/merge/untouched",11),
		"a conflicting load rolls back the complete transaction");
	check(write_file("/tmp/confd-inc.conf","included.value = 0x20\n")&&
		write_file("/tmp/confd-parent.conf","!include confd-inc.conf\nparent = 'ok\\ntext'\n")&&
		conf_load(bus,CONF_NAMESPACE_SYSTEM,"/tmp/confd-parent.conf",NULL,false)==0&&get_int(bus,"/included/value",32)&&
		get_string(bus,"/parent","ok\ntext"),
		"relative includes load simple-init integer and string syntax");
	check(write_file("/tmp/confd-cycle.conf","!include confd-cycle.conf\n")&&
		conf_load(bus,CONF_NAMESPACE_SYSTEM,"/tmp/confd-cycle.conf",NULL,false)<0&&errno==ELOOP,"include cycles are bounded and rejected");
	check(request(bus,"Include","/tmp/confd-inc.conf",NULL,NULL,NULL)==0,
		"Include is an explicit privileged file operation");
	check(conf_save(bus,CONF_NAMESPACE_SYSTEM,NULL,NULL)<0&&errno==EINVAL,"Save requires an explicit path");
	check(set_with_save(bus,"/atomic-save/key",17,ipcbus_value_bool(false))==0&&
		get_int(bus,"/atomic-save/key",17)&&
		set_with_save(bus,"/atomic-save/key",18,ipcbus_value_string("invalid"))<0&&
		errno==EINVAL&&get_int(bus,"/atomic-save/key",17),
		"Set applies the value and save flag together and rejects malformed flags");
	check(set_value(bus,"/transient/key",ipcbus_value_int(22))==0&&
		request(bus,"SetSave","/transient",ipcbus_value_bool(false),NULL,NULL)==0&&
		conf_save(bus,CONF_NAMESPACE_SYSTEM,TEST_STORE,NULL)==0,"explicit Save selects a text path and omits unsaved subtrees");
	confd_store disk={0};
	check(confd_load(&disk,TEST_STORE,NULL,false,false)==0&&
		!(v=confd_get(&disk,"/transient/key",false))&&errno==ENOENT,"save flag applies to descendants");
	ipcbus_value_free(v);v=NULL;
	check(!(v=confd_get(&disk,"/atomic-save/key",false))&&errno==ENOENT,
		"atomic Set marks the new value transient before it can be saved");
	ipcbus_value_free(v);v=NULL;
	check(!(v=confd_get(&disk,"/included/value",false))&&errno==ENOENT,"unchanged include leaves are not flattened into the saved file");
	ipcbus_value_free(v);confd_clear(&disk);
	check(mkdir("/tmp/confd-no-rename.json",0700)==0&&conf_save(bus,CONF_NAMESPACE_SYSTEM,"/tmp/confd-no-rename.json",NULL)<0&&
		get_int(bus,"/merge/value",3),"failed atomic rename preserves live values");
	rmdir("/tmp/confd-no-rename.json");
	const char*paths[]={"first.conf","late.yaml","second.json","inc.conf","parent.conf","cycle.conf"};
	for(size_t i=0;i<sizeof(paths)/sizeof(*paths);i++){
		char path[128];snprintf(path,sizeof(path),"/tmp/confd-%s",paths[i]);unlink(path);
	}
}

static void large_tree(void){
	confd_store s={0},disk={0};
	ipcbus_value*map=ipcbus_value_map(),*v=NULL;
	ipcbus_writer w;
	bool ok=map!=NULL;
	for(unsigned i=0;ok&&i<1100;i++){
		char name[24];snprintf(name,sizeof(name),"key%04u",i);
		ok=ipcbus_value_set(map,name,ipcbus_value_int(i))==0;
	}
	ipcbus_writer_init(&w,NULL,0);
	ok=ok&&!ipcbus_value_write(map,&w)&&confd_set(&s,"/many",ipcbus_view_root(w.buf,w.len,NULL),true)==0;
	if(ok)v=confd_get(&s,"/many",true);
	check(ok&&ipcbus_value_count(v)==1100,"tree supports more than 1024 nodes within its byte budget");
	ipcbus_value_free(v);
	check(ok&&confd_save(&s,"/tmp/confd-many.yaml",NULL)==0&&
		confd_load(&disk,"/tmp/confd-many.yaml",NULL,false,false)==0&&
		confd_lookup(&disk,"/many/key1099",4)!=NULL,"large tree persists with sorted child lookup");
	ipcbus_writer_fini(&w);ipcbus_value_free(map);confd_clear(&s);confd_clear(&disk);unlink("/tmp/confd-many.yaml");
}

static void atomic_set(void){
	confd_store store={0};
	confd_node*node;
	ipcbus_writer writer;
	static char large[CONFD_MAX_VALUE+1];
	int64_t number=0;
	bool ok;
	ipcbus_writer_init(&writer,NULL,0);
	ok=!ipcbus_write_int(&writer,17)&&
		confd_set_save(&store,"/atomic",ipcbus_view_root(writer.buf,writer.len,NULL),false,true)==0;
	ipcbus_writer_fini(&writer);
	memset(large,'a',sizeof(large)-1);
	ipcbus_writer_init(&writer,NULL,0);
	ok=ok&&!ipcbus_write_string(&writer,large)&&
		confd_set_save(&store,"/atomic",ipcbus_view_root(writer.buf,writer.len,NULL),false,false)<0&&
		errno==E2BIG;
	node=confd_lookup(&store,"/atomic",4);
	check(ok&&node&&node->save&&ipcbus_value_as_int(node->value,&number)&&number==17,
		"failed atomic Set retains both the old value and save flag");
	ipcbus_writer_fini(&writer);
	confd_clear(&store);
}

#define ANDROID_DATA "/storage/android-data"
#define ADMIN_STORE "/tmp/confd-admin-switch.json"

static int store_value(confd_store*s,const char*path,ipcbus_value*value,bool tree){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	int r=value&&!ipcbus_value_write(value,&w)?confd_set(s,path,ipcbus_view_root(w.buf,w.len,NULL),tree):-1;
	int saved=errno;
	ipcbus_writer_fini(&w);
	ipcbus_value_free(value);
	errno=saved;
	return r;
}

static bool store_on(confd_store*s,const char*path){
	confd_node*n=confd_lookup(s,path,0);
	bool on=false;
	return n&&n->value&&ipcbus_value_as_bool(n->value,&on)&&on;
}

/* {name:true}, in a map called parent if there is one. */
static ipcbus_value*switch_tree(const char*parent,const char*name){
	ipcbus_value*inner=ipcbus_value_map(),*outer;
	(void)ipcbus_value_set(inner,name,ipcbus_value_bool(true));
	if(!parent)return inner;
	outer=ipcbus_value_map();
	(void)ipcbus_value_set(outer,parent,inner);
	return outer;
}

/* Root alone is not enough for the settings only a full administrator may switch. */
static void admin_switches(void){
	static const char*const names[]={"vhdx-scan","key-handoff","next-os-write"};
	confd_store s={0};
	char path[CONF_PATH_MAX];
	for(size_t i=0;i<sizeof(names)/sizeof(*names);i++){
		snprintf(path,sizeof(path),ANDROID_DATA "/%s",names[i]);
		s.limited=true;errno=0;
		check(store_value(&s,path,ipcbus_value_bool(true),false)<0&&errno==EACCES&&!store_on(&s,path),
			"a caller short of full administrator cannot switch on an Android data setting");
		check(!store_value(&s,path,ipcbus_value_bool(false),false),"writing the default again is no change");
		s.limited=false;
		check(!store_value(&s,path,ipcbus_value_bool(true),false)&&store_on(&s,path),"a full administrator can");
		s.limited=true;errno=0;
		check(store_value(&s,path,ipcbus_value_bool(false),false)<0&&errno==EACCES&&store_on(&s,path),
			"nor can it switch one off");
		errno=0;
		check(confd_delete(&s,path)<0&&errno==EACCES&&store_on(&s,path),"nor delete one");
		s.limited=false;
		check(!store_value(&s,path,ipcbus_value_bool(false),false),"switch it off again");
	}
	s.limited=true;errno=0;
	check(store_value(&s,"/storage",switch_tree("android-data","key-handoff"),true)<0&&errno==EACCES,
		"a tree written to a parent does not get around it");
	check(!store_value(&s,"/other",switch_tree(NULL,"key-handoff"),true),"other paths are not affected");
	s.limited=false;
	check(!confd_delete(&s,"/storage"),"remove the settings");
	s.limited=true;errno=0;
	check(confd_rename(&s,"/other",ANDROID_DATA)<0&&errno==EACCES,"nor does a rename");
	s.limited=false;
	snprintf(path,sizeof(path),ANDROID_DATA "/key-handoff");
	check(!store_value(&s,path,ipcbus_value_bool(true),false)&&!confd_save(&s,ADMIN_STORE,NULL),"save one that is on");
	confd_store loaded={.limited=true};
	errno=0;
	check(confd_load(&loaded,ADMIN_STORE,NULL,false,false)<0&&errno==EACCES&&!store_on(&loaded,path),
		"nor does restoring a file");
	loaded.limited=false;
	check(!confd_load(&loaded,ADMIN_STORE,NULL,false,false)&&store_on(&loaded,path),"esysmgr restores what was saved");
	unlink(ADMIN_STORE);
	confd_clear(&loaded);
	confd_clear(&s);
}

/* The same through the daemon, as root with no admin role: what adb root and a stray service are. */
static void admin_switch_calls(int bus){
	int status=0;
	fflush(stdout);
	pid_t child=fork();
	if(!child){
		char*const argv[]={"/bin/confctl","set",ANDROID_DATA "/key-handoff","true",NULL};
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0,0,0)>=0)execv(argv[0],argv);
		_exit(126);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)&&WEXITSTATUS(status)!=126,
		"confctl of root without the admin role cannot switch on key-handoff");
	ipcbus_value*v=NULL;
	bool on=false;
	if(!conf_get(bus,CONF_NAMESPACE_SYSTEM,ANDROID_DATA "/key-handoff",&v))(void)ipcbus_value_as_bool(v,&on);
	ipcbus_value_free(v);
	check(!on,"and the setting stays off");
}

int main(void){
	ipcbus_value*v=NULL;
	shell_prefs prefs;
	pid_t child;
	client_identity_tests(check);
	namespace_storage_tests(check);
	clear_namespace_dir();
	if(setenv("CONFD_NAMESPACE_DIR",NAMESPACE_DIR,1)<0||mkdir(NAMESPACE_DIR,0700)<0)return 1;
	int bus=ipcbus_create();
	check(bus>=0,"create client bus");
	if(bus<0)return 1;
	unlink(TEST_STORE);child=start_server(bus);
	if(!up)goto done;
	check(conf_get(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell/theme",&v)<0&&errno==ENOENT,"daemon starts empty and loads nothing by itself");
	check(conf_load(bus,CONF_NAMESPACE_SYSTEM,CONFD_DEFAULTS,NULL,true)==0&&
		get_string(bus,"/desktop/shell/theme","dark")&&
		get_int(bus,"/desktop/shell/gesture_sensitivity",1)&&
		get_int(bus,"/desktop/shell/gesture_edge_width_dp",24),
		"explicit core Load reads shipped navigation defaults");
	check(shell_prefs_load(&prefs,NULL)==0&&prefs.theme==SHELL_PREFS_THEME_DARK,"GUI reads default directory");
	prefs.theme=SHELL_PREFS_THEME_LIGHT;
	check(shell_prefs_save(&prefs,NULL)==0&&get_string(bus,"/desktop/shell/theme","light")&&
		access(TEST_STORE,F_OK)<0,"GUI updates memory before storage exists");
	permissions(bus);api(bus);transaction_tests(bus);confd_test_values(bus,check);
	check(conf_namespace_create(bus,BOOT_ITEM_NAMESPACE,0,0,0700,CONF_NAMESPACE_MAX_QUOTA,NULL,0,false)==0,
		"create private boot manager namespace");
	confd_test_boot_items(bus,check);
	confd_test_boot_item_list(bus,check);
	confd_test_boot_item_gui(bus,check);
	files(bus);large_tree();atomic_set();
	admin_switches();admin_switch_calls(bus);
	confd_test_savedstate(check);
	confd_test_savedstate_ipc(bus,check);
	confd_test_namespaces(bus,check);
	{
		static char output[4096];
		char*const create[]={"/bin/confctl","ns","create","test/cli","--parent","system",NULL};
		char*const set[]={"/bin/confctl","--ns","test/cli","set","/key","42",NULL};
		char*const get[]={"/bin/confctl","--json","--ns","test/cli","get","/key",NULL};
		char*const list[]={"/bin/confctl","--json","ns","list",NULL};
		char*const remove[]={"/bin/confctl","ns","delete","test/cli",NULL};
		check(run_capture(create,output,sizeof(output))==0,
			"confctl creates a namespace with a parent");
		check(run_capture(set,output,sizeof(output))==0&&
			run_capture(get,output,sizeof(output))==0&&!strcmp(output,"42\n"),
			"confctl selects a namespace and round trips a value");
		check(run_capture(list,output,sizeof(output))==0&&strstr(output,"test/base"),
			"confctl lists namespace metadata as JSON");
		check(run_capture(remove,output,sizeof(output))==0,
			"confctl deletes a namespace");
	}
	confd_test_secrets(bus,check);
	confd_test_boot_item_restart_prepare(bus,check);
	check(conf_save(bus,CONF_NAMESPACE_SYSTEM,TEST_STORE,NULL)==0,"flush explicit persistent store");
	check(write_file(NAMESPACE_DIR "/namespaces.json.tmp.dead","truncated registry"),
		"leave an interrupted namespace registry temporary behind");
	stop_server(child);child=start_server(bus);
	confd_test_boot_item_restart_verify(bus,check);
	confd_test_namespaces_restart(bus,check);
	confd_test_secrets_restart(bus,check);
	confd_test_secrets_volatile(bus,check);
	check(conf_get(bus,CONF_NAMESPACE_SYSTEM,TEST_ROOT "/integer",&v)<0&&errno==ENOENT,"daemon restart remains empty until Load");
	check(conf_load(bus,CONF_NAMESPACE_SYSTEM,CONFD_DEFAULTS,NULL,true)==0&&conf_load(bus,CONF_NAMESPACE_SYSTEM,TEST_STORE,NULL,false)==0&&
		get_string(bus,"/desktop/shell/theme","light")&&get_int(bus,TEST_ROOT "/integer",INT64_MAX),
		"explicit reload restores text store over defaults after restart");
	check(set_value(bus,"/schema/deep/key",ipcbus_value_bool(false))<0&&errno==EINVAL,
		"deleted descendants retain type declarations through persistence");
	check(request(bus,"GetOwner",TEST_ROOT,NULL,NULL,&v)==0,"GetOwner is available after reload");
	int64_t owner=0;
	check(ipcbus_value_as_int(v,&owner)&&owner==1001,"node ownership survives save and load");
	ipcbus_value_free(v);v=NULL;
	check(write_file(TEST_STORE,"broken")&&conf_load(bus,CONF_NAMESPACE_SYSTEM,TEST_STORE,NULL,false)<0&&
		get_string(bus,"/desktop/shell/theme","light"),"corrupt file fails atomically without destroying live data");
	check(request(bus,"Flush",TEST_STORE,NULL,NULL,NULL)==0,"Flush aliases explicit Save");
done:
	stop_server(child);ipcbus_destroy(bus);unlink(TEST_STORE);clear_namespace_dir();unsetenv("CONFD_NAMESPACE_DIR");
	printf("confd selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
