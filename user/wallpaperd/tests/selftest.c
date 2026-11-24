/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../wallpaperd.h"
#include<gui/wallpaper-client.h>
#include<errno.h>
#include<fcntl.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>

static unsigned failures;
static unsigned events;
static volatile sig_atomic_t child_stopping;

static void child_signal(int signal_number){
	(void)signal_number;child_stopping=1;
}

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;printf("FAIL: %s\n",message);
}

static void on_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	(void)bus;(void)subscription;(void)userdata;
	if(message->type==IPCBUS_MSG_EVENT)events++;
}

static int32_t no_op(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;(void)call;(void)message;(void)userdata;
	return 0;
}

static ipcbus_value*preset_args(const char*id,shell_prefs_wallpaper preset,bool fake_identity){
	ipcbus_value*args=ipcbus_value_map();
	if(!args||ipcbus_value_set(args,"expected_id",ipcbus_value_string(id))<0||
		ipcbus_value_set(args,"preset",ipcbus_value_string(
			shell_prefs_wallpaper_name(preset)
		))<0||
		(fake_identity&&ipcbus_value_set(args,"uid",ipcbus_value_int(0))<0)){
		ipcbus_value_free(args);return NULL;
	}
	return args;
}

static int raw_set_preset(int bus,const char*id,shell_prefs_wallpaper preset,bool fake_identity){
	ipcbus_value*args=preset_args(id,preset,fake_identity);
	ipcbus_result result={.timeout_ms=3000};
	int status;
	if(!args){errno=ENOMEM;return -1;}
	if(ipcbus_call_method(bus,WALLPAPER_BUS_PATH,"SetPreset",args,&result)<0){
		ipcbus_value_free(args);return -1;
	}
	status=result.status;ipcbus_result_release(bus,&result);ipcbus_value_free(args);
	return status;
}

static void storage_negative_tests(wallpaper_store*store,wallpaper_record*seed){
	wallpaper_record candidate=*seed,loaded;
	bool exists;
	int fd;
	strcpy(candidate.id,"fedcba98765432100123456789abcdef");
	for(wallpaper_store_fault fault=WALLPAPER_STORE_FAULT_NO_SPACE;
		fault<=WALLPAPER_STORE_FAULT_DIR_SYNC;fault++){
		int expected=fault==WALLPAPER_STORE_FAULT_NO_SPACE?ENOSPC:EIO;
		wallpaper_store_set_fault(store,fault);
		check(wallpaper_store_commit(store,&candidate)<0&&errno==expected,
			"injected storage sync failures are reported");
		wallpaper_store_set_fault(store,WALLPAPER_STORE_FAULT_NONE);
		check(wallpaper_store_commit(store,seed)==0,
			"an injected failure can be followed by a clean commit");
	}
	check(wallpaper_store_load(store,&loaded,&exists)==0&&exists&&
		!strcmp(loaded.id,seed->id),"failed commits keep the old preset record");
	fd=openat(store->dirfd,"current",O_WRONLY|O_TRUNC|O_CLOEXEC);
	check(fd>=0&&ftruncate(fd,1)==0,"the durable record can be truncated for a negative test");
	if(fd>=0)close(fd);
	check(wallpaper_store_load(store,&loaded,&exists)<0,"a truncated record is rejected");
	check(wallpaper_store_commit(store,seed)==0,"the truncated record can be replaced atomically");
	check(unlinkat(store->dirfd,"current",0)==0&&
		symlinkat("/etc/passwd",store->dirfd,"current")==0,
		"a current symlink can be installed for a negative test");
	check(wallpaper_store_load(store,&loaded,&exists)<0&&errno==ELOOP,
		"a current symlink is rejected without following it");
	check(wallpaper_store_commit(store,seed)==0,"the symlink can be replaced atomically");
}

static void expected_appuid_test(int bus,const char*id){
	gui_wallpaper_state state;
	int root=ipcbus_create();
	(void)bus;
	if(root<0){check(false,"root app fixture creates a bus");return;}
	/* Expected failure until appuid supplies a kernel-stamped caller role. */
	if(gui_wallpaper_read(root,&state)==0)
		puts("EXPECTED_FAILURE ordinary root App State access until appuid");
	else check(errno==EACCES,"root App State access is denied");
	if(gui_wallpaper_watch_events(root,on_event,NULL)>=0)
		puts("EXPECTED_FAILURE ordinary root App Events access until appuid");
	else check(errno==EACCES,"root App Events access is denied");
	if(raw_set_preset(root,id,SHELL_PREFS_WALLPAPER_AUTO,false)>=0)
		puts("EXPECTED_FAILURE ordinary root App SetPreset access until appuid");
	else check(errno==EACCES,"root App SetPreset access is denied");
	(void)ipcbus_destroy(root);
}

