/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<tests/wait.h>
#include"../secret.h"
#include<portal-notify.h>
#include<crypt.h>
#include<gui/shell-prefs.h>
#include<fcntl.h>
#include<limits.h>
#include<pthread.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/stat.h>
#include<sys/prctl.h>
#include<sys/random.h>
#include<sys/wait.h>
#include<unistd.h>

#define SECRET_DIR "/tmp/confd-secret-test"
#define SECRET_FILE SECRET_DIR "/store"
#define SECRET_KEY SECRET_DIR "/key"
#define SECRET_PATH "/wifi/test/psk"
#define RATE_PATH0 "/wifi/rate0"
#define RATE_PATH1 "/wifi/rate1"
#define RATE_PATH2 "/wifi/rate2"
#define RATE_PATH3 "/wifi/rate3"
#define RATE_PATH4 "/wifi/rate4"

static const char canary[]="confd-secret-canary-7aBz93";
static const char password[]="confd-password-canary-42";
static bool available;
static unsigned notices,monitored;

static bool hash_calls(int bus,unsigned*calls){
	uint64_t storage[128];
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=TEST_WAIT_MS};
	int64_t value;
	bool ok=false;
	ipcbus_writer_init(&writer,storage,sizeof(storage));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,"/hash-calls");
	ipcbus_write_map_end(&writer);
	if(writer.error)goto done;
	int call=ipcbus_call_method_writer(bus,CONF_SECRET_BUS_PATH,"Status",&writer,&reply);
	if(call<0)goto done;
	if(reply.status<0)goto release;
	if(ipcbus_view_int(reply.value,&value)&&value>=0&&value<=UINT_MAX){
		*calls=(unsigned)value;ok=true;
	}
release:
	ipcbus_result_release(bus,&reply);
done:
	ipcbus_writer_fini(&writer);
	return ok;
}

static bool global_attempt_outcome(int bus,uid_t uid,int outcome,int*error){
	uint64_t storage[128];
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=TEST_WAIT_MS};
	int64_t value=0;
	bool ok=false;
	ipcbus_writer_init(&writer,storage,sizeof(storage));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");
	ipcbus_write_string(&writer,"/test-global-attempt");
	ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,uid);
	ipcbus_write_key(&writer,"outcome");ipcbus_write_int(&writer,outcome);
	ipcbus_write_map_end(&writer);
	if(writer.error)goto done;
	int call=ipcbus_call_method_writer(bus,CONF_SECRET_BUS_PATH,"Status",
		&writer,&reply);
	if(call<0)goto done;
	if(reply.status<0)goto release;
	ok=ipcbus_view_int(reply.value,&value);
	if(ok){
		ok=!value;
		*error=ok?0:(int)-value;
	}
release:
	ipcbus_result_release(bus,&reply);
done:
	ipcbus_writer_fini(&writer);
	return ok;
}

static bool global_attempt(int bus,uid_t uid,int*error){
	return global_attempt_outcome(bus,uid,1,error);
}

static bool test_status(int bus,const char*path,int64_t*value){
	uint64_t storage[128];
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=TEST_WAIT_MS};
	bool ok=false;
	ipcbus_writer_init(&writer,storage,sizeof(storage));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"path");ipcbus_write_string(&writer,path);
	ipcbus_write_map_end(&writer);
	if(writer.error)goto done;
	int call=ipcbus_call_method_writer(bus,CONF_SECRET_BUS_PATH,"Status",
		&writer,&reply);
	if(call<0)goto done;
	if(reply.status<0)goto release;
	ok=ipcbus_view_int(reply.value,value);
release:
	ipcbus_result_release(bus,&reply);
done:
	ipcbus_writer_fini(&writer);
	return ok;
}

static bool get(int bus,const char*path,const char*wanted){
	conf_secret_buffer buffer={0};
	bool ok=conf_secret_get(bus,path,&buffer)==0&&buffer.size==strlen(wanted)&&!memcmp(buffer.data,wanted,buffer.size);
	conf_secret_free(&buffer);return ok&&!buffer.data&&!buffer.size;
}

static bool dump_denied(const char*path,off_t address){
	uint64_t memory=0;
	int fd=open(path,O_RDONLY),r,saved;
	if(fd<0)return errno==EACCES;
	if(address&&lseek(fd,address,SEEK_SET)<0){close(fd);return false;}
	r=read(fd,&memory,sizeof(memory));saved=errno;close(fd);
	return r<0&&saved==EACCES;
}

static void dump_debug(const char*where,int a,int b,int c,int d){
	char line[192];
	int n=snprintf(line,sizeof(line),"confd selftest: %s %d %d %d %d\n",where,a,b,c,d);
	if(n>0)(void)write(STDOUT_FILENO,line,(size_t)(n<(int)sizeof(line)?n:(int)sizeof(line)-1));
}

// task objects appear asynchronously after fork; Self publishes the caller's
static bool task_published(void){
	int bus=ipcbus_create();
	ipcbus_result result={0};
	if(bus<0)return false;
	bool ok=ipcbus_call_method(bus,"/kernel/task","Self",NULL,&result)>=0&&result.status>=0;
	ipcbus_result_release(bus,&result);ipcbus_destroy(bus);
	return ok;
}

