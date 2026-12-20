/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "writeback-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/log.h>
#include<kernel/core/reboot.h>
#undef TAG
#include"../../fs/core/fs.h"
#undef TAG
#define TAG "writeback-test"
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/writeback.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

static unsigned passed,failed,writes;

static int set_property(const char*name,int64_t value);

static void check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
}

static int write_entry(void*private){
	unsigned*value=private;
	(*value)++;
	writes++;
	return 0;
}

static int failing_entry(void*private){
	unsigned*value=private;
	(*value)++;
	return EIO;
}

typedef struct redirty_fixture{
	writeback_domain*wb;
	writeback_entry*entry;
	unsigned writes;
	bool redirtied;
}redirty_fixture;

typedef struct redirty_pages_fixture{
	writeback_domain*wb;
	writeback_entry*entry;
	unsigned writes,mark_result,over_limit_result,pages_after_mark;
	bool redirtied;
}redirty_pages_fixture;

static int redirty_entry(void*private){
	redirty_fixture*fixture=private;
	fixture->writes++;
	if(!fixture->redirtied){
		fixture->redirtied=true;
		return writeback_mark_dirty(fixture->wb,fixture->entry,1,
			redirty_entry,fixture);
	}
	return 0;
}

static int redirty_pages_entry(void*private){
	redirty_pages_fixture*fixture=private;
	fixture->writes++;
	if(!fixture->redirtied){
		fixture->redirtied=true;
		fixture->mark_result=writeback_mark_dirty(fixture->wb,fixture->entry,1,
			redirty_pages_entry,fixture);
		fixture->pages_after_mark=writeback_dirty_pages(fixture->wb);
		fixture->over_limit_result=writeback_mark_dirty(fixture->wb,
			fixture->entry,1,redirty_pages_entry,fixture);
		if(fixture->mark_result)return fixture->mark_result;
		if(fixture->over_limit_result!=EAGAIN)return EIO;
	}
	return 0;
}

typedef struct barrier_fixture{
	writeback_domain*wb;
	writeback_entry*first,*second;
	unsigned first_writes,second_writes;
	bool marked;
}barrier_fixture;

typedef struct unmount_barrier_fixture{
	filesystem*fs;
	writeback_entry*late;
	unsigned*late_writes;
	bool marked;
}unmount_barrier_fixture;

static int barrier_second(void*private){
	barrier_fixture*fixture=private;
	fixture->second_writes++;
	return 0;
}

static int barrier_first(void*private){
	barrier_fixture*fixture=private;
	fixture->first_writes++;
	if(!fixture->marked){
		fixture->marked=true;
		return writeback_mark_dirty(fixture->wb,fixture->second,1,
			barrier_second,fixture);
	}
	return 0;
}

static int unmount_barrier_entry(void*private){
	unmount_barrier_fixture*fixture=private;
	if(!fixture->marked){
		fixture->marked=true;
		return writeback_global_mark_dirty_scope(fixture->late,1,
			write_entry,fixture->late_writes,fixture->fs);
	}
	return 0;
}

typedef struct file_fixture{
	int writeback_error;
	unsigned writes,writebacks,fsyncs,fail_writebacks;
	volatile bool block_write,write_entered,write_release;
	volatile bool block_sync,sync_entered,sync_release;
}file_fixture;

static int fixture_write_data(file_fixture*fixture,const void*data,size_t length,
	size_t*writes,off_t*pos){
	(void)data;(void)pos;
	fixture->writes++;
	if(writes)*writes=length;
	return 0;
}

static int fixture_write(file*fo,const void*data,size_t length,size_t*writes,off_t*pos){
	return fixture_write_data(fo->userdata,data,length,writes,pos);
}

static int fixture_fsync(file*fo,off_t start,off_t end,bool datasync){
	file_fixture*fixture=fo->userdata;
	(void)start;(void)end;(void)datasync;
	__atomic_add_fetch(&fixture->fsyncs,1,__ATOMIC_RELEASE);
	return fixture->writeback_error;
}

static int switchable_entry(void*private){
	file_fixture*fixture=private;
	__atomic_add_fetch(&fixture->fsyncs,1,__ATOMIC_RELEASE);
	return fixture->writeback_error;
}

static fs_driver file_fallback_driver={
	.name="writeback-fallback-fixture",.fs_write=fixture_write,
	.fs_fsync=fixture_fsync,
};

static int fixture_sync(filesystem*fs){
	file_fixture*fixture=fs?fs->userdata:NULL;
	if(!fixture)return EINVAL;
	__atomic_add_fetch(&fixture->fsyncs,1,__ATOMIC_RELEASE);
	if(fixture->fail_writebacks){
		fixture->fail_writebacks--;
		return EIO;
	}
	return fixture->writeback_error;
}

static fs_driver file_sync_driver={
	.name="writeback-sync-fixture",.fs_write=fixture_write,
	.fs_sync=fixture_sync,
};

static int fixture_ops_write(file*fo,const void*data,size_t length,
	size_t*writes,off_t*pos){
	file_fixture*fixture=fo->private?:fo->userdata;
	if(fixture->block_write){
		__atomic_store_n(&fixture->write_entered,true,__ATOMIC_RELEASE);
		while(!__atomic_load_n(&fixture->write_release,__ATOMIC_ACQUIRE))
			task_msleep(1);
	}
	return fixture_write_data(fixture,data,length,writes,pos);
}

static int fixture_ops_sync(file*fo){
	file_fixture*fixture=fo->private?:fo->userdata;
	fixture->fsyncs++;
	if(fixture->block_sync&&fixture->fsyncs==1){
		__atomic_store_n(&fixture->sync_entered,true,__ATOMIC_RELEASE);
		while(!__atomic_load_n(&fixture->sync_release,__ATOMIC_ACQUIRE))
			task_msleep(1);
	}
	return fixture->writeback_error;
}

static const file_operations file_fixture_ops={
	.write=fixture_ops_write,.sync=fixture_ops_sync,
};

typedef struct umount_worker_fixture{
	file*mount;
	bool detach;
	int result;
}umount_worker_fixture;

static int umount_worker(void*private){
	umount_worker_fixture*fixture=private;
	fixture->result=fixture->detach?
		filesystem_umount2(fixture->mount,MNT_DETACH):
		filesystem_umount(fixture->mount);
	return 0;
}

