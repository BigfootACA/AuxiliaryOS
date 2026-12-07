/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "writeback-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/writeback.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>

static unsigned passed,failed,writes;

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
	check(!get_property("DirtyExpireMillis",&value)&&value==WRITEBACK_DEFAULT_EXPIRE_MSECS,
		"dirty expiry is exposed with the two-second default");
	check(!get_property("DirtyWritebackMillis",&value)&&value==WRITEBACK_DEFAULT_INTERVAL_MSECS,
		"writeback interval is exposed with the two-second default");
	check(!get_property("DirtyLimitPages",&value)&&value==WRITEBACK_DEFAULT_LIMIT_PAGES,
		"dirty page limit is exposed with a finite default");
	check(set_property("DirtyExpireMillis",0)==EINVAL&&set_property("DirtyWritebackMillis",600001)==EINVAL&&
		set_property("DirtyLimitPages",0)==EINVAL,
		"invalid expiry, interval and limit values are rejected");
}

static void delayed_test(void){
	writeback_domain wb={0};
	writeback_entry entry={0};
	unsigned value=0;
	check(!writeback_init(&wb),"initialize a writeback domain");
	if(!wb.queue)return;
	writes=0;
	check(!writeback_mark_dirty(&wb,&entry,1,write_entry,&value)&&writeback_dirty_pages(&wb)==1,
		"dirty entry is admitted and charged");
	check(!writeback_mark_dirty(&wb,&entry,1,write_entry,&value)&&writeback_dirty_pages(&wb)==1,
		"redirtying an entry does not double charge it");
	check(value==0,"dirty data is not written synchronously");
	uint64_t deadline=timer_read_milliseconds()+dirty_expire_msecs()+1000;
	while(value==0&&timer_read_milliseconds()<deadline)task_msleep(1);
	check(value==1&&writeback_dirty_pages(&wb)==0,"expired dirty data is written by the timer");
	check(!writeback_destroy(&wb),"a drained domain can be destroyed");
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

static void error_test(void){
	writeback_domain wb={0};
	writeback_entry entry={0};
	unsigned value=0;
	check(!set_property("DirtyLimitPages",1)&&!writeback_init(&wb),
		"initialize the writeback error fixture");
	if(!wb.queue)return;
	check(!writeback_mark_dirty(&wb,&entry,1,failing_entry,&value),"admit a failing dirty page");
	check(writeback_sync(&wb)==EIO&&value==WRITEBACK_MAX_RETRIES&&
		writeback_error_sequence(&wb)==WRITEBACK_MAX_RETRIES&&
		writeback_last_error(&wb)==EIO&&writeback_has_dirty(&wb),
		"writeback errors retain the dirty entry and stop at a bounded retry");
	check(writeback_destroy(&wb)==EBUSY,"a domain with failed dirty data cannot be destroyed");
	entry.write=write_entry;
	check(!writeback_retry(&wb,&entry)&&!writeback_sync(&wb)&&value==WRITEBACK_MAX_RETRIES+1&&
		!writeback_has_dirty(&wb),"explicit recovery retries a terminal entry");
	check(!writeback_destroy(&wb),"the recovered domain can be destroyed");
}

static int writeback_selftest(void){
	passed=failed=0;
	settings_test();
	delayed_test();
	limit_test();
	redirty_test();
	error_test();
	(void)set_property("DirtyExpireMillis",WRITEBACK_DEFAULT_EXPIRE_MSECS);
	(void)set_property("DirtyWritebackMillis",WRITEBACK_DEFAULT_INTERVAL_MSECS);
	(void)set_property("DirtyLimitPages",WRITEBACK_DEFAULT_LIMIT_PAGES);
	log_info("writeback self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(writeback,"writeback",
	"delayed dirty-page writeback and bounded admission",writeback_selftest,SELFTEST_DEFAULT);