static bool dump_guarded(void){
	uint64_t memory=0;
	if(!task_published()){
		dump_debug("dump-publish",errno,0,0,0);
		return false;
	}
	pid_t target=getpid(),child=fork();
	int status=0;
	if(!child){
		struct __user_cap_header_struct header={_LINUX_CAPABILITY_VERSION_3,0};
		struct __user_cap_data_struct caps[2]={{0}};
		char path[64];
		if(capset(&header,caps)){
			dump_debug("dump-capset",errno,0,0,0);
			_exit(1);
		}
		snprintf(path,sizeof(path),"/proc/%d/mem",(int)target);
		if(!dump_denied(path,(off_t)(uintptr_t)&memory)){
			dump_debug("dump-mem",errno,0,0,0);
			_exit(2);
		}
		snprintf(path,sizeof(path),"/kernel/task/%d",(int)target);
		int bus=ipcbus_create();
		ipcbus_result result={0};
		int status=bus>=0?ipcbus_read_property(bus,path,"Registers",&result):-1;
		int error=status<0?errno:-result.status;
		if(bus>=0){ipcbus_result_release(bus,&result);ipcbus_destroy(bus);}
		if(!(status<0&&(error==EACCES||error==EBUSY))){
			dump_debug("dump-task",status,error,0,0);
			_exit(3);
		}
		_exit(0);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

typedef struct dump_test{
	int input;
	bool ok;
}dump_test;

typedef struct tag_flood{
	unsigned accepted;
	int error;
	bool matched;
}tag_flood;

static void*fork_dump_test(void*userdata){
	dump_test*t=userdata;
	char go;
	int status=0;
	pid_t child;
	if(read(t->input,&go,1)!=1)return NULL;
	child=fork();
	if(!child){
		int dumpable=prctl(PR_GET_DUMPABLE,0UL,0UL,0UL,0UL);
		int guarded=dumpable==0?dump_guarded():0;
		if(dumpable!=0||!guarded)dump_debug("fork-dump",dumpable,guarded,0,0);
		_exit(dumpable==0&&guarded?0:1);
	}
	t->ok=child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
	return NULL;
}

static bool fork_dump_inherited_inner(int bus){
	int fds[2],error=0;
	pthread_t worker;
	dump_test t={0};
	if(pipe(fds)<0)return false;
	t.input=fds[0];
	int r=prctl(PR_SET_DUMPABLE,1UL,0UL,0UL,0UL)<0?-1:pthread_create(&worker,NULL,fork_dump_test,&t);
	bool protected=conf_secret_status(bus,&error)==0;
	if(!r)(void)write(fds[1],"x",1);
	close(fds[1]);
	if(!r)pthread_join(worker,NULL);
	close(fds[0]);
	if(!r&&protected&&t.ok)return true;
	dump_debug("fork-inherited",r,protected,error,t.ok);
	return false;
}

static bool fork_dump_inherited(int bus){
	(void)bus;
	int status;
	pid_t child=fork();
	if(!child){
		if(prctl(PR_AUX_SET_EXEC_ROLE,AUX_ROLE_NONE,0UL,0UL,0UL))_exit(1);
		int client=ipcbus_create();
		bool good=client>=0&&fork_dump_inherited_inner(client);
		if(client>=0)ipcbus_destroy(client);
		_exit(good?0:2);
	}
	return child>0&&waitpid(child,&status,0)==child&&
		WIFEXITED(status)&&!WEXITSTATUS(status);
}

static void event(int bus,int handle,const ipcbus_message*m,void*userdata){
	(void)bus,(void)handle,(void)userdata;
	if(m->type==IPCBUS_MSG_EVENT)notices++;
}

static void monitor(int bus,int handle,const ipcbus_message*m,void*userdata){
	(void)bus,(void)handle,(void)userdata;
	if(m->type==IPCBUS_MSG_CALL||m->type==IPCBUS_MSG_REPLY)monitored++;
}

static bool peer(uid_t uid,gid_t gid,unsigned test){
	pid_t child=fork();
	int status=0;
	if(!child){
		conf_secret_buffer buffer={0};
		bool match;
		int bus;
		if(setgid(gid)<0||setuid(uid)<0||(bus=ipcbus_create())<0)_exit(1);
		if(test==0){
			if(!get(bus,"/test/owned",canary))_exit(2);
			if(conf_secret_set(bus,"/test/owned",CONF_SECRET_OPAQUE,canary,strlen(canary))<0)_exit(3);
		}else if(test==1){
			if(!get(bus,"/test/group",canary))_exit(4);
		}else if(test==2){
			if(!get(bus,SECRET_PATH,canary))_exit(5);
			if(conf_secret_get(bus,"/users/test/password",&buffer)>=0||errno!=EACCES)_exit(6);
			if(conf_secret_verify(bus,"/users/test/password","test",password,&match)<0||!match)_exit(7);
		}else{
			if(conf_secret_get(bus,SECRET_PATH,&buffer)>=0||errno!=EACCES)_exit(8);
		}
		if(conf_secret_set(bus,SECRET_PATH,CONF_SECRET_OPAQUE,"x",1)>=0||errno!=EACCES)_exit(9);
		if(conf_secret_open(bus,SECRET_FILE,SECRET_KEY,false)>=0||errno!=EACCES)_exit(10);
		if(conf_secret_access(bus,SECRET_PATH,uid,gid,0666,NULL,0)>=0||errno!=EACCES)_exit(11);
		ipcbus_destroy(bus);_exit(0);
	}
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static bool flood_tags(uid_t uid,gid_t gid,const char*path,unsigned first,
	unsigned repeat,unsigned count,unsigned*accepted,int*error){
	int pipefd[2],status=0;
	tag_flood result={0};
	pid_t child;
	if(pipe(pipefd)<0)return false;
	fflush(stdout);child=fork();
	if(child<0){close(pipefd[0]);close(pipefd[1]);return false;}
	if(!child){
		int bus;
		close(pipefd[0]);
		if(setgid(gid)<0||setuid(uid)<0||(bus=ipcbus_create())<0){
			result.error=errno;
			goto done;
		}
		for(unsigned i=0;i<count;i++){
			char tag[32];
			bool match=false;
			snprintf(tag,sizeof(tag),"tag-%u",first+i/repeat);
			if(conf_secret_verify(bus,path,tag,"wrong",&match)<0){
				result.error=errno;break;
			}
			if(match){result.matched=true;break;}
			result.accepted++;
		}
		ipcbus_destroy(bus);
done:
		_exit(write(pipefd[1],&result,sizeof(result))==sizeof(result)?0:2);
	}
	close(pipefd[1]);
	size_t used=0;
	while(used<sizeof(result)){
		ssize_t got=read(pipefd[0],(char*)&result+used,sizeof(result)-used);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)break;
		used+=(size_t)got;
	}
	close(pipefd[0]);
	*accepted=result.accepted;*error=result.error;
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status)&&used==sizeof(result)&&!result.matched;
}

void confd_test_secrets(int bus,void(*check)(bool,const char*)){
	ipcbus_value*v=NULL;
	conf_secret_buffer buffer={0};
	int error=0,sub=-1,mon=-1;
	struct stat st;
	bool match=false;
	check(conf_secret_status(bus,&error)==0&&error==ENOKEY,"secret namespace starts explicitly locked");
	bool hidden=prctl(PR_GET_DUMPABLE,0UL,0UL,0UL,0UL)==0&&
		dump_guarded();
	check(hidden,"secret helpers prevent process memory and register dumps");
	check(fork_dump_inherited(bus),"fork from an existing thread inherits the process dump restriction");
	mkdir(SECRET_DIR,0700);unlink(SECRET_FILE);unlink(SECRET_KEY);
	check(conf_secret_open(bus,SECRET_FILE,SECRET_KEY,false)<0&&errno==ENOENT&&
		conf_secret_status(bus,&error)==0&&error==ENOENT,"missing secret key leaves an explicit failure state");
	check(conf_secret_get(bus,SECRET_PATH,&buffer)<0&&errno==ENOENT&&!buffer.data,
		"closed secret store never falls back to ordinary configuration");
	sub=conf_watch(bus,CONF_NAMESPACE_SYSTEM,event,NULL);mon=ipcbus_monitor(bus,CONF_SECRET_BUS_PATH,monitor,NULL);
	(void)conf_secret_set(bus,SECRET_PATH,CONF_SECRET_OPAQUE,canary,strlen(canary));
	ipcbus_poll(bus,0);
	check(sub>=0&&mon>=0&&!notices&&!monitored,"failed secret requests leak no notifications or monitor copies");
	if(sub>=0)ipcbus_close(sub);
	if(mon>=0)ipcbus_close(mon);
	available=conf_secret_open(bus,SECRET_FILE,SECRET_KEY,true)==0;
	if(!available){
		int reason=errno;
		check((reason==EAFNOSUPPORT||reason==EPROTONOSUPPORT||reason==ENOENT||reason==ENOTSUP)&&
			conf_secret_status(bus,&error)==0&&error==reason&&access(SECRET_KEY,F_OK)<0&&access(SECRET_FILE,F_OK)<0,
			"missing AF_ALG fails closed without provisioning plaintext or a key");
		printf("confd selftest: SKIP secret ACL, verify and persistence: AF_ALG unavailable (%d)\n",reason);
		ipcbus_value*legacy=ipcbus_value_string("9be3e0a3");
		shell_prefs prefs;
		bool pending=false;
		check(conf_set(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell/lock_pin_hash",legacy)<0&&
			conf_secret_migration_pending(bus,&pending)==0&&pending&&
			shell_prefs_load(&prefs,NULL)==0&&prefs.lock_enabled&&!strcmp(prefs.lock_pin_hash,"stored"),
			"failed credential migration keeps the desktop locked and publishes no hash");
		ipcbus_value_free(legacy);
		return;
	}
	sub=conf_watch(bus,CONF_NAMESPACE_SYSTEM,event,NULL);mon=ipcbus_monitor(bus,CONF_SECRET_BUS_PATH,monitor,NULL);
	check(sub>=0&&mon>=0,"observe ordinary changes and secret bus monitoring");
	check(conf_secret_set(bus,SECRET_PATH,CONF_SECRET_OPAQUE,canary,strlen(canary))==0&&get(bus,SECRET_PATH,canary),
		"opaque secrets round trip through the wiping client buffer");
	check(conf_secret_set(bus,"/test/owned",CONF_SECRET_OPAQUE,canary,strlen(canary))==0&&
		conf_secret_access(bus,"/test/owned",1001,1001,0600,NULL,0)==0&&
		conf_secret_set(bus,"/test/group",CONF_SECRET_OPAQUE,canary,strlen(canary))==0&&
		conf_secret_access(bus,"/test/group",0,1002,0640,NULL,0)==0,"provision owner and group ACLs");
	uid_t reader=1003;
	check(conf_secret_set(bus,"/users/test/password",CONF_SECRET_PASSWORD,password,strlen(password))==0&&
		conf_secret_access(bus,SECRET_PATH,0,0,0600,&reader,1)==0&&
		conf_secret_access(bus,"/users/test/password",0,0,0600,&reader,1)==0,"provision password and per-entry readers");
	check(peer(1001,1001,0),"actual owner peer reads and writes its entry");
	check(peer(1004,1002,1),"actual group peer reads its permitted entry");
	check(peer(1003,1003,2),"named reader can read opaque and verify passwords without reading hashes");
	check(peer(1005,1005,3),"unlisted peer cannot claim root credentials or change ACLs");
	check(conf_get(bus,CONF_NAMESPACE_SYSTEM,SECRET_PATH,&v)<0&&errno==ENOENT&&conf_list(bus,CONF_NAMESPACE_SYSTEM,"/",&v)==0&&
		!ipcbus_value_get(v,"wifi"),"ordinary Get and List cannot reach secrets");
	ipcbus_value_free(v);v=NULL;
	check(conf_export(bus,CONF_NAMESPACE_SYSTEM,"/","json",&v)==0&&!strstr(ipcbus_value_as_string(v,NULL),canary)&&
		!strstr(ipcbus_value_as_string(v,NULL),password),"ordinary dump and export omit secret values");
	ipcbus_value_free(v);v=NULL;
	ipcbus_result listing={0};
	check(ipcbus_list(bus,CONF_SECRET_BUS_PATH,&listing)==0&&
		!memmem(listing.value.at,ipcbus_view_size(listing.value),canary,strlen(canary)),"bus Show metadata contains no secret values");
	ipcbus_result_release(bus,&listing);
	ipcbus_poll(bus,0);
	check(!notices&&!monitored,"secret operations emit no ordinary notifications or monitor copies");
	if(sub>=0)ipcbus_close(sub);
	if(mon>=0)ipcbus_close(mon);
	check(conf_secret_verify(bus,"/users/test/password","test",password,&match)==0&&match&&
		conf_secret_verify(bus,"/users/test/password","test","wrong",&match)==0&&!match,"right and wrong passwords return only booleans");
	for(unsigned i=1;i<5;i++)(void)conf_secret_verify(bus,"/users/test/password","test","wrong",&match);
	check(conf_secret_verify(bus,"/users/test/password","test",password,&match)<0&&errno==EAGAIN&&!match,
		"verification rate limit survives new peer connections");
	static const char*const rate_paths[]={RATE_PATH0,RATE_PATH1,RATE_PATH2,RATE_PATH3,RATE_PATH4};
	static const char*const evict_paths[]={
		"/wifi/evict0","/wifi/evict1","/wifi/evict2","/wifi/evict3","/wifi/evict4",
		"/wifi/evict5","/wifi/evict6","/wifi/evict7","/wifi/evict8",
	};
	uid_t flood_reader=1006;
	bool provisioned=true;
	for(size_t i=0;i<sizeof(rate_paths)/sizeof(*rate_paths);i++)
		provisioned=provisioned&&conf_secret_set(bus,rate_paths[i],CONF_SECRET_PASSWORD,
			password,strlen(password))==0&&
			conf_secret_access(bus,rate_paths[i],0,0,0600,&flood_reader,1)==0;
	check(provisioned,"provision secrets for multi-uid verification limits");
	bool evict_provisioned=true;
	for(size_t i=0;i<sizeof(evict_paths)/sizeof(*evict_paths);i++)
		evict_provisioned=evict_provisioned&&
			conf_secret_set(bus,evict_paths[i],CONF_SECRET_PASSWORD,
				password,strlen(password))==0&&
			conf_secret_access(bus,evict_paths[i],0,0,0644,NULL,0)==0;
	check(evict_provisioned,"provision secrets for rate-slot eviction tests");
	unsigned accepted=0;
	int limit_error=0;
	bool flooded=false;
	flooded=flood_tags(1006,1006,RATE_PATH0,0,CONFD_SECRET_TAG_ATTEMPTS,64,
		&accepted,&limit_error);
	if(!flooded||accepted!=CONFD_SECRET_PATH_ATTEMPTS||limit_error!=EAGAIN)
		printf("confd selftest: tag flood accepted %u error %d\n",accepted,limit_error);
	check(flooded&&accepted==CONFD_SECRET_PATH_ATTEMPTS&&limit_error==EAGAIN,
		"rotating tags stops at the per-caller path limit");
	for(unsigned i=0;i<CONFD_SECRET_TAG_ATTEMPTS;i++)
		(void)conf_secret_verify(bus,RATE_PATH1,"victim","wrong",&match);
	flooded=flood_tags(1006,1006,RATE_PATH1,0,CONFD_SECRET_TAG_ATTEMPTS,64,
		&accepted,&limit_error);
	check(flooded&&accepted==CONFD_SECRET_PATH_ATTEMPTS&&limit_error==EAGAIN&&
		conf_secret_verify(bus,RATE_PATH1,"victim","wrong",&match)<0&&errno==EAGAIN,
		"tag spraying cannot replace another caller's lockout state");
	for(size_t i=2;i<4;i++){
		flooded=flood_tags(1006,1006,rate_paths[i],0,CONFD_SECRET_TAG_ATTEMPTS,64,
			&accepted,&limit_error);
		check(flooded&&accepted==0&&limit_error==EAGAIN,
			i==2?"a caller's verification slots are bounded":
			"a caller cannot reset its verification slot cap with another path");
	}
	flooded=flood_tags(1006,1006,RATE_PATH4,0,1,1,&accepted,&limit_error);
	check(flooded&&accepted==0&&limit_error==EAGAIN,
		"the per-caller flood share cannot be reset with a fresh path");
	bool root_match=false;
	int root=conf_secret_verify(bus,RATE_PATH0,"sshd",password,&root_match);
	check(root==0&&root_match,"another caller verifies after an unprivileged flood");
	check(conf_secret_set(bus,"/desktop/lock-pin",CONF_SECRET_PASSWORD,"1234",4)==0,
		"provision the PIN secret during the verification flood");
	bool pin_match=false;
	int pin=conf_secret_verify(bus,"/desktop/lock-pin","pin","1234",&pin_match);
	check(pin==0&&pin_match,"PIN verification survives an unprivileged flood");
	check(conf_secret_delete(bus,"/desktop/lock-pin")==0,"remove the flood-test PIN secret");
	flooded=flood_tags(1007,1007,evict_paths[0],0,CONFD_SECRET_TAG_ATTEMPTS,
		64,
		&accepted,&limit_error);
	check(flooded&&accepted==CONFD_SECRET_PATH_ATTEMPTS&&limit_error==EAGAIN,
		"a path reaches its aggregate verification limit");
	unsigned rotated=0;
	bool closed=false;
	for(size_t i=1;i<sizeof(evict_paths)/sizeof(*evict_paths);i++){
		flooded=flood_tags(1007,1007,evict_paths[i],0,1,1,&accepted,&limit_error);
		if(!flooded)break;
		rotated+=accepted;
		if(limit_error==EAGAIN)closed=true;
	}
	check(rotated==4&&closed,"a caller cannot rotate paths to free a locked entry");
	flooded=flood_tags(1007,1007,evict_paths[0],0,1,1,&accepted,&limit_error);
	check(flooded&&accepted==0&&limit_error==EAGAIN,
		"a locked path stays locked after rotating other paths");
	flooded=flood_tags(1008,1008,evict_paths[0],0,CONFD_SECRET_TAG_ATTEMPTS,
		CONFD_SECRET_TAG_ATTEMPTS,
		&accepted,&limit_error);
	check(flooded&&accepted==CONFD_SECRET_TAG_ATTEMPTS&&!limit_error,
		"a tag reaches its verification limit");
	flooded=flood_tags(1008,1008,evict_paths[0],1,1,CONFD_SECRET_UID_SLOTS,
		&accepted,&limit_error);
	check(flooded&&accepted==CONFD_SECRET_UID_SLOTS-1&&limit_error==EAGAIN,
		"a caller cannot rotate tags to free a locked entry");
	flooded=flood_tags(1008,1008,evict_paths[0],0,1,1,&accepted,&limit_error);
	check(flooded&&accepted==0&&limit_error==EAGAIN,
		"a locked tag stays locked after rotating other tags");
	struct crypt_data hash_data={0};
	bool hash_ready=false;
	if(crypt_r("slow-password","$6$rounds=1000$abcdefgh$",&hash_data)){
		size_t length=strlen(hash_data.output);
		hash_ready=conf_secret_set(bus,"/wifi/slow",CONF_SECRET_HASH,
			hash_data.output,length)==0&&
			conf_secret_access(bus,"/wifi/slow",0,0,0644,NULL,0)==0;
	}
	explicit_bzero(&hash_data,sizeof(hash_data));
	check(hash_ready,"provision a hash for the slot-exhaustion test");
	if(hash_ready){
		unsigned hashes=0;
		bool counted=hash_calls(bus,&hashes);
		flooded=flood_tags(1009,1009,"/wifi/slow",0,1,CONFD_SECRET_UID_SLOTS,
			&accepted,&limit_error);
		unsigned filled=0;
		counted=counted&&hash_calls(bus,&filled);
		check(flooded&&accepted==CONFD_SECRET_UID_SLOTS&&!limit_error&&
			counted&&filled==hashes+CONFD_SECRET_UID_SLOTS,
			"a caller fills its verification slots");
		hashes=filled;
		flooded=flood_tags(1009,1009,"/wifi/slow",CONFD_SECRET_UID_SLOTS,1,6,
			&accepted,&limit_error);
		unsigned probed=0;
		counted=hash_calls(bus,&probed);
		check(flooded&&accepted==0&&limit_error==EAGAIN&&
			counted&&probed==hashes,
			"a caller without a free slot is rejected before hashing");
	}
	bool flood_table_filled=true;
	int64_t reset_value=-1;
	check(test_status(bus,"/test-reset-rates",&reset_value)&&!reset_value,
		"reset the per-caller flood state");
	for(unsigned i=0;i<32;i++){
		flooded=flood_tags(2000+i,2000+i,evict_paths[0],0,1,1,
			&accepted,&limit_error);
		flood_table_filled=flood_table_filled&&flooded&&accepted==1&&!limit_error;
	}
	check(flood_table_filled,"each caller gets its own verification flood budget");
	flooded=flood_tags(3000,3000,evict_paths[0],0,1,1,&accepted,&limit_error);
	check(flooded&&accepted==1&&!limit_error,
		"a new caller is not blocked by other callers' flood entries");
	int64_t test_value=-1;
	bool reset=test_status(bus,"/test-root-fill",&test_value)&&!test_value;
	check(reset,"inject a full active root fallback table");
	int root_verify=conf_secret_verify(bus,evict_paths[0],"root",password,
		&root_match);
	int64_t reuse_slots=-1,victim_rate=-1,victim_path=-1;
	int64_t reserved_rate=-1,reserved_path=-1;
	bool root_state=test_status(bus,"/test-root-reuse-slots",&reuse_slots)&&
		test_status(bus,"/test-root-victim-rate",&victim_rate)&&
		test_status(bus,"/test-root-victim-path",&victim_path)&&
		test_status(bus,"/test-root-reserved-rate",&reserved_rate)&&
		test_status(bus,"/test-root-reserved-path",&reserved_path);
	check(root_verify==0&&root_match&&root_state&&reuse_slots>=2,
		"root verification uses both zero-attempt reuse slots");
	check(victim_rate==1&&victim_path==1&&reserved_rate==1&&reserved_path==1,
		"root verification never clears active caller attempts");
	reset=test_status(bus,"/test-reset-rates",&test_value)&&!test_value;
	check(reset,"reset the global verification window");
	bool global_full=true;
	for(unsigned i=0;i<CONFD_SECRET_FLOOD_ATTEMPTS;i++){
		uid_t uid=5000U+(i&1U);
		bool attempted=global_attempt(bus,uid,&limit_error);
		if(!global_full||!attempted||limit_error)
			printf("confd selftest: global attempt %u accepted=%u error=%d\n",
				i,attempted,limit_error);
		global_full=global_full&&attempted&&!limit_error;
	}
	int64_t flood_attempts=-1;
	check(global_full&&test_status(bus,"/test-flood-attempts",&flood_attempts)&&
		flood_attempts==CONFD_SECRET_FLOOD_ATTEMPTS,
		"the shared flood budget reaches its exact bound");
	bool exhausted=global_attempt(bus,5000,&limit_error);
	check(!exhausted&&limit_error==EAGAIN,
		"an exhausted caller remains blocked after the shared budget fills");
	unsigned fresh_hashes_before=0,fresh_hashes_after=0;
	bool fresh_counted=hash_calls(bus,&fresh_hashes_before);
	bool fresh_blocked=true;
	for(uid_t uid=5128;uid<5132;uid++){
		flooded=flood_tags(uid,uid,evict_paths[0],0,1,1,
			&accepted,&limit_error);
		fresh_blocked=fresh_blocked&&flooded&&accepted==0&&
			limit_error==EAGAIN;
	}
	fresh_counted=fresh_counted&&hash_calls(bus,&fresh_hashes_after);
	check(fresh_blocked,
		"every fresh caller is blocked after the shared budget fills");
	check(fresh_counted&&fresh_hashes_before==fresh_hashes_after,
		"fresh callers blocked by the shared budget are rejected before hashing");
	check(test_status(bus,"/test-flood-attempts",&flood_attempts)&&
		flood_attempts==CONFD_SECRET_FLOOD_ATTEMPTS,
		"rejected fresh callers do not extend the shared budget");
	root_verify=conf_secret_verify(bus,evict_paths[0],"root",password,
		&root_match);
	check(root_verify==0&&root_match,
		"the global flood limit does not deny root verification");
	check(test_status(bus,"/test-flood-attempts",&flood_attempts)&&
		flood_attempts==CONFD_SECRET_FLOOD_ATTEMPTS,
		"root verification does not consume the ordinary flood budget");
	int64_t shared_table=-1;
	check(test_status(bus,"/test-fill-shared",&shared_table)&&!shared_table,
		"fill the shared verification tables with active callers");
	bool reserved=global_attempt_outcome(bus,6500,0,&limit_error);
	check(reserved&&!limit_error,
		"a fresh caller gets a reserved slot after the tables fill");
	for(uid_t uid=6501;uid<6509;uid++)
		(void)global_attempt_outcome(bus,uid,0,&limit_error);
	unsigned hashes_before=0,hashes_after=0;
	bool counted=hash_calls(bus,&hashes_before);
	flooded=flood_tags(6600,6600,evict_paths[0],0,1,1,&accepted,&limit_error);
	counted=counted&&hash_calls(bus,&hashes_after);
	check(flooded&&accepted==0&&limit_error==EAGAIN&&counted&&
		hashes_after==hashes_before,
		"a caller without a slot is rejected before hashing");
	root_verify=conf_secret_verify(bus,evict_paths[0],"root",password,
		&root_match);
	check(root_verify==0&&root_match,
		"root verification survives a full shared table");
	reset=test_status(bus,"/test-reset-rates",&test_value)&&!test_value;
	check(reset,"reset the full-table verification state");
	check(stat(SECRET_FILE,&st)==0&&(st.st_mode&0777)==0600&&stat(SECRET_KEY,&st)==0&&(st.st_mode&0777)==0600,
		"secret store and separate key have private modes");
	void*file=NULL;
	size_t size=0;
	check(confd_secret_read(SECRET_FILE,&file,&size)==0&&!memmem(file,size,canary,strlen(canary))&&
		!memmem(file,size,password,strlen(password)),"persistent file contains no plaintext test secrets");
	if(file){
		((unsigned char*)file)[size-1]^=1;
		check(confd_secret_write(SECRET_FILE,file,size,false)==0&&
			conf_secret_open(bus,SECRET_FILE,SECRET_KEY,false)<0&&errno==EBADMSG&&
			conf_secret_get(bus,SECRET_PATH,&buffer)<0,"tampered store locks the secret namespace");
		((unsigned char*)file)[size-1]^=1;
		check(confd_secret_write(SECRET_FILE,file,size-1,false)==0&&
			conf_secret_open(bus,SECRET_FILE,SECRET_KEY,false)<0&&errno==EBADMSG,"truncated store rejected");
		check(confd_secret_write(SECRET_FILE,file,size,false)==0&&
			conf_secret_open(bus,SECRET_FILE,SECRET_KEY,false)==0&&get(bus,SECRET_PATH,canary),"intact authenticated store can be reopened");
		explicit_bzero(file,size);free(file);
	}
}

void confd_test_secrets_restart(int bus,void(*check)(bool,const char*)){
	if(available){
		conf_secret_buffer buffer={0};
		check(conf_secret_open(bus,SECRET_FILE,SECRET_KEY,false)==0&&get(bus,SECRET_PATH,canary),
			"encrypted secrets and ACLs survive a daemon restart");
		check(rename(SECRET_KEY,SECRET_KEY ".away")==0&&
			conf_secret_get(bus,SECRET_PATH,&buffer)<0&&errno==ENOENT&&
			rename(SECRET_KEY ".away",SECRET_KEY)==0,"removing the device key disables secret reads");
	}
	unlink(SECRET_FILE);unlink(SECRET_KEY);rmdir(SECRET_DIR);
}

#define VOLATILE_DIR "/tmp/confd-volatile-test"
#define VOLATILE_FILE VOLATILE_DIR "/run-store"
#define VOLATILE_KEY VOLATILE_DIR "/run-key"
#define PERSIST_FILE VOLATILE_DIR "/store"
#define PERSIST_KEY VOLATILE_DIR "/key"
#define FRESH_FILE VOLATILE_DIR "/fresh-store"
#define FRESH_KEY VOLATILE_DIR "/fresh-key"

static bool volatile_property(int bus,bool*value){
	ipcbus_result result={0};
	bool ok=ipcbus_read_property(bus,CONF_SECRET_BUS_PATH,CONF_SECRET_VOLATILE,&result)==0&&
		ipcbus_view_bool(result.value,value);
	ipcbus_result_release(bus,&result);
	return ok;
}

static bool error_property(int bus,int expected){
	ipcbus_result result={0};
	int64_t error=-1;
	bool ok=ipcbus_read_property(bus,CONF_SECRET_BUS_PATH,CONF_SECRET_ERROR,&result)==0&&
		ipcbus_view_int(result.value,&error);
	ipcbus_result_release(bus,&result);
	return ok&&error==expected;
}

static bool set_text(int bus,const char*path,const char*text){
	return conf_secret_set(bus,path,CONF_SECRET_OPAQUE,text,strlen(text))==0;
}

/* Only root moves the store; a user's Migrate must not touch it. */
static bool migrate_denied(uid_t uid){
	pid_t child=fork();
	int status=0;
	if(!child){
		int bus;
		if(setgid(uid)<0||setuid(uid)<0||(bus=ipcbus_create())<0)_exit(1);
		if(conf_secret_migrate(bus,PERSIST_FILE,PERSIST_KEY,false)>=0||errno!=EACCES)_exit(2);
		ipcbus_destroy(bus);
		_exit(0);
	}
	return child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&!WEXITSTATUS(status);
}

static unsigned portal_notices;
static char portal_once[64];

/* Stands in for portald's Notify: counts notices and keeps the last once key. */
static int32_t portal_notify(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	size_t length=0;
	const char*once=ipcbus_view_string(ipcbus_view_get(m->value,"once"),&length);
	(void)bus;
	(void)call;
	(void)userdata;
	portal_notices++;
	if(once&&length<sizeof(portal_once)){
		memcpy(portal_once,once,length);
		portal_once[length]=0;
	}
	return 0;
}

/* Lets confd's one-way notices arrive at the stand-in portal. */
static void portal_pump(int portal){
	for(unsigned i=0;i<20;i++)(void)ipcbus_poll(portal,10);
}

/*
 * A store on RAM-backed files until persistent storage appears: Volatile
 * tells so, Migrate merges it into the persistent store and removes it.
 */
void confd_test_secrets_volatile(int bus,void(*check)(bool,const char*)){
	bool flag=true;
	if(!available)return;
	mkdir(VOLATILE_DIR,0700);
	check(conf_secret_open(bus,PERSIST_FILE,PERSIST_KEY,true)==0&&
		set_text(bus,"/test/keep","keep")&&set_text(bus,"/test/replace","old")&&
		volatile_property(bus,&flag)&&!flag,"a persistent store reads as not volatile");
	check(error_property(bus,0)&&conf_secret_lock(bus)==0&&error_property(bus,ENOKEY)&&
		conf_secret_open(bus,PERSIST_FILE,PERSIST_KEY,false)==0&&error_property(bus,0),
		"the Error property follows the store being locked and opened");
	check(conf_secret_open_volatile(bus,VOLATILE_FILE,VOLATILE_KEY,true)==0&&
		volatile_property(bus,&flag)&&flag,"a store opened as volatile says so");
	int portal=ipcbus_create();
	check(portal>=0&&ipcbus_create_method(portal,PORTAL_NOTIFY_PATH,PORTAL_NOTIFY_METHOD,
		portal_notify,NULL)>=0,"stand in for portald's Notify");
	check(set_text(bus,"/test/replace","new")&&set_text(bus,"/test/added","added"),
		"a volatile store takes writes");
	portal_pump(portal);
	check(portal_notices==1&&!strcmp(portal_once,"confd-secrets-volatile"),
		"the first volatile write tells the user once that it will not survive a reboot");
	if(portal>=0)ipcbus_destroy(portal);
	check(migrate_denied(1001)&&volatile_property(bus,&flag)&&flag,
		"a user cannot move the volatile store");
	check(conf_secret_migrate(bus,VOLATILE_FILE,VOLATILE_KEY,false)<0&&errno==EINVAL,
		"the store cannot be moved onto itself");
	check(conf_secret_migrate(bus,PERSIST_FILE,PERSIST_KEY,false)==0&&
		volatile_property(bus,&flag)&&!flag,"Migrate makes the store persistent");
	check(get(bus,"/test/replace","new")&&get(bus,"/test/keep","keep")&&get(bus,"/test/added","added"),
		"entries written this boot replace older ones and the rest stay");
	check(access(VOLATILE_FILE,F_OK)<0&&access(VOLATILE_KEY,F_OK)<0,
		"the volatile files go once the move succeeded");
	check(conf_secret_migrate(bus,FRESH_FILE,FRESH_KEY,true)<0&&errno==EINVAL,
		"a persistent store is not moved again");
	check(conf_secret_open_volatile(bus,VOLATILE_FILE,VOLATILE_KEY,true)==0&&
		set_text(bus,"/test/second","second"),"open a second volatile store");
	check(conf_secret_migrate(bus,PERSIST_FILE,PERSIST_KEY,true)<0&&errno==EEXIST&&
		volatile_property(bus,&flag)&&flag&&access(VOLATILE_FILE,F_OK)==0&&get(bus,"/test/second","second"),
		"MigrateInitialize never replaces an existing store and keeps the volatile one");
	check(conf_secret_migrate(bus,FRESH_FILE,FRESH_KEY,true)==0&&
		volatile_property(bus,&flag)&&!flag&&get(bus,"/test/second","second")&&
		access(VOLATILE_FILE,F_OK)<0,"MigrateInitialize creates a new persistent store");
	/* A move that fails after provisioning keeps the key, and the next move reuses it. */
	check(conf_secret_open_volatile(bus,VOLATILE_FILE,VOLATILE_KEY,true)==0&&
		set_text(bus,"/test/third","third"),"open a volatile store for a failing move");
	check(conf_secret_migrate(bus,VOLATILE_DIR "/later/store",VOLATILE_DIR "/later-key",true)<0&&
		access(VOLATILE_DIR "/later-key",F_OK)==0&&volatile_property(bus,&flag)&&flag&&
		get(bus,"/test/third","third"),"a failed move keeps its key and the volatile store");
	check(mkdir(VOLATILE_DIR "/later",0700)==0&&
		conf_secret_migrate(bus,VOLATILE_DIR "/later/store",VOLATILE_DIR "/later-key",true)==0&&
		volatile_property(bus,&flag)&&!flag&&get(bus,"/test/third","third"),
		"the retried move reuses the key and completes");
	/* A crash between the key and the store leaves a key alone; the move completes over it. */
	unsigned char left[32];
	int fd=open(VOLATILE_DIR "/left-key",O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
	check(fd>=0&&getentropy(left,sizeof(left))==0&&write(fd,left,sizeof(left))==(ssize_t)sizeof(left),
		"leave a key without a store, as a crash would");
	if(fd>=0)close(fd);
	explicit_bzero(left,sizeof(left));
	check(conf_secret_open_volatile(bus,VOLATILE_FILE,VOLATILE_KEY,true)==0&&
		set_text(bus,"/test/fourth","fourth")&&
		conf_secret_migrate(bus,VOLATILE_DIR "/left-store",VOLATILE_DIR "/left-key",true)==0&&
		get(bus,"/test/fourth","fourth"),"a move completes over a key a crash left alone");
	(void)conf_secret_lock(bus);
	unlink(VOLATILE_DIR "/later/store");rmdir(VOLATILE_DIR "/later");unlink(VOLATILE_DIR "/later-key");
	unlink(VOLATILE_DIR "/left-store");unlink(VOLATILE_DIR "/left-key");
	unlink(VOLATILE_FILE);unlink(VOLATILE_KEY);
	unlink(PERSIST_FILE);unlink(PERSIST_KEY);
	unlink(FRESH_FILE);unlink(FRESH_KEY);
	rmdir(VOLATILE_DIR);
}
