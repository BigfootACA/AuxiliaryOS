/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "file-read-guard-test"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<stdio.h>
#include<string.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

/* A guard on a shared source outlives the handle that was first to ask for one. */
static void test_reused_handle(void){
	enum{WRITERS=64};
	const char*source="/tmp/read-guard-shared";
	char other[40];
	file*made=NULL,*first=NULL,*second=NULL,*writers[WRITERS]={0};
	file_read_guard*one=NULL,*two=NULL;
	int r=file_open(NULL,&made,source,FILE_CREATE|FILE_RW);
	file_unref(made),made=NULL;
	if(!r)r=file_open(NULL,&first,source,FILE_READ);
	if(!r)r=file_open(NULL,&second,source,FILE_READ);
	if(!r)r=file_read_guard_acquire(first,&one);
	if(!r)r=file_read_guard_acquire(second,&two);
	if(check(!r,"guard one source through two handles")){
		file_read_guard_release(one),one=NULL;
		file_unref(first),first=NULL;
		/* Each a file of its own, or the record of the one before is found first. */
		for(unsigned i=0;!r&&i<WRITERS;i++){
			snprintf(other,sizeof(other),"/tmp/read-guard-other-%u",i);
			r=file_open(NULL,&writers[i],other,FILE_CREATE|FILE_WRITE);
		}
		check(!r,"a handle where a guarded one was can write to its own file");
		check(file_open(NULL,&made,source,FILE_WRITE)==ETXTBSY&&!made,"and the source is still guarded");
	}
	for(unsigned i=0;i<WRITERS;i++)file_unref(writers[i]);
	file_read_guard_release(one);
	file_read_guard_release(two);
	file_unref(made);
	file_unref(first);
	file_unref(second);
	for(unsigned i=0;i<=WRITERS;i++){
		made=NULL;
		snprintf(other,sizeof(other),"/tmp/read-guard-other-%u",i);
		if(file_open(NULL,&made,i<WRITERS?other:source,FILE_READ))continue;
		(void)file_remove(made);
		file_unref(made);
	}
}

#define ALIAS_ROUNDS 2000U
#define ALIAS_BATCH 64U

typedef struct alias_race{
	file*aliases[ALIAS_BATCH];
	unsigned round,done;
}alias_race;

static int close_aliases(void*context){
	alias_race*race=context;
	for(unsigned round=1;round<=ALIAS_ROUNDS;round++){
		while(__atomic_load_n(&race->round,__ATOMIC_ACQUIRE)<round)task_yield();
		for(unsigned i=0;i<ALIAS_BATCH;i++)file_unref(race->aliases[i]);
		__atomic_store_n(&race->done,round,__ATOMIC_RELEASE);
	}
	return 0;
}

/* Two last closes meet in the source they share, and each has a parent of its own to put. */
static void test_shared_alias(void){
	alias_race race={0};
	file*source=file_new(),*parents[2]={file_new(),file_new()};
	task*closer=NULL;
	unsigned wrong=0,round=0;
	int r=0;
	if(!check(source&&parents[0]&&parents[1],"make a source and two parents"))goto out;
	/* They hardly ever meet where it matters, so look at the field itself: it is for the last to let go. */
	source->release_next=parents[0]->release_next=parents[1];
	file_unref(file_new_alias(source,parents[0],"mark"));
	check(source->release_next==parents[1]&&parents[0]->release_next==parents[1],
		"closing an alias leaves the source and the parent that others hold as they are");
	source->release_next=parents[0]->release_next=NULL;
	if(!check((closer=task_create_kernel_ex("alias-close",close_aliases,&race,TASK_PRIORITY_DEFAULT,false)),
		"make a second closer"))goto out;
	if(!check(!(r=task_start(closer)),"start the second closer")){
		task_free(closer),closer=NULL;
		goto out;
	}
	for(round=1;round<=ALIAS_ROUNDS;round++){
		file*own[ALIAS_BATCH];
		for(unsigned i=0;i<ALIAS_BATCH;i++){
			own[i]=file_new_alias(source,parents[0],"own");
			race.aliases[i]=file_new_alias(source,parents[1],"other");
		}
		__atomic_store_n(&race.round,round,__ATOMIC_RELEASE);
		for(unsigned i=0;i<ALIAS_BATCH;i++)file_unref(own[i]);
		while(__atomic_load_n(&race.done,__ATOMIC_ACQUIRE)<round)task_yield();
		if(file_ref_count(source)==1&&file_ref_count(parents[0])==1&&file_ref_count(parents[1])==1)continue;
		/* Leave the counts as they are to be put: the rounds that follow still have to meet. */
		wrong++;
		for(unsigned i=0;i<2;i++)while(file_ref_count(parents[i])<1)(void)file_ref(parents[i]);
		if(wrong==1)log_error("round %u left %d %d %d references",round,
			file_ref_count(source),file_ref_count(parents[0]),file_ref_count(parents[1]));
	}
	check(!task_join(closer,&r)&&!r,"the second closer finishes");
	check(!wrong,"two closes of one shared source each put their own parent once");
out:
	file_unref(source);
	file_unref(parents[0]);
	file_unref(parents[1]);
}

