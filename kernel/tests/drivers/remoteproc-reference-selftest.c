/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/remoteproc/remoteproc.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/tests/selftest.h>
#include<stdio.h>

static int load(remoteproc*rproc,const firmware*fw){(void)rproc;(void)fw;return 0;}
static int noop(remoteproc*rproc){(void)rproc;return 0;}
static const remoteproc_ops ops={.load=load,.start=noop,.stop=noop};

static bool sysfs_text(const char*path,const char*expected){
	file*fo=NULL;
	char buffer[64];
	size_t done=0;
	bool match;
	if(file_open(NULL,&fo,path,FILE_READ)!=0)return false;
	if(file_read(fo,buffer,sizeof(buffer)-1U,&done)!=0)done=0;
	file_unref(fo);
	buffer[done]=0;
	match=!strcmp(buffer,expected);
	if(!match)log_error("%s contains '%s' instead of '%s'",path,buffer,expected);
	return match;
}

static bool bus_text(const char*name,const char*expected){
	uint64_t value[64];
	size_t length=0;
	const char*text;
	int r;
	r=ipcbus_kproperty_get("/kernel/remoteproc/remoteproc-reference-test",
		name,value,sizeof(value),&length,NULL);
	if(r)return false;
	text=ipcbus_view_string(ipcbus_view_root(value,length,NULL),NULL);
	if(text&&!strcmp(text,expected))return true;
	log_error("ipcbus %s contains '%s' instead of '%s'",name,text?text:"",expected);
	return false;
}

static int remoteproc_reference_selftest(void){
	device dev={0};
	remoteproc rproc,*first=NULL,*second=NULL;
	uint64_t value[64];
	size_t length=0;
	unsigned passed=0,failed=0;
	int error=0;
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	check(!remoteproc_get_by_device(&dev)&&errno==ENOENT,"reject an unpublished remote processor");
	error=remoteproc_init(&rproc,&dev,"remoteproc-reference-test",&ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_register(&rproc);
	check(!error,"register a processor without starting firmware");
	if(error)return error;
	check(sysfs_text("/sys/class/remoteproc/remoteproc-reference-test/name",
			 "remoteproc-reference-test\n"),
	      "publish the processor name under /sys/class/remoteproc");
	check(bus_text("Name","remoteproc-reference-test"),
	      "publish the processor name on ipcbus");
	check(sysfs_text("/sys/class/remoteproc/remoteproc-reference-test/state",
			 "offline\n"),
	      "an unstarted processor reports the offline state");
	check(bus_text("State","offline"),"ipcbus reports the offline state");
	check(remoteproc_boot(&rproc)==ENOENT,"a missing firmware is not silently accepted");
	check(sysfs_text("/sys/class/remoteproc/remoteproc-reference-test/state",
			 "failed\n"),
	      "a missing firmware leaves the explicit failed state");
	check(bus_text("State","failed"),"ipcbus reports the failed state");
	first=remoteproc_get_by_device(&dev),second=remoteproc_get_by_device(&dev);
	check(first==&rproc&&second==&rproc&&rproc.users==2U,"hold two independent processor references");
	check(remoteproc_unregister(&rproc)==EBUSY&&rproc.registered,
		"keep a referenced processor published during attempted removal");
	remoteproc_put(first);first=NULL;
	check(remoteproc_unregister(&rproc)==EBUSY&&rproc.users==1U,"retain the second consumer reference");
	remoteproc_put(second);second=NULL;
	check(!remoteproc_unregister(&rproc)&&!rproc.registered,"remove the processor after its last reference");
	check(!remoteproc_get_by_device(&dev)&&errno==ENOENT,"lookup cannot return a removed processor");
	file*stale=NULL;
	check(file_open(NULL,&stale,"/sys/class/remoteproc/remoteproc-reference-test/state",
			FILE_READ)==ENOENT&&!stale,
	      "unregister removes the processor's sysfs attributes");
	check(ipcbus_kproperty_get("/kernel/remoteproc/remoteproc-reference-test","State",
			value,sizeof(value),&length,NULL)==ENOENT,
	      "unregister removes the processor's ipcbus view");
	check(!remoteproc_register(&rproc)&&!remoteproc_unregister(&rproc),"republish and remove the same processor cleanly");
	if(rproc.registered)(void)remoteproc_unregister(&rproc);
	log_info("Remoteproc reference self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(remoteproc_reference,"remoteproc-reference","Remote processor consumer references",remoteproc_reference_selftest,SELFTEST_DEFAULT);
