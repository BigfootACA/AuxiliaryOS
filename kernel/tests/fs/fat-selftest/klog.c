/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/irq.h>
#include<kernel/core/panic.h>
#include<kernel/fs/block-volume.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"../../../drivers/serial/ramoops-internal.h"
#include"../../../kernel/log/log-private.h"
#include"../../../kernel/log/persist-private.h"
#include"fat-selftest-private.h"

#undef TAG
#define TAG "klog-detach-test"

static const char normal_record[]="logfs-selftest worker record";
static const char final_record[]="logfs-selftest final record";
static const char suspend_record[]="logfs-selftest after suspend resume";

static bool check(bool ok,const char*what){
	if(!ok)log_error("FAIL: %s",what);
	return ok;
}

static bool readback(uint64_t id,const char*path,const char*first,const char*second){
	file*root=NULL,*log=NULL;
	char*data=NULL;
	size_t size,done;
	bool ok=false;
	if(path[0]!='/'||strchr(path+1,'/'))return false;
	fs_driver*driver=fs_driver_lookup("vfat");
	if(file_open_block_volume_ex(driver,id,true,FAT_MOUNT_NO_RECOVERY,&root))goto out;
	if(file_lookup(root,&log,path+1,FILE_READ)||file_get_size(log,&size)||
		!(data=malloc(size+1)))goto out;
	if(file_read(log,data,size,&done)||done!=size)goto out;
	data[size]=0;
	ok=(!first||strstr(data,first))&&(!second||strstr(data,second));
out:
	free(data);
	if(log)file_unref(log);
	if(root)file_unref(root);
	return ok;
}

static bool recover_volume(uint64_t id){
	file*root=NULL;
	fs_driver*driver=fs_driver_lookup("vfat");
	if(file_open_block_volume_ex(driver,id,false,0,&root))return false;
	file_unref(root);
	return true;
}

static bool suspend_resume(uint64_t id){
	klog_test_status status;
	char*original=malloc(FILE_PATH_MAX);
	bool ok=false;
	if(!original)return false;
	klog_persist_test_status(&status);
	strlcpy(original,status.filename,FILE_PATH_MAX);
	klog_persist_test_suspend();
	klog_persist_test_status(&status);
	if(!check(!status.active&&!status.bound,"suspend releases the private volume"))goto out;
	klog_persist_test_resume();
	klog_persist_test_probe();
	klog_persist_test_flush();
	klog_persist_test_status(&status);
	if(!check(status.active&&status.bound,"production resume reattaches persistence"))goto out;
	if(!check(!strcmp(original,status.filename),"resume reopens the same log file"))goto out;
	log_print(LOG_INFO,suspend_record);
	klog_persist_test_flush();
	klog_persist_test_status(&status);
	if(!check(status.active&&status.bound,"post-resume logging remains attached"))goto out;
	if(klog_persist_detach_sync()!=0)goto out;
	if(!check(readback(id,status.filename,suspend_record,NULL),"post-suspend record persisted"))goto out;
	log_info("suspend and resume records: PASS");
	ok=true;
out:
	free(original);
	return ok;
}

static void fail_writes(fat_test_disk*td,bool enable){
	__atomic_store_n(&td->fail_write_from,enable?0:(sector_t)-1,__ATOMIC_RELAXED);
}

typedef struct panic_ring_match{
	const char*want;
	size_t len;
	bool found;
}panic_ring_match;

static int panic_ring_cb(const log_record_info*record,void*data){
	panic_ring_match*match=data;
	if(record->length==match->len&&!memcmp(record->message,match->want,match->len)){
		match->found=true;
		return 1;
	}
	return 0;
}

static bool panic_ring(void){
	static const char message[]="PANIC: logfs-selftest ring fallback";
	panic_ring_match match={.want=message,.len=sizeof(message)-1};
	log_state before;
	size_t count=0,lost=0;
	int r;
	log_state_get(&before);
	log_test_panic_skip_serial(true);
	kern_panic_test_force(true);
	kern_panic_test_print(message);
	kern_panic_test_force(false);
	log_test_panic_skip_serial(false);
	r=log_records_after(before.next_sequence-1,before.next_sequence>1,128,
		panic_ring_cb,&match,&count,&lost,NULL);
	return check(r==0&&match.found,
		"a failed panic backend still records the complete ring message");
}