static void nonroot_test(const char*id){
	ipcbus_value*args;
	ipcbus_result result={.timeout_ms=3000};
	pid_t child=fork();
	if(child<0){check(false,"non-root fixture forks");return;}
	if(!child){
		int bus,r;
		if(setgid(1000)<0||setuid(1000)<0)_exit(2);
		if((bus=ipcbus_create())<0)_exit(3);
		args=preset_args(id,SHELL_PREFS_WALLPAPER_AUTO,false);
		r=args?ipcbus_call_method(bus,WALLPAPER_BUS_PATH,"SetPreset",args,&result):-1;
		if(args)ipcbus_value_free(args);
		if(r>=0)ipcbus_result_release(bus,&result);
		ipcbus_destroy(bus);
		_exit(r<0&&errno==EACCES?0:1);
	}
	int status;
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	check(WIFEXITED(status)&&WEXITSTATUS(status)==0,
		"a non-root caller cannot set the wallpaper");
}

static int child_start(const char*path,pid_t*pid_out,wallpaper_store_fault fault){
	int ready[2];
	pid_t child;
	if(pipe(ready)<0)return -1;
	if((child=fork())<0){close(ready[0]);close(ready[1]);return -1;}
	if(!child){
		wallpaperd state;
		char ready_byte='R';
		close(ready[0]);
		(void)signal(SIGTERM,child_signal);
		if((state.bus=ipcbus_create())<0||wallpaperd_open(&state,state.bus,path,true)<0)_exit(2);
		wallpaper_store_set_fault(&state.store,fault);
		if(write(ready[1],&ready_byte,1)!=1)_exit(3);
		close(ready[1]);
		if(wallpaperd_run(&state,&child_stopping)<0)_exit(4);
		wallpaperd_close(&state);_exit(0);
	}
	close(ready[1]);
	char ready_byte=0;
	ssize_t got=read(ready[0],&ready_byte,1);
	close(ready[0]);
	if(got!=1){(void)waitpid(child,NULL,0);errno=EIO;return -1;}
	*pid_out=child;return 0;
}

static void child_stop(pid_t child){
	int status;
	if(child<=0)return;
	(void)kill(child,SIGTERM);
	while(waitpid(child,&status,0)<0&&errno==EINTR);
	check(WIFEXITED(status)&&WEXITSTATUS(status)==0,"wallpaperd exits cleanly");
}