static int selftest(void){
	passed=failed=0;
	test_reused_handle();
	test_shared_alias();
	const char*path="/tmp/read-guard-selftest";
	const char bytes[]="stable kernel source";
	file*writer=NULL,*reader=NULL,*blocked=NULL,*direct=NULL,*parent=NULL;
	file_read_guard*guard=NULL;
	if(!check(!file_open(NULL,&writer,path,FILE_CREATE|FILE_RW),"create a real writable source inode"))goto done;
	size_t written=0;
	bool populated=!file_truncate(writer,0)&&!file_write(writer,bytes,sizeof(bytes),&written)&&written==sizeof(bytes);
	if(!check(populated,"populate the source through ordinary file IO"))goto done;
	if(!check(!file_open(NULL,&reader,path,FILE_READ),"open an independent reader of the same inode"))goto done;
	if(!check(file_read_guard_acquire(reader,&guard)==ETXTBSY&&!guard,"an existing distinct writer refuses a source snapshot"))goto done;
	file_unref(writer);
	writer=NULL;
	if(!check(!file_read_guard_acquire(reader,&guard)&&guard,"a stable reader can pin exclusive read access after writer close"))goto done;
	task*t=task_current();
	uid_t saved_euid=t?t->euid:0;
	uint64_t saved_caps=t?t->cap_effective:0;
	if(t)t->euid=1000,t->cap_effective=0;
	int denied=file_open(NULL,&blocked,path,FILE_WRITE);
	if(t)t->euid=saved_euid,t->cap_effective=saved_caps;
	check(denied==EACCES&&!blocked,
		"permission denial is reported before a read-guard writer conflict");
	if(blocked)file_unref(blocked),blocked=NULL;
	check(file_open(NULL,&blocked,path,FILE_WRITE)==ETXTBSY&&!blocked,"new writable descriptions cannot enter a protected inode");
	if(!check(!file_open(NULL,&parent,"/tmp",FILE_PATH|FILE_DIR),"open the direct lookup parent"))goto done;
	check(file_lookup(parent,&direct,"read-guard-selftest",FILE_RW)==ETXTBSY&&!direct,
		"a direct writable lookup cannot enter a protected inode");
	size_t length=0;
	char buffer[sizeof(bytes)];
	check(
		!file_get_size(reader,&length)&&length==sizeof(bytes)&&!file_pread(reader,0,buffer,sizeof(buffer))&&!memcmp(buffer,bytes,sizeof(bytes)),
		"refused writing leaves the source size and bytes intact"
	);
	file_unref(reader);
	reader=NULL;
	check(file_open(NULL,&blocked,path,FILE_WRITE)==ETXTBSY&&!blocked,"the read guard owns its reference even after the original reader closes");
	file_read_guard_release(guard);
	guard=NULL;
	check(!file_open(NULL,&writer,path,FILE_RW),"writer access resumes when the final guard releases");
	if(writer)check(!file_truncate(writer,0),"ordinary truncation resumes after source capture");
done:
	file_read_guard_release(guard);
	if(blocked)file_unref(blocked);
	if(direct)file_unref(direct);
	if(parent)file_unref(parent);
	if(reader)file_unref(reader);
	if(writer){
		(void)file_remove(writer);
		file_unref(writer);
	}else{
		file*cleanup=NULL;
		if(!file_open(NULL,&cleanup,path,FILE_READ)){
			(void)file_remove(cleanup);
			file_unref(cleanup);
		}
	}
	log_info("file read guard self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(file_read_guard,"file-read-guard","Stable inode source capture and writer exclusion",selftest,SELFTEST_DEFAULT);