static bool panic_path(fat_test_disk*td){
	static const char message[]="PANIC: logfs-selftest complete ramoops message";
	union{
		struct ramoops_buffer buffer;
		uint8_t storage[sizeof(struct ramoops_buffer)+256];
	}ram={.buffer.sig=RAMOOPS_SIG};
	bool unchanged;
	unsigned writes;
	log_flush_sync();
	uintn_t flags=irq_save();
	unsigned submits=__atomic_load_n(&td->submits,__ATOMIC_RELAXED),flushes=td->flushes;
	ramoops_test_begin(&ram.buffer,256);
	log_test_panic_skip_serial(true);
	kern_panic_test_force(true);
	kern_panic_test_print(message);
	klog_persist_test_panic_worker();
	kern_panic_test_force(false);
	log_test_panic_skip_serial(false);
	writes=ramoops_test_end();
	unchanged=submits==__atomic_load_n(&td->submits,__ATOMIC_RELAXED)&&flushes==td->flushes;
	irq_restore(flags);
	bool ok=check(unchanged,"panic bypasses the log ring and FAT I/O");
	ok=check(writes==1&&ram.buffer.size==sizeof(message)+1&&
		!memcmp(ram.buffer.data,message,sizeof(message)-1)&&
		!memcmp(ram.buffer.data+sizeof(message)-1,"\r\n",2),
		"one completed ramoops write contains the whole panic message")&&ok;
	ok=panic_ring()&&ok;
	return ok;
}

typedef struct detach_race{
	completion finishing,release,detached;
	int result;
}detach_race;

static void hold_worker(void*data){
	detach_race*race=data;
	complete(&race->finishing);
	(void)wait_for_completion_uninterruptible(&race->release);
}

static int detach_task(void*data){
	detach_race*race=data;
	race->result=klog_persist_detach_sync();
	complete(&race->detached);
	return 0;
}

static bool concurrent_detach(void){
	detach_race race;
	fat_test_disk*other=zalloc(sizeof(*other));
	task*detacher=NULL;
	bool added=false,ok=false;
	int code;
	if(!other)return false;
	if(fat_test_disk_init(other,FAT_KIND_12))goto out;
	other->disk.registered=false;
	other->disk.no_partition_scan=true;
	other->disk.dev=makedev(244,32);
	completion_init(&race.finishing,"klog-finishing");
	completion_init(&race.release,"klog-worker-release");
	completion_init(&race.detached,"klog-detached");
	klog_persist_test_worker_hook(hold_worker,&race);
	log_print(LOG_INFO,"logfs-selftest concurrent flush");
	if(!check(!selftest_wait_completion(&race.finishing),"flush worker reaches its unlocked tail"))goto release;
	detacher=task_create_kernel_ex("klog-test-detach",detach_task,&race,TASK_PRIORITY_DEFAULT,false);
	if(!detacher)goto release;
	if(task_start(detacher)!=0){
		task_free(detacher),detacher=NULL;
		goto release;
	}
	selftest_wait_while(!klog_persist_test_stopping())task_yield();
	ok=check(klog_persist_test_stopping(),"detach sets stopping before draining");
	added=add_disk(&other->disk)==0;
	ok=check(added&&!klog_persist_test_probe_pending(),"disk addition cannot queue probe while stopping")&&ok;
	ok=check(wait_for_completion_timeout(&race.detached,20)==ETIMEDOUT,
		"detach waits for the running flush worker")&&ok;
release:
	complete_all(&race.release);
	(void)klog_persist_detach_sync();
	klog_persist_test_worker_hook(NULL,NULL);
	if(detacher)ok=check(selftest_task_join(detacher,&code)==0&&!code&&!race.result,
		"concurrent detach completes after the worker")&&ok;
out:
	if(!added||!del_disk(&other->disk))fat_test_disk_destroy(other),free(other);
	else ok=check(false,"remove the observer test disk");
	return ok;
}

static bool resume(void){
	klog_test_status status;
	klog_persist_test_resume();
	klog_persist_test_probe();
	klog_persist_test_flush();
	klog_persist_test_status(&status);
	return check(status.active&&status.bound,"probe binds again after resume");
}