int main(void){
	char path[128],path2[128],path3[128],current_path[160],current_path2[160],current_path3[160];
	char parent[128],parent_link[160],parent_leaf[192],parent_fault_dir[160],parent_fault_path[192];
	wallpaper_store store={.dirfd=-1};
	wallpaper_store parent_fault={.dirfd=-1,.fault=WALLPAPER_STORE_FAULT_PARENT_SYNC};
	wallpaper_record seed={.preset=SHELL_PREFS_WALLPAPER_AUTO};
	gui_wallpaper_state current,updated,writer_state;
	pid_t child=0;
	int bus=-1,writer=-1;
	bool changed;
	if(snprintf(path,sizeof(path),"/run/wallpaper-selftest-%ld",(long)getpid())<0||
		snprintf(path2,sizeof(path2),"/run/wallpaper-selftest-empty-%ld",(long)getpid())<0||
		snprintf(path3,sizeof(path3),"/run/wallpaper-selftest-new-%ld",(long)getpid())<0||
		snprintf(parent,sizeof(parent),"/run/wallpaper-selftest-parent-%ld",(long)getpid())<0||
		snprintf(parent_link,sizeof(parent_link),"%s/link",parent)<0||
		snprintf(parent_leaf,sizeof(parent_leaf),"%s/leaf",parent_link)<0||
		snprintf(parent_fault_dir,sizeof(parent_fault_dir),"/run/wallpaper-selftest-parent-fault-%ld",(long)getpid())<0||
		snprintf(parent_fault_path,sizeof(parent_fault_path),"%s/leaf",parent_fault_dir)<0||
		snprintf(current_path,sizeof(current_path),"%s/current",path)<0||
		snprintf(current_path2,sizeof(current_path2),"%s/current",path2)<0||
		snprintf(current_path3,sizeof(current_path3),"%s/current",path3)<0)return 1;
	(void)unlink(current_path);(void)rmdir(path);
	(void)unlink(current_path2);(void)rmdir(path2);
	(void)unlink(current_path3);(void)rmdir(path3);
	(void)unlink(parent_leaf);(void)unlink(parent_link);(void)rmdir(parent);
	(void)unlink(parent_fault_path);(void)rmdir(parent_fault_dir);
	check(mkdir(parent,0700)==0&&symlink("/run",parent_link)==0&&
		wallpaper_store_open(&store,parent_leaf,true)<0&&errno==ELOOP,
		"an intermediate state-directory symlink is rejected");
	wallpaper_store_close(&store);
	(void)unlink(parent_link);(void)rmdir(parent);
	check(wallpaper_store_open(&parent_fault,parent_fault_path,true)<0&&errno==EIO,
		"a newly-created state directory reports parent fsync failure");
	wallpaper_store_close(&parent_fault);
	check(wallpaper_store_open(&store,path,true)==0,"store opens a private directory");
	strcpy(seed.id,"00112233445566778899aabbccddeeff");
	check(wallpaper_store_commit(&store,&seed)==0,"initial preset is durable");
	storage_negative_tests(&store,&seed);
	wallpaper_store_close(&store);
	check(child_start(path,&child,WALLPAPER_STORE_FAULT_NONE)==0,"wallpaperd fixture starts");
	if(child){
		bus=ipcbus_create();
		check(bus>=0&&gui_wallpaper_read(bus,&current)==0,"State exposes the durable preset");
		check(!current.image&&current.preset==SHELL_PREFS_WALLPAPER_AUTO&&
			!strcmp(current.id,seed.id),"State preserves the initial id and preset");
		if(bus>=0){
			int watch=gui_wallpaper_watch_events(bus,on_event,NULL);
			check(watch>=0,"Events channel can be watched");
			ipcbus_value*value=ipcbus_value_string("invalid");
			check(value&&ipcbus_write_property(bus,WALLPAPER_BUS_PATH,"State",value)<0&&
				errno==EACCES,"the read-only State property rejects writes");
			ipcbus_value_free(value);
			value=ipcbus_value_string("invalid");
			int duplicate=ipcbus_create_property(bus,WALLPAPER_BUS_PATH,"State",
				IPCBUS_PROP_READONLY,value,NULL,NULL);
			check(duplicate<0&&errno==EEXIST,"another root bus cannot claim State");
			if(duplicate>=0)ipcbus_close(duplicate);
			ipcbus_value_free(value);
			duplicate=ipcbus_create_channel(bus,WALLPAPER_BUS_PATH,"Events");
			check(duplicate<0&&errno==EEXIST,"another root bus cannot claim Events");
			if(duplicate>=0)ipcbus_close(duplicate);
			duplicate=ipcbus_create_method(bus,WALLPAPER_BUS_PATH,"SetPreset",no_op,NULL);
			check(duplicate<0&&errno==EEXIST,"another root bus cannot claim SetPreset");
			if(duplicate>=0)ipcbus_close(duplicate);
			nonroot_test(current.id);
			expected_appuid_test(bus,current.id);
			check(raw_set_preset(bus,current.id,SHELL_PREFS_WALLPAPER_AURORA,true)==-EINVAL,
				"payload identity fields are rejected");
			ipcbus_value*args=preset_args(current.id,SHELL_PREFS_WALLPAPER_AURORA,false);
			check(args&&ipcbus_call_method_oneway(bus,WALLPAPER_BUS_PATH,"SetPreset",args)==0,
				"a one-way setter is sent for the negative test");
			ipcbus_value_free(args);
			struct timespec delay={.tv_nsec=1000000};
			nanosleep(&delay,NULL);
			check(gui_wallpaper_set_preset(bus,current.id,current.preset,&updated,&changed)==0&&!changed,
				"a one-way setter cannot change State");
			check((writer=ipcbus_create())>=0&&gui_wallpaper_read(writer,&writer_state)==0,
				"a second writer reads the same CAS generation");
			check(gui_wallpaper_set_preset(bus,current.id,SHELL_PREFS_WALLPAPER_AURORA,
				&updated,&changed)==0&&changed,"the first CAS writer commits Aurora");
			current=updated;
			check(gui_wallpaper_set_preset(writer,writer_state.id,SHELL_PREFS_WALLPAPER_DUSK,
				&updated,&changed)<0&&errno==ESTALE,
				"a second writer with a stale id is rejected");
			for(shell_prefs_wallpaper preset=SHELL_PREFS_WALLPAPER_DUSK;
				preset<=SHELL_PREFS_WALLPAPER_SOLID;preset++){
				char old_id[sizeof(current.id)];
				strcpy(old_id,current.id);
				check(gui_wallpaper_set_preset(bus,old_id,preset,&updated,&changed)==0&&changed,
					"a preset setter commits a new id");
				check(updated.preset==preset&&strcmp(updated.id,old_id),"the reply carries the new preset id");
				current=updated;
			}
			check(gui_wallpaper_set_preset(bus,current.id,current.preset,&updated,&changed)==0&&!changed,
				"the same preset is a no-op");
			check(ipcbus_poll(bus,0)>=0,"event delivery can be drained");
			check(events==4U,"one event is published per changed preset");
			check(gui_wallpaper_set_preset(bus,seed.id,SHELL_PREFS_WALLPAPER_AUTO,&updated,&changed)<0&&errno==ESTALE,
				"an old expected id cannot overwrite a newer preset");
			if(writer>=0)ipcbus_destroy(writer);
			writer=-1;
			if(watch>=0)ipcbus_close(watch);
		}
		if(bus>=0)ipcbus_destroy(bus);
		bus=-1;
		child_stop(child);child=0;
		check(child_start(path,&child,WALLPAPER_STORE_FAULT_NONE)==0,"wallpaperd restarts from durable state");
		if(child){
			bus=ipcbus_create();
			check(bus>=0&&gui_wallpaper_read(bus,&current)==0&&
				current.preset==SHELL_PREFS_WALLPAPER_SOLID,
				"the last preset survives a daemon restart");
			if(bus>=0)ipcbus_destroy(bus);
			bus=-1;
			child_stop(child);child=0;
		}
		check(wallpaper_store_open(&store,path,true)==0,"the durable directory reopens after restart");
		int corrupt=openat(store.dirfd,"current",O_WRONLY|O_TRUNC|O_CLOEXEC);
		check(corrupt>=0&&ftruncate(corrupt,1)==0,"the restart fixture can truncate current");
		if(corrupt>=0)close(corrupt);
		wallpaper_store_close(&store);
		check(child_start(path,&child,WALLPAPER_STORE_FAULT_NONE)==0,"wallpaperd starts with a damaged record");
		if(child){
			bus=ipcbus_create();
			check(bus>=0&&gui_wallpaper_read(bus,&current)==0&&
				!current.image&&current.preset==SHELL_PREFS_WALLPAPER_AUTO,
				"a damaged record falls back to auto without crashing");
			check(bus>=0&&gui_wallpaper_set_preset(bus,current.id,
				SHELL_PREFS_WALLPAPER_AUTO,&updated,&changed)==0&&changed,
				"explicitly reselecting auto repairs a damaged record");
			if(bus>=0)ipcbus_destroy(bus);
			bus=-1;
			child_stop(child);child=0;
		}
	}
	if(bus>=0)ipcbus_destroy(bus);
	if(writer>=0)ipcbus_destroy(writer);
	if(child)child_stop(child);
	check(child_start(path2,&child,WALLPAPER_STORE_FAULT_DIR_SYNC)==0,
		"wallpaperd fault fixture starts");
	if(child){
		int fault_bus=ipcbus_create(),fault_status=0;
		pid_t waited=0;
		check(fault_bus>=0&&gui_wallpaper_read(fault_bus,&current)==0,
			"fault fixture exposes its initial state");
		check(fault_bus>=0&&gui_wallpaper_set_preset(fault_bus,current.id,
			SHELL_PREFS_WALLPAPER_AURORA,&updated,&changed)<0&&errno==EIO,
			"post-rename directory fsync failure is reported");
		if(fault_bus>=0)ipcbus_destroy(fault_bus);
		for(unsigned attempt=0;attempt<100U&&!(waited=waitpid(child,&fault_status,WNOHANG));attempt++){
			struct timespec wait={.tv_nsec=1000000};
			nanosleep(&wait,NULL);
		}
		if(!waited){
			check(false,"post-rename fsync failure withdraws the service");
			child_stop(child);
		}else{
			check(WIFEXITED(fault_status)&&WEXITSTATUS(fault_status)==4,
				"failed wallpaper service exits explicitly");
			child=0;
		}
	}
	check(child_start(path3,&child,WALLPAPER_STORE_FAULT_NONE)==0,"wallpaperd creates an initial record when none exists");
	if(child){
		bus=ipcbus_create();
		int fresh_read=bus>=0?gui_wallpaper_read(bus,&current):-1;
		check(bus>=0&&fresh_read==0&&
			!current.image&&current.preset==SHELL_PREFS_WALLPAPER_AUTO,
			"no durable record starts with the auto preset");
		if(fresh_read<0)fprintf(stderr,"wallpaperd selftest: new State read errno=%d\n",errno);
		else if(current.preset!=SHELL_PREFS_WALLPAPER_AUTO||current.image)
			fprintf(stderr,"wallpaperd selftest: new record preset=%d image=%d id=%s\n",
				(int)current.preset,current.image,current.id);
		if(bus>=0)ipcbus_destroy(bus);
		bus=-1;
		child_stop(child);child=0;
	}
	if(bus>=0)ipcbus_destroy(bus);
	if(child)child_stop(child);
	(void)unlink(current_path);(void)rmdir(path);
	(void)unlink(current_path2);(void)rmdir(path2);
	(void)unlink(current_path3);(void)rmdir(path3);
	(void)unlink(parent_fault_path);(void)rmdir(parent_fault_dir);
	if(failures){printf("wallpaperd selftest: %u failures\n",failures);return 1;}
	puts("wallpaperd selftest: all checks passed");return 0;
}
