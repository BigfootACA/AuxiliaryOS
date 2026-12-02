/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "file-read-guard-test"
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<string.h>
#include<errno.h>

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int selftest(void){
	passed=failed=0;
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