static int klog_detach_selftest(void){
	klog_test_status before,after;
	uint64_t id=0;
	size_t matches=klog_persist_test_partitions(&id);
	fat_test_disk*td;
	bool added=false,ok=false;
	unsigned failures,flushes;
	int r;
	if(matches==SIZE_MAX)return EIO;
	if(matches){
		log_info("klog detach selftest skipped: a logfs partition already exists");
		return 0;
	}
	/* Finish the initial probe so only publication can trigger the bind. */
	klog_persist_test_probe();
	if(!(td=zalloc(sizeof(*td))))return ENOMEM;
	if(!check(!fat_test_disk_logfs(td),"format the GPT/FAT fixture"))goto out;
	if(!check(add_disk(&td->disk)==0,"publish GPT/FAT fixture"))goto out;
	added=true;
	matches=klog_persist_test_partitions(&id);
	if(!check(matches==1&&td->disk.partitions[0]&&
		id==td->disk.partitions[0]->registry_id,"only the fixture partition is named logfs"))goto out;
	{
		file*rw=NULL,*ro=NULL;
		r=file_open_block_volume(&fat_driver,id,false,&rw);
		check(!r&&rw&&has_bit(rw->flags,FILE_WRITE),
			"open the live FAT volume writable before the read-only probe");
		r=file_open_block_volume(&fat_driver,id,true,&ro);
		check(r==EROFS&&!ro,
			"a read-only block-volume open cannot reuse a writable volume");
		if(ro)file_unref(ro);
		if(rw)file_unref(rw);
	}
	klog_persist_test_probe();
	klog_persist_test_flush();
	klog_persist_test_status(&before);
	if(!check(before.active&&before.bound,"block observer activates logfs"))goto out;

	flushes=td->flushes;
	log_print(LOG_INFO,normal_record);
	klog_persist_test_flush();
	if(!check(td->flushes>flushes,"periodic worker syncs the new record"))goto out;
	klog_persist_test_cancel_periodic();
	flushes=td->flushes;
	log_print(LOG_INFO,final_record);
	r=klog_persist_detach_sync();
	klog_persist_test_status(&after);
	if(!check(!r&&!after.active&&!after.bound&&td->flushes>flushes,
		"detach flushes and releases the private volume"))goto out;
	if(!check(readback(id,before.filename,normal_record,final_record),
		"independent FAT mount reads both durable records"))goto out;
	log_info("worker write and final detach: PASS");

	if(!resume()||!concurrent_detach())goto out;
	log_info("observer and worker during detach: PASS");

	if(!resume())goto out;
	klog_persist_test_status(&before);
	if(!suspend_resume(id))goto out;
	if(!resume())goto out;
	klog_persist_test_status(&before);
	failures=td->failed_writes;
	log_print(LOG_INFO,"logfs-selftest faulted worker record");
	fail_writes(td,true);
	ok=panic_path(td);
	if(ok)log_info("panic bypass and ramoops: PASS");
	klog_persist_test_flush();
	klog_persist_test_status(&after);
	if(!check(!after.active&&after.unavailable&&!after.bound&&after.error==EIO&&
		after.dropped>before.dropped&&td->failed_writes>failures,
		"worker EIO disables persistence and records the drop")){ok=false;goto out;}
	fail_writes(td,false);
	log_info("worker EIO: PASS");

	(void)klog_persist_detach_sync();
	if(!check(recover_volume(id),"recover the fixture after clearing the write fault")){ok=false;goto out;}
	if(!resume()){ok=false;goto out;}
	klog_persist_test_cancel_periodic();
	klog_persist_test_status(&before);
	failures=td->failed_writes;
	log_print(LOG_INFO,"logfs-selftest faulted detach record");
	fail_writes(td,true);
	r=klog_persist_detach_sync();
	fail_writes(td,false);
	klog_persist_test_status(&after);
	ok=check(r==-EIO&&!after.active&&!after.unavailable&&!after.bound&&after.error==EIO&&
		after.dropped>before.dropped&&td->failed_writes>failures,
		"detach EIO preserves the error and drop after releasing the volume")&&ok;
	if(ok)log_info("detach EIO: PASS");
out:
	fail_writes(td,false);
	if(added){
		(void)klog_persist_detach_sync();
		if(!check(!del_disk(&td->disk),"delete the disk after closing every mount"))return EIO;
	}
	fat_test_disk_destroy(td);
	free(td);
	if(added){
		klog_persist_test_status(&after);
		ok=check(!after.active&&!after.unavailable&&!after.bound,"cleanup leaves logfs missing and unpinned")&&ok;
		klog_persist_test_resume();
		klog_persist_test_probe();
		ok=check(!klog_persist_test_stopping(),"restore observer after removing the fixture")&&ok;
	}
	if(ok)log_info("klog detach selftest: PASS");
	return ok?0:EIO;
}

REGISTER_DRIVER_SELFTEST(klog_detach,"klog-detach","logfs failure and panic isolation",
	klog_detach_selftest,SELFTEST_EXPLICIT);