static bool run_umount_bounded(file*mount,bool detach,int*result){
	umount_worker_fixture fixture={.mount=mount,.detach=detach};
	task*worker=task_create_kernel_ex("writeback-umount",
		umount_worker,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return false;
	if(task_start(worker)){
		task_free(worker);
		return false;
	}
	selftest_task_join(worker,NULL);
	if(result)*result=fixture.result;
	return true;
}

typedef struct fsync_worker_fixture{
	file*fo;
	volatile bool started,done;
	int result;
}fsync_worker_fixture;

static int fsync_worker(void*private){
	fsync_worker_fixture*fixture=private;
	__atomic_store_n(&fixture->started,true,__ATOMIC_RELEASE);
	fixture->result=file_fsync(fixture->fo,0,INT64_MAX,false);
	__atomic_store_n(&fixture->done,true,__ATOMIC_RELEASE);
	return 0;
}

static bool run_fsync_bounded(file*fo,int*result){
	fsync_worker_fixture fixture={.fo=fo};
	task*worker=task_create_kernel_ex("writeback-fsync",
		fsync_worker,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return false;
	if(task_start(worker)){
		task_free(worker);
		return false;
	}
	selftest_task_join(worker,NULL);
	if(result)*result=fixture.result;
	return true;
}

#ifdef CONFIG_FULL_SELFTEST
static void make_mount_writer(file*mount,file**out,file_fixture*io){
	file*writer=file_new_alias(mount,mount->parent,
		"writeback-admission-file");
	if(writer){
		writer->ops=&file_fixture_ops;
		writer->private=io;
		writer->type=FILE_NORMAL;
		writer->flags=FILE_RW;
	}
	*out=writer;
}
#endif

static int writeback_clean_bounded(writeback_domain*wb,writeback_entry*entry){
	uint64_t deadline=timer_read_milliseconds()+selftest_wait_budget();
	int result;
	do{
		result=writeback_clean(wb,entry);
		if(result==EBUSY)task_msleep(1);
	}while(result==EBUSY&&timer_read_milliseconds()<deadline);
	return result;
}

static int set_property(const char*name,int64_t value){
	uint64_t buffer[4];
	ipcbus_writer writer;
	const void*data;
	size_t length;
	int32_t status;
	ipcbus_writer_init(&writer,buffer,sizeof(buffer));
	ipcbus_write_int(&writer,value);
	int error=ipcbus_writer_finish(&writer,&data,&length);
	if(!error)error=ipcbus_kproperty_write("/kernel/mm",name,data,length,1000,&status);
	return error;
}

static int get_property(const char*name,int64_t*value){
	uint64_t buffer[4];
	size_t length;
	int error=ipcbus_kproperty_get("/kernel/mm",name,buffer,sizeof(buffer),&length,NULL);
	if(error)return error;
	return ipcbus_view_int(ipcbus_view_root(buffer,length,NULL),value)?0:EINVAL;
}

static void settings_test(void){
	int64_t value=0;
	writeback_entry entry={0};
	unsigned writes=0,baseline;
	uint64_t deadline;
	check(!get_property("DirtyExpireMillis",&value)&&value==WRITEBACK_DEFAULT_EXPIRE_MSECS,
		"dirty expiry is exposed with the two-second default");
	check(!get_property("DirtyWritebackMillis",&value)&&value==WRITEBACK_DEFAULT_INTERVAL_MSECS,
		"writeback interval is exposed with the two-second default");
	check(!get_property("DirtyLimitPages",&value)&&value==WRITEBACK_DEFAULT_LIMIT_PAGES,
		"dirty page limit is exposed with a finite default");
	check(!set_property("DirtyExpireMillis",0)&&set_property("DirtyWritebackMillis",600001)==EINVAL&&
		set_property("DirtyLimitPages",0)==EINVAL,
		"zero expiry is accepted while invalid interval and limit values are rejected");
	check(!set_property("DirtyWritebackMillis",0)&&
		!writeback_global_sync()&&
		!writeback_global_mark_dirty(&entry,1,write_entry,&writes),
		"zero writeback interval disables periodic writeback");
	task_msleep(20);
	check(!writes&&writeback_global_dirty_pages()==1,
		"disabled periodic writeback leaves dirty data for explicit sync");
	check(!writeback_global_sync()&&writes==1&&
		!writeback_global_dirty_pages(),
		"explicit sync still drains disabled periodic writeback");
	(void)set_property("DirtyExpireMillis",60000);
	(void)set_property("DirtyWritebackMillis",60000);
	baseline=writeback_global_dirty_pages();
	writes=0;
	entry=(writeback_entry){0};
	check(!writeback_global_mark_dirty(&entry,1,write_entry,&writes),
		"admit a long-delay entry before changing the policy");
	(void)set_property("DirtyExpireMillis",1);
	(void)set_property("DirtyWritebackMillis",1);
	deadline=timer_read_milliseconds()+1000;
	while(!writes&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(writes==1&&writeback_global_dirty_pages()==baseline,
		"policy changes rearm an already queued entry");
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

static void domain_policy_rearm_test(void){
	writeback_domain wb={0};
	writeback_entry entry={0};
	unsigned value=0;
	uint64_t deadline;
	check(!set_property("DirtyExpireMillis",60000)&&
		!set_property("DirtyWritebackMillis",60000)&&!writeback_init(&wb),
		"initialize a per-domain policy rearm fixture");
	if(!wb.queue)goto restore;
	check(!writeback_mark_dirty(&wb,&entry,1,write_entry,&value),
		"admit a long-delay entry to a non-global domain");
	check(wb.work.timer.due>timer_read_milliseconds()+1000,
		"a non-global entry starts with the long policy deadline");
	check(!set_property("DirtyExpireMillis",1)&&
		!set_property("DirtyWritebackMillis",1),
		"change policy while a non-global entry is queued");
	deadline=timer_read_milliseconds()+1000;
	while(!value&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(value==1,
		"policy changes rearm an already queued non-global domain");
	if(entry.queued)(void)writeback_sync(&wb);
	check(!writeback_destroy(&wb),
		"destroy the per-domain policy rearm fixture");
restore:
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

static void delayed_test(void){
	writeback_domain wb={0};
	writeback_entry entry={0};
	unsigned value=0;
	const unsigned expiry=200;
	uint64_t dirtied,halfway,deadline,elapsed;
	check(!set_property("DirtyExpireMillis",expiry)&&
		!set_property("DirtyWritebackMillis",expiry),
		"short expiry is configurable for the timing check");
	check(!writeback_init(&wb),"initialize a writeback domain");
	if(!wb.queue)return;
	writes=0;
	check(!writeback_mark_dirty(&wb,&entry,1,write_entry,&value)&&writeback_dirty_pages(&wb)==1,
		"dirty entry is admitted and charged");
	dirtied=entry.dirtied_at;
	check(!writeback_mark_dirty(&wb,&entry,1,write_entry,&value)&&writeback_dirty_pages(&wb)==2,
		"successive dirty writes accumulate their page charges");
	check(value==0,"dirty data is not written synchronously");
	halfway=dirtied+expiry/2;
	while(value==0&&timer_read_milliseconds()<halfway)task_msleep(1);
	check(value==0,"dirty data is not written before its expiry");
	deadline=dirtied+expiry+1000;
	while(value==0&&timer_read_milliseconds()<deadline)task_msleep(1);
	elapsed=timer_read_milliseconds()-dirtied;
	check(value==1&&writeback_dirty_pages(&wb)==0&&elapsed>=expiry&&
		elapsed<=expiry+1000,"expired dirty data is written within its bound");
	check(!writeback_destroy(&wb),"a drained domain can be destroyed");
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

static void redirty_accounting_test(void){
	writeback_domain wb={0};
	writeback_entry entry={0};
	redirty_pages_fixture fixture={.wb=&wb,.entry=&entry};
	check(!set_property("DirtyLimitPages",2)&&!writeback_init(&wb),
		"initialize the redirty accounting fixture");
	if(!wb.queue)return;
	check(!writeback_mark_dirty(&wb,&entry,1,redirty_pages_entry,&fixture)&&
		writeback_dirty_pages(&wb)==1,
		"account the pages being written before a redirty");
	check(!writeback_sync(&wb)&&fixture.mark_result==0&&
		fixture.over_limit_result==EAGAIN&&fixture.pages_after_mark==2&&fixture.writes==2&&
		!writeback_has_dirty(&wb),
		"in-flight redirtying is charged and rejects pages beyond the limit");
	check(!writeback_destroy(&wb),"the redirty accounting fixture can be destroyed");
	(void)set_property("DirtyLimitPages",WRITEBACK_DEFAULT_LIMIT_PAGES);
}

static void limit_test(void){
	writeback_domain wb={0};
	writeback_entry first={0},second={0};
	unsigned one=0,two=0;
	check(!set_property("DirtyLimitPages",1)&&!writeback_init(&wb),
		"a one-page dirty limit can be configured");
	if(!wb.queue)return;
	check(!writeback_mark_dirty(&wb,&first,1,write_entry,&one),"the first dirty page consumes the limit");
	check(writeback_mark_dirty(&wb,&second,1,write_entry,&two)==EAGAIN,
		"a dirty page over the limit is rejected");
	check(!writeback_sync(&wb)&&one==1&&!writeback_has_dirty(&wb),
		"synchronous writeback drains the admitted page");
	check(!writeback_destroy(&wb),"the bounded domain can be destroyed");
	(void)set_property("DirtyLimitPages",WRITEBACK_DEFAULT_LIMIT_PAGES);
}

static void redirty_test(void){
	writeback_domain wb={0};
	writeback_entry entry={0};
	redirty_fixture fixture={.wb=&wb,.entry=&entry};
	check(!writeback_init(&wb),"initialize the redirty fixture");
	if(!wb.queue)return;
	check(!writeback_mark_dirty(&wb,&entry,1,redirty_entry,&fixture),
		"admit an entry that redirties during its callback");
	check(!writeback_sync(&wb)&&fixture.writes==2&&!writeback_has_dirty(&wb),
		"redirtying during writeback schedules one final write");
	check(!writeback_destroy(&wb),"the redirty fixture can be destroyed");
}

static void barrier_test(void){
	writeback_domain wb={0};
	writeback_entry first={0},second={0};
	barrier_fixture fixture={.wb=&wb,.first=&first,.second=&second};
	check(!writeback_init(&wb),"initialize the sync barrier fixture");
	if(!wb.queue)return;
	check(!writeback_mark_dirty(&wb,&first,1,barrier_first,&fixture),
		"admit the entry that adds work during sync");
	check(!writeback_sync(&wb)&&fixture.first_writes==1&&
		fixture.second_writes==1&&!writeback_has_dirty(&wb),
		"sync drains entries marked during its barrier");
	check(!writeback_destroy(&wb),"the sync barrier fixture can be destroyed");
}

typedef struct inflight_fixture{
	writeback_domain*wb;
	volatile bool started,released;
	volatile unsigned slow_writes,fast_writes;
	int sync_result;
}inflight_fixture;

static int inflight_slow(void*private){
	inflight_fixture*fixture=private;
	fixture->slow_writes++;
	__atomic_store_n(&fixture->started,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&fixture->released,__ATOMIC_ACQUIRE))task_msleep(1);
	return 0;
}

static int inflight_fast(void*private){
	inflight_fixture*fixture=private;
	__atomic_add_fetch(&fixture->fast_writes,1,__ATOMIC_RELEASE);
	return 0;
}

static int inflight_sync(void*private){
	inflight_fixture*fixture=private;
	fixture->sync_result=writeback_sync(fixture->wb);
	return 0;
}

static void inflight_rearm_test(void){
	writeback_domain wb={0};
	writeback_entry slow={0},fast={0};
	inflight_fixture fixture={.wb=&wb};
	task*worker=NULL;
	bool worker_started=false;
	uint64_t deadline,work_sequence;
	check(!set_property("DirtyExpireMillis",60000)&&
		!set_property("DirtyWritebackMillis",60000)&&!writeback_init(&wb),
		"initialize the in-flight rearm fixture");
	if(!wb.queue)goto restore;
	check(!writeback_mark_dirty(&wb,&slow,1,inflight_slow,&fixture),
		"admit a slow entry for the in-flight rearm check");
	(void)cancel_delayed_work_sync(&wb.work);
	worker=task_create_kernel_ex("writeback-sync-test",inflight_sync,&fixture,
		TASK_PRIORITY_DEFAULT,false);
	if(worker)worker_started=!task_start(worker);
	check(worker_started,"start sync with an in-flight callback");
	if(worker_started){
		deadline=timer_read_milliseconds()+1000;
		while(!__atomic_load_n(&fixture.started,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)task_msleep(1);
		check(__atomic_load_n(&fixture.started,__ATOMIC_ACQUIRE),
			"hold one writeback callback in flight");
		(void)set_property("DirtyExpireMillis",1);
		(void)set_property("DirtyWritebackMillis",1);
		check(!writeback_mark_dirty(&wb,&fast,1,inflight_fast,&fixture),
			"admit an expired peer while sync holds a slow entry");
		deadline=timer_read_milliseconds()+1000;
		while(!__atomic_load_n(&fixture.fast_writes,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)
			task_msleep(1);
		check(__atomic_load_n(&fixture.fast_writes,__ATOMIC_ACQUIRE)==1,
			"write the independent entry while sync is in flight");
		work_sequence=wb.work.work.seq;
		task_msleep(10);
		check(wb.work.work.seq==work_sequence&&!delayed_work_pending(&wb.work),
			"in-flight writeback does not requeue a hot loop");
		__atomic_store_n(&fixture.released,true,__ATOMIC_RELEASE);
		check(!selftest_task_join(worker,NULL)&&fixture.sync_result==0,
			"the in-flight sync completes after its callback is released");
	}else if(worker)task_free(worker);
	check(!writeback_clean_bounded(&wb,&slow)&&
		!writeback_clean_bounded(&wb,&fast),
		"the in-flight entries clean within their deadline");
	check(!writeback_destroy(&wb),"the in-flight rearm fixture can be destroyed");
restore:
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

typedef struct retry_timer_fixture{
	writeback_domain*wb;
	writeback_entry*short_entry;
	uint64_t short_arm_ms,short_due;
	unsigned failed,short_writes;
	bool marked,trigger_done;
}retry_timer_fixture;

static int retry_timer_failure(void*private){
	retry_timer_fixture*fixture=private;
	fixture->failed++;
	return EIO;
}

static int retry_timer_trigger(void*private){
	retry_timer_fixture*fixture=private;
	if(!fixture->marked){
		int result;
		uint64_t marked_at=timer_read_milliseconds();
		fixture->marked=true;
		result=writeback_mark_dirty(fixture->wb,fixture->short_entry,1,
			write_entry,&fixture->short_writes);
		fixture->short_due=fixture->wb->work.timer.due;
		fixture->short_arm_ms=fixture->short_due-marked_at;
		fixture->trigger_done=true;
		if(result)return result;
	}
	return 0;
}

static void retry_timer_test(void){
	writeback_domain wb={0};
	writeback_entry retry={0},trigger={0},short_entry={0};
	retry_timer_fixture fixture={.wb=&wb,.short_entry=&short_entry};
	const unsigned short_expire=500;
	uint64_t deadline;
	int clean_result;
	check(!set_property("DirtyExpireMillis",60000)&&
		!set_property("DirtyWritebackMillis",60000)&&!writeback_init(&wb),
		"initialize the earliest-expiry timer fixture");
	if(!wb.queue)goto restore;
	check(!writeback_mark_dirty(&wb,&retry,1,retry_timer_failure,&fixture),
		"admit a retrying entry with a long retry deadline");
	retry.dirtied_at=timer_read_milliseconds()-dirty_expire_msecs();
	(void)flush_delayed_work(&wb.work);
	check(fixture.failed==1,"the retrying entry reaches its first failure");
	check(!set_property("DirtyExpireMillis",short_expire)&&
		!set_property("DirtyWritebackMillis",short_expire)&&
		!writeback_mark_dirty(&wb,&trigger,1,retry_timer_trigger,&fixture),
		"admit a trigger while a retry has a sixty-second backoff");
	deadline=timer_read_milliseconds()+1000;
	while(!fixture.trigger_done&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(fixture.trigger_done,
		"the retry timer trigger completes within its bounded test window");
	if(!fixture.trigger_done)goto cleanup;
	check(fixture.short_arm_ms>0&&fixture.short_arm_ms<=short_expire+100,
		"arm the fresh entry for its short expiry before the retry rearm");
	deadline=timer_read_milliseconds()+100;
	while(timer_read_milliseconds()<fixture.short_due&&
		fixture.wb->work.timer.due<=fixture.short_due+1000&&
		timer_read_milliseconds()<deadline)task_msleep(1);
	check(fixture.wb->work.timer.due<=fixture.short_due+1000,
		"work exit preserves the fresh entry's short deadline");
	(void)set_property("DirtyExpireMillis",short_expire);
	(void)set_property("DirtyWritebackMillis",short_expire);
	deadline=timer_read_milliseconds()+2000;
	while(!fixture.short_writes&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(fixture.short_writes==1,
		"a fresh short expiry is not hidden behind a long retry backoff");
	deadline=timer_read_milliseconds()+1000;
	do{
		clean_result=writeback_clean(&wb,&retry);
		if(clean_result==EBUSY)task_msleep(1);
	}while(clean_result==EBUSY&&timer_read_milliseconds()<deadline);
	check(clean_result==0,"the retry fixture cleans its entry within its deadline");
	(void)writeback_clean(&wb,&trigger);
	cleanup:
	check(!writeback_destroy(&wb),"the earliest-expiry timer fixture can be destroyed");
restore:
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

static void error_test(void){
	writeback_domain wb={0};
	writeback_entry entry={0};
	unsigned value=0;
	check(!set_property("DirtyLimitPages",2)&&!writeback_init(&wb),
		"initialize the writeback error fixture");
	if(!wb.queue)return;
	check(!writeback_mark_dirty(&wb,&entry,1,failing_entry,&value),"admit a failing dirty page");
	check(writeback_sync(&wb)==EIO&&value==WRITEBACK_MAX_RETRIES&&
		writeback_error_sequence(&wb)==WRITEBACK_MAX_RETRIES&&
		writeback_last_error(&wb)==EIO&&!writeback_has_dirty(&wb),
		"terminal writeback errors report after bounded retries and release dirty data");
	check(!writeback_destroy(&wb),"the recovered domain can be destroyed");
	(void)set_property("DirtyLimitPages",WRITEBACK_DEFAULT_LIMIT_PAGES);
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

static void production_path_test(void){
	file*mount=NULL,*fo=NULL;
	writeback_entry pending={0},late={0};
	unmount_barrier_fixture barrier={0};
	unsigned late_callback=0;
	size_t written=0;
	unsigned baseline;
	bool mounted=false;
	check(!writeback_global_sync(),
		"drain writeback queued before the VFS path test");
	baseline=writeback_global_dirty_pages();
	check(file_open(NULL,&mount,"/usr/lib",FILE_READ)==0,
		"open a filesystem mount point for writeback paths");
	if(!mount)return;
	if(filesystem_mount(mount,"tmpfs","writeback-selftest",NULL,NULL)!=0){
		check(false,"mount the writeback fixture filesystem");
		file_unref(mount);
		return;
	}
	mounted=true;
	check(!set_property("DirtyExpireMillis",60000)&&
		!set_property("DirtyWritebackMillis",60000),
		"hold VFS writeback queued for the path checks");
	check(file_open(NULL,&fo,"/usr/lib/writeback-selftest",FILE_RW|FILE_CREATE)==0,
		"open a writable file through the VFS");
	if(!fo)goto done;
	check(!file_write(fo,"a",1,&written)&&written==1&&
		writeback_global_dirty_pages()==baseline+1,
		"a VFS write enters delayed writeback");
	int fsync_result;
	check(run_fsync_bounded(fo,&fsync_result)&&!fsync_result&&
		writeback_global_dirty_pages()==0,
		"file fsync drains the global dirty queue");
	written=0;
	check(!file_write(fo,"b",1,&written)&&written==1&&
		writeback_global_dirty_pages()==baseline+1,
		"a second VFS write is queued");
	check(!filesystem_sync_all()&&writeback_global_dirty_pages()==0,
		"filesystem sync drains VFS writeback");
	written=0;
	check(!file_write(fo,"c",1,&written)&&written==1&&
		writeback_global_dirty_pages()==baseline+1,
		"a third VFS write is queued before unmount");
	file_unref(fo),fo=NULL;
	barrier=(unmount_barrier_fixture){
		.fs=mount->fs,.late=&late,.late_writes=&late_callback};
	check(!writeback_global_mark_dirty_scope(&pending,1,
		unmount_barrier_entry,&barrier,mount->fs),
		"admit a pending entry for the unmount barrier");
	int unmount_result;
	check(run_umount_bounded(mount,false,&unmount_result)&&!unmount_result&&
		late_callback==1&&
		writeback_global_dirty_pages()==0,
		"unmount drains entries dirtied between scoped barriers");
	mounted=false;
done:
	if(fo)file_unref(fo);
	if(mounted)check(run_umount_bounded(mount,false,&unmount_result)&&!unmount_result,
		"unmount the writeback fixture");
	if(mount)file_unref(mount);
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

static void fsync_inflight_test(void){
	filesystem*fs=NULL;
	file*fo=NULL;
	file_fixture fixture={0};
	fsync_worker_fixture second={0};
	task*worker=NULL;
	char data='x';
	size_t written=0;
	unsigned baseline=writeback_global_dirty_pages();
	uint64_t deadline;
	bool started=false;
	check(!set_property("DirtyExpireMillis",1)&&
		!set_property("DirtyWritebackMillis",1)&&
		(fs=filesystem_new())!=NULL&&(fo=file_new())!=NULL,
		"allocate an in-flight fsync fixture");
	if(!fs||!fo)goto done;
	fs->drv=&file_fallback_driver;
	fs->userdata=&fixture;
	fo->fs=filesystem_ref(fs);
	fo->ops=&file_fixture_ops;
	fo->userdata=&fixture;
	fo->flags=FILE_RW;
	fixture.block_sync=true;
	check(!file_write(fo,&data,1,&written)&&written==1,
		"queue a write for an in-flight fsync fixture");
	deadline=timer_read_milliseconds()+1000;
	while(!__atomic_load_n(&fixture.sync_entered,__ATOMIC_ACQUIRE)&&
		timer_read_milliseconds()<deadline)task_msleep(1);
	check(__atomic_load_n(&fixture.sync_entered,__ATOMIC_ACQUIRE),
		"periodic writeback enters its sync callback");
	if(!__atomic_load_n(&fixture.sync_entered,__ATOMIC_ACQUIRE))goto done;
	second.fo=fo;
	worker=task_create_kernel_ex("writeback-inflight-fsync",
		fsync_worker,&second,TASK_PRIORITY_DEFAULT,false);
	if(worker)started=!task_start(worker);
	check(started,"start fsync while writeback is in flight");
	if(started){
		deadline=timer_read_milliseconds()+100;
		while(!__atomic_load_n(&second.started,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)task_msleep(1);
		task_msleep(20);
		check(!__atomic_load_n(&second.done,__ATOMIC_ACQUIRE),
			"fsync waits for an in-flight writeback callback");
	}
	__atomic_store_n(&fixture.sync_release,true,__ATOMIC_RELEASE);
	if(started)check(!selftest_task_join(worker,NULL),
		"join the in-flight fsync worker");
	else if(worker)task_free(worker);
	worker=NULL;
	check(!second.result&&writeback_global_dirty_pages()==baseline,
		"fsync completes after the in-flight callback and drains dirty data");
done:
	__atomic_store_n(&fixture.sync_release,true,__ATOMIC_RELEASE);
	if(worker){
		if(started)selftest_task_join(worker,NULL);
		else task_free(worker);
	}
	if(fo)file_unref(fo);
	if(fs)filesystem_unref(fs);
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

#ifdef CONFIG_FULL_SELFTEST
typedef struct post_drain_fixture{
	filesystem*fs;
	file*writer;
	file_fixture io;
	writeback_entry entry;
	unsigned writes;
	int result;
	volatile bool called,released;
}post_drain_fixture;

typedef struct pre_drain_write_fixture{
	file*mount;
	file*writer;
	file_fixture io;
	volatile bool started,completed;
	volatile bool hook_called;
	int result;
	size_t written;
}pre_drain_write_fixture;

static int pre_drain_write_worker(void*private){
	pre_drain_write_fixture*fixture=private;
	char data='x';
	__atomic_store_n(&fixture->started,true,__ATOMIC_RELEASE);
	fixture->result=file_write(fixture->writer,&data,1,&fixture->written);
	__atomic_store_n(&fixture->completed,true,__ATOMIC_RELEASE);
	return 0;
}

static void release_pre_drain_write(void*private){
	pre_drain_write_fixture*fixture=private;
	__atomic_store_n(&fixture->hook_called,true,__ATOMIC_RELEASE);
	__atomic_store_n(&fixture->io.write_release,true,__ATOMIC_RELEASE);
}

static void unmount_pre_drain_write_test(void){
	file*mount=NULL;
	pre_drain_write_fixture fixture={0};
	task*writer_task=NULL;
	uint64_t deadline;
	unsigned baseline=writeback_global_dirty_pages();
	bool mounted=false,writer_started=false;
	int result=0;
	check(file_open(NULL,&mount,"/usr/lib",FILE_READ)==0,
		"open a mount point for the pre-drain writeback race");
	if(!mount)return;
	if(filesystem_mount(mount,"tmpfs","writeback-pre-drain",NULL,NULL)!=0){
		check(false,"mount the pre-drain writeback race fixture");
		file_unref(mount);
		return;
	}
	mounted=true;
	fixture.mount=mount;
	fixture.io.block_write=true;
	make_mount_writer(mount,&fixture.writer,&fixture.io);
	check(fixture.writer!=NULL,"open the borrowed alias writeback race handle");
	if(!fixture.writer)goto done;
	writer_task=task_create_kernel_ex("writeback-pre-drain-write",
		pre_drain_write_worker,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(writer_task)writer_started=!task_start(writer_task);
	check(writer_started,"start the pre-drain writer");
	if(writer_started){
		deadline=timer_read_milliseconds()+selftest_wait_budget();
		while(!__atomic_load_n(&fixture.io.write_entered,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)task_msleep(1);
	}
	check(__atomic_load_n(&fixture.io.write_entered,__ATOMIC_ACQUIRE),
		"the pre-drain writer reserves before its driver write blocks");
	if(!__atomic_load_n(&fixture.io.write_entered,__ATOMIC_ACQUIRE))goto done;
	filesystem_set_umount_sync_test_hook(release_pre_drain_write,&fixture);
	check(run_umount_bounded(mount,false,&result),
		"run the pre-drain writeback race unmount");
	filesystem_set_umount_sync_test_hook(NULL,NULL);
	if(!__atomic_load_n(&fixture.hook_called,__ATOMIC_ACQUIRE))
		__atomic_store_n(&fixture.io.write_release,true,__ATOMIC_RELEASE);
	if(writer_started)check(!selftest_task_join(writer_task,NULL),
		"join the pre-drain writer after unmount releases it");
	else if(writer_task)task_free(writer_task);
	writer_task=NULL;
	check(!result&&fixture.result==0&&fixture.written==1&&
		writeback_global_dirty_pages()==baseline,
		"unmount's second scope barrier drains a write completed after the first barrier");
	if(writeback_global_dirty_pages()!=baseline)
		(void)writeback_global_sync_scope(mount->fs);
	mounted=false;
done:
	filesystem_set_umount_sync_test_hook(NULL,NULL);
	if(writer_task){
		__atomic_store_n(&fixture.io.write_release,true,__ATOMIC_RELEASE);
		if(writer_started)selftest_task_join(writer_task,NULL);
		else task_free(writer_task);
	}
	if(fixture.writer)file_unref(fixture.writer);
	if(mounted)check(run_umount_bounded(mount,false,&result)&&!result,
		"clean up the pre-drain writeback race fixture");
	if(mount)file_unref(mount);
}

static void post_drain_release(void*private){
	post_drain_fixture*fixture=private;
	filesystem*fs=fixture->fs;
	__atomic_store_n(&fixture->released,true,__ATOMIC_RELEASE);
	__atomic_store_n(&fs->f_writeback_ref,false,__ATOMIC_RELEASE);
	filesystem_unref(fs);
}

static int post_drain_entry(void*private){
	post_drain_fixture*fixture=private;
	fixture->writes++;
	return 0;
}

static void post_drain_mark(void*private){
	post_drain_fixture*fixture=private;
	fixture->called=true;
	filesystem_ref(fixture->fs);
	__atomic_store_n(&fixture->fs->f_writeback_ref,true,__ATOMIC_RELEASE);
	fixture->fs->f_writeback.release=post_drain_release;
	fixture->result=writeback_global_mark_dirty_scope(&fixture->fs->f_writeback,
		1,post_drain_entry,fixture,fixture->fs);
}

static void unmount_post_drain_admission_test(void){
	file*mount=NULL;
	post_drain_fixture fixture={0};
	unsigned baseline=writeback_global_dirty_pages();
	bool mounted=false;
	check(file_open(NULL,&mount,"/usr/lib",FILE_READ)==0,
		"open a mount point for the post-drain admission fixture");
	if(!mount)return;
	if(filesystem_mount(mount,"tmpfs","writeback-post-drain",NULL,NULL)!=0){
		check(false,"mount the post-drain admission fixture");
		file_unref(mount);
		return;
	}
	mounted=true;
	fixture.fs=mount->fs;
	filesystem_set_umount_sync_test_hook(post_drain_mark,&fixture);
	int result;
	check(run_umount_bounded(mount,false,&result),
		"run post-drain unmount in a bounded worker");
	check(!result,
		"post-drain dirtying is flushed before root release");
	filesystem_set_umount_sync_test_hook(NULL,NULL);
	check(fixture.called&&fixture.result==0&&
		writeback_global_dirty_pages()==baseline,
		"post-drain writeback is covered by the second scope barrier");
	if(writeback_global_dirty_pages()!=baseline)
		(void)writeback_global_sync_scope(fixture.fs);
	if(!result)mounted=false;
	if(result==EBUSY){
		check(!writeback_global_sync_scope(fixture.fs),
			"drain the post-drain entry before retrying unmount");
		if(!__atomic_load_n(&fixture.released,__ATOMIC_ACQUIRE)){
			__atomic_store_n(&fixture.fs->f_writeback_ref,false,__ATOMIC_RELEASE);
			filesystem_unref(fixture.fs);
		}
		check(run_umount_bounded(mount,false,&result)&&!result,
			"retry unmount after the post-drain entry drains");
		mounted=false;
	}
	if(mounted)check(run_umount_bounded(mount,false,&result)&&!result,
		"clean up the post-drain admission fixture");
	if(mount)file_unref(mount);
}

static void post_drain_write(void*private){
	post_drain_fixture*fixture=private;
	char data='x';
	size_t written=0;
	fixture->called=true;
	fixture->result=file_write(fixture->writer,&data,1,&written);
	fixture->writes=(unsigned)written;
}

static void write_admission_race_test(void){
	file*mount=NULL;
	post_drain_fixture fixture={0};
	unsigned baseline=writeback_global_dirty_pages();
	int result;
	bool mounted=true;
	check(file_open(NULL,&mount,"/usr/lib",FILE_READ)==0,
		"open a mount point for the write admission race");
	if(!mount)return;
	if(filesystem_mount(mount,"tmpfs","writeback-admission-race",NULL,NULL)!=0){
		check(false,"mount the write admission race fixture");
		file_unref(mount);
		return;
	}
	fixture.fs=mount->fs;
	make_mount_writer(mount,&fixture.writer,&fixture.io);
	check(fixture.writer!=NULL,"open a writer for the admission race");
	if(fixture.writer){
		filesystem_set_umount_sync_test_hook(post_drain_write,&fixture);
		check(run_umount_bounded(mount,false,&result),
			"run the admission race unmount in a bounded worker");
		filesystem_set_umount_sync_test_hook(NULL,NULL);
		if(!result)mounted=false;
		check(!result&&fixture.called&&fixture.result==EBUSY&&fixture.writes==0&&
			writeback_global_dirty_pages()==baseline,
			"a blocked unmount rejects a write before its driver runs");
	}
	if(fixture.writer)file_unref(fixture.writer),fixture.writer=NULL;
	if(mounted&&mount)check(run_umount_bounded(mount,false,&result)&&!result,
		"clean up the admission race fixture");
	file_unref(mount);
}

static void detach_post_drain_mark(void*private){
	post_drain_fixture*fixture=private;
	fixture->called=true;
}

static int detach_failure_entry(void*private){
	post_drain_fixture*fixture=private;
	fixture->writes++;
	return fixture->io.writeback_error;
}

static void detach_failure_mark(void*private){
	post_drain_fixture*fixture=private;
	fixture->called=true;
	fixture->io.writeback_error=EIO;
	fixture->result=writeback_global_mark_dirty_scope(&fixture->entry,1,
		detach_failure_entry,fixture,fixture->fs);
}

static void lazy_detach_admission_test(void){
	file*mount=NULL;
	post_drain_fixture fixture={0};
	bool mounted=false;
	check(file_open(NULL,&mount,"/usr/lib",FILE_READ)==0,
		"open a mount point for the lazy-detach admission fixture");
	if(!mount)return;
	if(filesystem_mount(mount,"tmpfs","writeback-detach",NULL,NULL)!=0){
		check(false,"mount the lazy-detach admission fixture");
		file_unref(mount);
		return;
	}
	mounted=true;
	fixture.fs=mount->fs;
	make_mount_writer(mount,&fixture.writer,&fixture.io);
	check(fixture.writer!=NULL,"open a lazy-detach writer handle");
	filesystem_set_umount_detach_test_hook(detach_post_drain_mark,&fixture);
	int result;
	check(run_umount_bounded(mount,true,&result),
		"run lazy detach in a bounded worker");
	check(!result,
		"lazy detach completes after its scoped writeback drain");
	filesystem_set_umount_detach_test_hook(NULL,NULL);
	char data='y';
	size_t written=0;
	if(!result)fixture.result=file_write(fixture.writer,&data,1,&written);
	check(fixture.called&&fixture.result==0&&written==1,
		"lazy detach permits an existing handle to write after release");
	if(!result)check(!writeback_global_sync_scope(fixture.fs)&&
		writeback_global_dirty_pages()==0,
		"lazy-detached writeback drains through the surviving filesystem");
	if(!result)mounted=false;
	if(mounted)check(run_umount_bounded(mount,true,&result)&&!result,
		"clean up the lazy-detach admission fixture");
	if(fixture.writer)file_unref(fixture.writer);
	if(mount)file_unref(mount);
}

static void lazy_detach_rollback_test(void){
	file*mount=NULL;
	filesystem*lookup=NULL;
	post_drain_fixture fixture={0};
	file*root;
	unsigned baseline=writeback_global_dirty_pages();
	int result,fs_refs,root_refs;
	bool mounted=false;
	check(file_open(NULL,&mount,"/usr/lib",FILE_READ)==0,
		"open a mount point for the lazy-detach rollback fixture");
	if(!mount)return;
	if(filesystem_mount(mount,"tmpfs","writeback-detach-rollback",NULL,NULL)!=0){
		check(false,"mount the lazy-detach rollback fixture");
		file_unref(mount);
		return;
	}
	mounted=true;
	fixture.fs=mount->fs;
	root=fixture.fs->mount;
	fs_refs=fixture.fs->refcnt;
	root_refs=root?root->refcnt:0;
	fixture.io.writeback_error=EIO;
	check(!writeback_global_mark_dirty_scope(&fixture.entry,1,
		detach_failure_entry,&fixture,fixture.fs),
		"queue a failing entry before the first detach barrier");
	check(run_umount_bounded(mount,true,&result),
		"run lazy detach with a failing first scoped barrier");
	check(result==EIO&&filesystem_lookup_mount_checked("/usr/lib",&lookup)==0&&
		lookup==fixture.fs&&fixture.fs->mount==root&&
		(!root||root->refcnt==root_refs),
		"a first-barrier failure leaves the namespace mounted");
	if(lookup)filesystem_unref(lookup),lookup=NULL;
	check(fixture.fs->refcnt==fs_refs,
		"a first-barrier failure balances filesystem references");
	fixture.io.writeback_error=0;
	check(!writeback_global_sync_scope(fixture.fs)&&
		writeback_global_dirty_pages()==baseline,
		"drain the first-barrier error before the detach retry");
	filesystem_set_umount_detach_test_hook(detach_failure_mark,&fixture);
	check(run_umount_bounded(mount,true,&result),
		"run lazy detach with a failing second scoped barrier");
	filesystem_set_umount_detach_test_hook(NULL,NULL);
	check(result==EIO&&fixture.called&&fixture.result==0&&fixture.writes,
		"the injected second scoped barrier error reaches lazy detach");
	check(filesystem_lookup_mount_checked("/usr/lib",&lookup)==0&&
		lookup==fixture.fs&&fixture.fs->mount==root&&
		(!root||root->refcnt==root_refs),
		"a failed lazy detach restores its namespace and mount root");
	if(lookup)filesystem_unref(lookup),lookup=NULL;
	check(fixture.fs->refcnt==fs_refs,
		"a failed lazy detach balances its filesystem references");
	fixture.io.writeback_error=0;
	check(!writeback_global_sync_scope(fixture.fs)&&
		writeback_global_dirty_pages()==baseline,
		"drain the injected lazy-detach error before retrying");
	check(run_umount_bounded(mount,true,&result)&&!result,
		"retry lazy detach after restoring the namespace");
	if(!result)mounted=false;
	if(mounted)check(run_umount_bounded(mount,true,&result)&&!result,
		"clean up the lazy-detach rollback fixture");
	if(mount)file_unref(mount);
}
#endif

typedef struct unmount_busy_fixture{
	file*mount;
	filesystem*fs;
	writeback_entry entry;
	volatile bool stop,started,completed;
	volatile unsigned writes;
	int result;
}unmount_busy_fixture;

static int unmount_busy_entry(void*private){
	unmount_busy_fixture*fixture=private;
	__atomic_add_fetch(&fixture->writes,1,__ATOMIC_RELAXED);
	if(!__atomic_load_n(&fixture->stop,__ATOMIC_ACQUIRE)){
		task_msleep(1);
		if(!__atomic_load_n(&fixture->stop,__ATOMIC_ACQUIRE))
			return writeback_global_mark_dirty_scope(&fixture->entry,1,
				unmount_busy_entry,fixture,fixture->fs);
	}
	return 0;
}

static int unmount_busy_worker(void*private){
	unmount_busy_fixture*fixture=private;
	__atomic_store_n(&fixture->started,true,__ATOMIC_RELEASE);
	fixture->result=filesystem_umount(fixture->mount);
	__atomic_store_n(&fixture->completed,true,__ATOMIC_RELEASE);
	return 0;
}

static void unmount_busy_test(void){
	file*mount=NULL;
	filesystem*held=NULL;
	task*worker=NULL;
	unmount_busy_fixture fixture={0};
	uint64_t deadline;
	bool mounted=false,worker_started=false;
	check(file_open(NULL,&mount,"/usr/lib",FILE_READ)==0,
		"open a mount point for the unmount busy barrier fixture");
	if(!mount)return;
	if(filesystem_mount(mount,"tmpfs","writeback-unmount-busy",NULL,NULL)!=0){
		check(false,"mount the unmount busy barrier fixture");
		file_unref(mount);
		return;
	}
	mounted=true;
	fixture.mount=mount,fixture.fs=mount->fs;
	held=filesystem_ref(fixture.fs);
	check(!writeback_global_mark_dirty_scope(&fixture.entry,1,
		unmount_busy_entry,&fixture,fixture.fs),
		"admit a continuously redirtying unmount entry");
	worker=task_create_kernel_ex("writeback-unmount-busy",
		unmount_busy_worker,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(worker)worker_started=!task_start(worker);
	check(worker_started,"start the unmount busy barrier worker");
	if(worker_started){
		deadline=timer_read_milliseconds()+500;
		while(!__atomic_load_n(&fixture.completed,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)task_msleep(1);
		check(__atomic_load_n(&fixture.completed,__ATOMIC_ACQUIRE)&&
			fixture.result==EBUSY,
			"unmount rejects external references before an unbounded barrier");
	}
	__atomic_store_n(&fixture.stop,true,__ATOMIC_RELEASE);
	if(worker_started)check(!selftest_task_join(worker,NULL),
		"join the unmount busy barrier worker");
	else if(worker)task_free(worker);
	check(!writeback_global_sync_scope(fixture.fs),
		"drain the stopped unmount busy entry");
	if(held)filesystem_unref(held),held=NULL;
	if(mounted){
		check(run_umount_bounded(mount,false,&fixture.result)&&!fixture.result,
			"unmount the recovered busy fixture");
		mounted=false;
	}
	if(mount)file_unref(mount);
}

typedef struct scoped_barrier_writer_fixture{
	file*writer;
	file*target;
	volatile bool stop,writer_started,barrier_done;
	volatile unsigned writes;
	int barrier_result;
}scoped_barrier_writer_fixture;

static int scoped_barrier_writer(void*private){
	scoped_barrier_writer_fixture*fixture=private;
	char data='x';
	__atomic_store_n(&fixture->writer_started,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&fixture->stop,__ATOMIC_ACQUIRE)){
		size_t written=0;
		(void)file_write(fixture->writer,&data,1,&written);
		__atomic_add_fetch(&fixture->writes,1,__ATOMIC_RELAXED);
		task_msleep(1);
	}
	return 0;
}

static int scoped_barrier_fsync(void*private){
	scoped_barrier_writer_fixture*fixture=private;
	fixture->barrier_result=file_fsync(fixture->target,0,INT64_MAX,false);
	__atomic_store_n(&fixture->barrier_done,true,__ATOMIC_RELEASE);
	return 0;
}

static void scoped_barrier_foreign_writer_test(void){
	filesystem*writer_fs=NULL,*target_fs=NULL;
	file*writer=NULL,*target=NULL;
	file_fixture writer_fixture={0},target_fixture={0};
	scoped_barrier_writer_fixture fixture={0};
	task*writer_task=NULL,*barrier_task=NULL;
	uint64_t deadline;
	bool writer_started=false,barrier_started=false;
	check((writer_fs=filesystem_new())!=NULL&&
		(target_fs=filesystem_new())!=NULL&&
		(writer=file_new())!=NULL&&(target=file_new())!=NULL,
		"allocate independent filesystems for the scoped barrier race");
	if(!writer_fs||!target_fs||!writer||!target)goto done;
	writer_fs->drv=&file_sync_driver;
	writer_fs->userdata=&writer_fixture;
	target_fs->drv=&file_sync_driver;
	target_fs->userdata=&target_fixture;
	writer->fs=filesystem_ref(writer_fs),writer->userdata=&writer_fixture;
	target->fs=filesystem_ref(target_fs),target->userdata=&target_fixture;
	writer->flags=target->flags=FILE_RW;
	fixture.writer=writer,fixture.target=target;
	writer_task=task_create_kernel_ex("writeback-foreign-scope",
		scoped_barrier_writer,&fixture,TASK_PRIORITY_DEFAULT,false);
	barrier_task=task_create_kernel_ex("writeback-scoped-fsync",
		scoped_barrier_fsync,&fixture,TASK_PRIORITY_DEFAULT,false);
	if(writer_task)writer_started=!task_start(writer_task);
	check(writer_started,"start a writer on the foreign filesystem scope");
	if(writer_started){
		deadline=timer_read_milliseconds()+500;
		while(!__atomic_load_n(&fixture.writer_started,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)task_msleep(1);
	}
	if(barrier_task)barrier_started=!task_start(barrier_task);
	check(barrier_started,"start the scoped fsync while the foreign scope writes");
	if(barrier_started){
		deadline=timer_read_milliseconds()+500;
		while(!__atomic_load_n(&fixture.barrier_done,__ATOMIC_ACQUIRE)&&
			timer_read_milliseconds()<deadline)task_msleep(1);
		check(__atomic_load_n(&fixture.barrier_done,__ATOMIC_ACQUIRE)&&
			fixture.barrier_result==0,
			"a foreign scope writer cannot starve this filesystem's fsync");
	}
	__atomic_store_n(&fixture.stop,true,__ATOMIC_RELEASE);
	if(writer_started)check(!selftest_task_join(writer_task,NULL),
		"join the foreign scope writer");
	else if(writer_task)task_free(writer_task);
	if(barrier_started)check(!selftest_task_join(barrier_task,NULL),
		"join the scoped fsync worker");
	else if(barrier_task)task_free(barrier_task);
	if(writer_fs)(void)writeback_global_sync_scope(writer_fs);
	if(target_fs)(void)writeback_global_sync_scope(target_fs);
	done:
	if(writer)file_unref(writer);
	if(target)file_unref(target);
	if(writer_fs)filesystem_unref(writer_fs);
	if(target_fs)filesystem_unref(target_fs);
}

static void unmount_error_isolation_test(void){
	file*mount=NULL;
	writeback_entry pending={0};
	file_fixture fixture={.writeback_error=EIO};
	unsigned baseline=writeback_global_dirty_pages();
	bool mounted=false;
	int result=0;
	check(file_open(NULL,&mount,"/usr/lib",FILE_READ)==0,
		"open a mount point for unmount error isolation");
	if(!mount)return;
	if(filesystem_mount(mount,"tmpfs","writeback-unmount-error",NULL,NULL)!=0){
		check(false,"mount the unmount error fixture");
		file_unref(mount);
		return;
	}
	mounted=true;
	check(!writeback_global_mark_dirty(&pending,1,switchable_entry,&fixture),
		"admit unrelated failing writeback before unmount");
	check(run_umount_bounded(mount,false,&result),
		"run unrelated-error unmount in a bounded worker");
	check(!result,"unmount ignores an unrelated filesystem writeback error");
	if(!result)mounted=false;
	fixture.writeback_error=0;
	check(!writeback_global_sync()&&
		writeback_global_dirty_pages()==baseline,
		"unrelated writeback recovers after scoped unmount");
	if(mounted){
		check(run_umount_bounded(mount,false,&result)&&!result,
			"clean up the failed unmount fixture");
		mounted=false;
	}
	file_unref(mount);
}

static void ops_write_path_test(void){
	filesystem*fs=NULL;
	file*fo=NULL;
	file_fixture fixture={0};
	char data='x';
	size_t written=0;
	unsigned baseline=writeback_global_dirty_pages();
	int fsync_result;
	check((fs=filesystem_new())!=NULL&&(fo=file_new())!=NULL,
		"allocate an ops-backed writeback fixture");
	if(!fs||!fo)goto done;
	fs->drv=&file_fallback_driver;
	fs->userdata=&fixture;
	fo->fs=filesystem_ref(fs);
	fo->ops=&file_fixture_ops;
	fo->userdata=&fixture;
	fo->flags=FILE_RW;
	check(!file_write(fo,&data,1,&written)&&written==1&&
		writeback_global_dirty_pages()==baseline+1,
		"an ops-backed write enters delayed writeback");
	check(run_fsync_bounded(fo,&fsync_result)&&!fsync_result&&fixture.fsyncs>=2&&
		writeback_global_dirty_pages()==baseline,
		"fsync drains an ops-backed writeback entry");
done:
	if(fo)file_unref(fo);
	if(fs)filesystem_unref(fs);
}

static void filesystem_sync_path_test(void){
	filesystem*fs=NULL;
	file*fo=NULL,*other=NULL;
	file_fixture fixture={0};
	char data='x';
	size_t written=0,other_written=0;
	unsigned baseline=writeback_global_dirty_pages();
	int fsync_result;
	check((fs=filesystem_new())!=NULL&&(fo=file_new())!=NULL&&
		(other=file_new())!=NULL,
		"allocate a filesystem-wide sync fixture");
	if(!fs||!fo||!other)goto done;
	fs->drv=&file_sync_driver;
	fs->userdata=&fixture;
	fo->fs=filesystem_ref(fs);
	fo->userdata=&fixture;
	fo->flags=FILE_RW;
	other->fs=filesystem_ref(fs);
	other->userdata=&fixture;
	other->flags=FILE_RW;
	check(!file_write(fo,&data,1,&written)&&written==1&&
		!file_write(other,&data,1,&other_written)&&other_written==1&&
		writeback_global_dirty_pages()==baseline+2,
		"filesystem-wide writes share one delayed flush entry");
	fixture.fsyncs=0;
	check(run_fsync_bounded(fo,&fsync_result)&&!fsync_result&&fixture.fsyncs==2&&
		writeback_global_dirty_pages()==baseline,
		"fsync coalesces filesystem-wide writes before the direct sync");
done:
	if(other)file_unref(other);
	if(fo)file_unref(fo);
	if(fs)filesystem_unref(fs);
}

static void filesystem_entry_lifetime_test(void){
	filesystem*fs=NULL;
	file*fo=NULL;
	file_fixture fixture={0};
	char data='x';
	size_t written=0;
	unsigned baseline=writeback_global_dirty_pages();
	check((fs=filesystem_new())!=NULL&&(fo=file_new())!=NULL,
		"allocate a detached filesystem writeback fixture");
	if(!fs||!fo)goto done;
	fs->drv=&file_sync_driver;
	fs->userdata=&fixture;
	fo->fs=filesystem_ref(fs);
	fo->userdata=&fixture;
	fo->flags=FILE_RW;
	check(!file_write(fo,&data,1,&written)&&written==1&&
		writeback_global_dirty_pages()==baseline+1,
		"detached filesystem write queues a whole-filesystem flush");
	file_unref(fo),fo=NULL;
	check(!writeback_global_sync_scope(fs),
		"scoped sync drains a filesystem entry after its file closes");
	check(fixture.fsyncs==1&&writeback_global_dirty_pages()==baseline,
		"filesystem writeback survives the file lifetime");
done:
	if(fo)file_unref(fo);
	if(fs)filesystem_unref(fs);
}

static void file_error_path_test(void){
	filesystem*fs=NULL;
	filesystem*other_fs=NULL;
	file*fo=NULL;
	file*other=NULL;
	file_fixture fixture={.writeback_error=EIO};
	file_fixture other_fixture={.writeback_error=EIO};
	char data='x';
	size_t written=0;
	unsigned baseline=writeback_global_dirty_pages();
	int fsync_result;
	check((fs=filesystem_new())!=NULL&&(fo=file_new())!=NULL&&
		(other_fs=filesystem_new())!=NULL&&(other=file_new())!=NULL,
		"allocate a VFS writeback error fixture");
	if(!fs||!fo||!other_fs||!other){
		if(other)file_unref(other);
		if(other_fs)filesystem_unref(other_fs);
		if(fo)file_unref(fo);
		if(fs)filesystem_unref(fs);
		return;
	}
	check(!set_property("DirtyExpireMillis",60000)&&
		!set_property("DirtyWritebackMillis",60000),
		"hold the file error fixture until fsync runs");
	fs->drv=&file_sync_driver;
	fs->userdata=&fixture;
	fo->fs=filesystem_ref(fs);
	fo->userdata=&fixture;
	fo->type=FILE_NORMAL;
	fo->flags=FILE_RW;
	other_fs->drv=&file_fallback_driver;
	other->fs=filesystem_ref(other_fs);
	other->userdata=&other_fixture;
	other->type=FILE_NORMAL;
	other->flags=FILE_RW;
	check(!file_write(fo,&data,1,&written)&&written==1,
		"a VFS write admits the error fixture");
	written=0;
	check(!file_write(other,&data,1,&written)&&written==1&&
		writeback_global_dirty_pages()==baseline+2,
		"an unrelated filesystem write is admitted");
	check(run_fsync_bounded(fo,&fsync_result)&&fsync_result==EIO&&
		fixture.fsyncs>=WRITEBACK_MAX_RETRIES,
		"fsync reports an asynchronous writeback error");
	fixture.writeback_error=0;
	check(!writeback_global_sync_scope(fs)&&
		writeback_global_dirty_pages()==baseline+1&&other_fixture.fsyncs==0,
		"a terminal filesystem writeback error releases its queued reference");
	check(!file_fsync(fo,0,INT64_MAX,false),
		"fsync does not repeat an error it already reported");
	other_fixture.writeback_error=0;
	check(!writeback_global_sync_scope(other_fs)&&
		writeback_global_dirty_pages()==baseline,
		"the unrelated filesystem can recover independently");
	file_unref(other);
	filesystem_unref(other_fs);
	file_unref(fo);
	filesystem_unref(fs);
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

static void file_async_error_path_test(void){
	filesystem*fs=NULL;
	file*fo=NULL;
	file_fixture fixture={.fail_writebacks=1};
	char data='x';
	size_t written=0;
	unsigned baseline;
	uint64_t deadline;
	check(!writeback_global_sync(),
		"drain earlier writes before the asynchronous file error test");
	baseline=writeback_global_dirty_pages();
	check(!set_property("DirtyExpireMillis",1)&&
		!set_property("DirtyWritebackMillis",1),
		"schedule the file error fixture for background writeback");
	check((fs=filesystem_new())!=NULL&&(fo=file_new())!=NULL,
		"allocate an asynchronous VFS writeback fixture");
	if(!fs||!fo)goto done;
	fs->drv=&file_sync_driver;
	fs->userdata=&fixture;
	fo->fs=filesystem_ref(fs);
	fo->userdata=&fixture;
	fo->type=FILE_NORMAL;
	fo->flags=FILE_RW;
	check(!file_write(fo,&data,1,&written)&&written==1,
		"a VFS write enters background writeback");
	deadline=timer_read_milliseconds()+selftest_wait_budget();
	while((__atomic_load_n(&fixture.fsyncs,__ATOMIC_ACQUIRE)<2||
		writeback_global_dirty_pages()!=baseline)&&
		timer_read_milliseconds()<deadline)task_msleep(1);
	check(__atomic_load_n(&fixture.fsyncs,__ATOMIC_ACQUIRE)==2&&
		writeback_global_dirty_pages()==baseline,
		"background writeback succeeds after one failed attempt");
	check(file_fsync(fo,0,INT64_MAX,false)==EIO,
		"fsync reports an asynchronous error after its retry succeeds");
	check(!file_fsync(fo,0,INT64_MAX,false),
		"fsync consumes the asynchronous writeback error once");
done:
	if(fs&&fo)(void)writeback_global_sync_scope(fs);
	if(fo)file_unref(fo);
	if(fs)filesystem_unref(fs);
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}

static void admission_fallback_test(void){
	filesystem*fs=NULL;
	file*fo=NULL;
	writeback_entry blocker={0};
	file_fixture fixture={0};
	char data='x';
	size_t written=0;
	unsigned value=0;
	check(!set_property("DirtyLimitPages",1)&&
		!writeback_global_mark_dirty(&blocker,1,write_entry,&value),
		"fill the global dirty limit before a VFS write");
	if(!blocker.queued)goto restore;
	check((fs=filesystem_new())!=NULL&&(fo=file_new())!=NULL,
		"allocate an admission fallback fixture");
	if(!fs||!fo)goto done;
	fs->drv=&file_fallback_driver;
	fo->fs=filesystem_ref(fs);
	fo->userdata=&fixture;
	fo->type=FILE_NORMAL;
	fo->flags=FILE_RW;
	check(!file_write(fo,&data,1,&written)&&written==1&&fixture.fsyncs==1,
		"a limit-hit VFS write uses the complete synchronous flush callback");
done:
	if(fo)file_unref(fo);
	if(fs)filesystem_unref(fs);
	(void)writeback_global_sync();
restore:
	(void)set_property("DirtyLimitPages",WRITEBACK_DEFAULT_LIMIT_PAGES);
}

#ifdef CONFIG_FULL_SELFTEST
typedef struct reboot_sync_fixture{
	bool flushed;
}reboot_sync_fixture;

static int reboot_sync_failure(filesystem*fs){
	(void)fs;
	return EIO;
}
static void reboot_sync_probe(kern_reboot_notify_data*data){
	reboot_sync_fixture*fixture=data->data;
	fixture->flushed=!writeback_global_dirty_pages();
}

static void reboot_sync_test(void){
	writeback_entry entry={0};
	reboot_sync_fixture fixture={0};
	unsigned value=0;
	int result;
	kern_reboot_notify_test_no_action(true);
	(void)set_property("DirtyExpireMillis",60000);
	(void)set_property("DirtyWritebackMillis",60000);
	check(!kern_reboot_notify_register(REBOOT_PRIO_PRE,reboot_sync_probe,&fixture),
		"register a production reboot-path writeback probe");
	check(!writeback_global_mark_dirty(&entry,1,write_entry,&value),
		"admit dirty data before an orderly reboot or poweroff");
	filesystem_set_sync_test_hook(reboot_sync_failure);
	result=kern_reboot_with(REBOOT_SUSPEND,NULL,0);
	filesystem_set_sync_test_hook(NULL);
	kern_reboot_notify_test_no_action(false);
	(void)kern_reboot_notify_unregister(REBOOT_PRIO_PRE,reboot_sync_probe,&fixture);
	check(result==ENOTSUP&&fixture.flushed&&value==1,
		"reboot continues after a filesystem sync error and flushes writeback");
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
}
#endif

static int writeback_selftest(void){
	passed=failed=0;
	settings_test();
	domain_policy_rearm_test();
	delayed_test();
	limit_test();
	redirty_test();
	redirty_accounting_test();
	barrier_test();
	inflight_rearm_test();
	retry_timer_test();
	error_test();
	production_path_test();
	fsync_inflight_test();
#ifdef CONFIG_FULL_SELFTEST
	unmount_post_drain_admission_test();
	write_admission_race_test();
	unmount_pre_drain_write_test();
	lazy_detach_admission_test();
	lazy_detach_rollback_test();
#endif
	unmount_busy_test();
	scoped_barrier_foreign_writer_test();
	unmount_error_isolation_test();
	ops_write_path_test();
	filesystem_sync_path_test();
	filesystem_entry_lifetime_test();
	file_error_path_test();
	file_async_error_path_test();
	admission_fallback_test();
#ifdef CONFIG_FULL_SELFTEST
	reboot_sync_test();
#endif
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
	(void)set_property("DirtyLimitPages",WRITEBACK_DEFAULT_LIMIT_PAGES);
	log_info("writeback self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(writeback,"writeback",
	"delayed dirty-page writeback and bounded admission",writeback_selftest,SELFTEST_DEFAULT);
