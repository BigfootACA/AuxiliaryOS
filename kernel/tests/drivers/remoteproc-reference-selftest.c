/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/remoteproc/remoteproc.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/tests/selftest.h>
#include<stdio.h>

static int load(remoteproc*rproc,const firmware*fw){(void)rproc;(void)fw;return 0;}
static bool test_firmware_available;
static firmware test_firmware={.data=(const uint8_t*)"x",.size=1};
static unsigned test_start_count,test_stop_count;

static int request_test_firmware(remoteproc*rproc,const firmware**out,
	const char*name){
	(void)rproc;
	if(!test_firmware_available||
		(strcmp(name,"unused.mdt")&&strcmp(name,"corrected.mdt")))return ENOENT;
	*out=&test_firmware;
	return 0;
}

static int start_test_firmware(remoteproc*rproc){
	(void)rproc;
	test_start_count++;
	return 0;
}

static int stop_test_firmware(remoteproc*rproc){
	(void)rproc;
	test_stop_count++;
	return 0;
}

static const remoteproc_ops ops={
	.request_firmware=request_test_firmware,
	.load=load,.start=start_test_firmware,.stop=stop_test_firmware,
};

static bool capture_firmware_error(log_level level,const char*text,size_t len,void*data){
	bool*seen=data;
	static const char diagnostic[]="remoteproc remoteproc-reference-test missing firmware unused.mdt:";
	if(level==LOG_ERROR&&memmem(text,len,diagnostic,sizeof(diagnostic)-1U))*seen=true;
	return true;
}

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

static int sysfs_write_text(const char*path,const char*text){
	file*fo=NULL;
	size_t done=0;
	int r=file_open(NULL,&fo,path,FILE_READ|FILE_WRITE);
	if(r)return r;
	r=file_write(fo,text,strlen(text),&done);
	file_unref(fo);
	return r?:done==strlen(text)?0:EIO;
}

static bool remoteproc_sysfs_text(const remoteproc*rproc,const char*name,
	const char*expected){
	char path[128];
	if(snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/%s",
		rproc->index,name)>=(int)sizeof(path))return false;
	return sysfs_text(path,expected);
}

static bool bus_text_at(const char*path,const char*name,const char*expected){
	uint64_t value[64];
	size_t length=0;
	const char*text;
	int r;
	r=ipcbus_kproperty_get(path,name,value,sizeof(value),&length,NULL);
	if(r)return false;
	text=ipcbus_view_string(ipcbus_view_root(value,length,NULL),NULL);
	if(text&&!strcmp(text,expected))return true;
	log_error("ipcbus %s contains '%s' instead of '%s'",name,text?text:"",expected);
	return false;
}

static bool bus_text(const char*name,const char*expected){
	return bus_text_at("/kernel/remoteproc/remoteproc-reference-test",name,expected);
}

static int remoteproc_reference_selftest(void){
	device dev={0};
	remoteproc rproc,*first=NULL,*second=NULL;
	uint64_t value[64];
	size_t length=0;
	bool firmware_error=false;
	log_backend*backend=NULL;
	unsigned passed=0,failed=0;
	int error=0;
	test_firmware_available=false;
	test_start_count=test_stop_count=0;
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	check(!remoteproc_get_by_device(&dev)&&errno==ENOENT,"reject an unpublished remote processor");
	error=remoteproc_init(&rproc,&dev,"remoteproc-reference-test",&ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_register(&rproc);
	check(!error,"register a processor without starting firmware");
	if(error)return error;
	check(remoteproc_sysfs_text(&rproc,"name","remoteproc-reference-test\n"),
	      "publish the processor name under /sys/class/remoteproc");
	check(bus_text("Name","remoteproc-reference-test"),
	      "publish the processor name on ipcbus");
	check(remoteproc_sysfs_text(&rproc,"state","offline\n"),
	      "an unstarted processor reports the offline state");
	check(remoteproc_sysfs_text(&rproc,"firmware","unused.mdt\n"),
	      "publish the selected firmware name");
	check(remoteproc_sysfs_text(&rproc,"recovery","enabled\n"),
	      "enable recovery by default");
	check(remoteproc_sysfs_text(&rproc,"coredump","disabled\n"),
	      "disable coredumps by default");
	{
		char path[128];
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/firmware",
			rproc.index);
		check(!sysfs_write_text(path,"foo/bar.mdt\n")&&
			remoteproc_sysfs_text(&rproc,"firmware","foo/bar.mdt\n"),
			"accept a Linux firmware path while offline");
		check(sysfs_write_text(path,"unused.mdt\n")==0,
			"restore the reference firmware selection");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/recovery",
			rproc.index);
		check(!sysfs_write_text(path,"disabled\n")&&
			remoteproc_sysfs_text(&rproc,"recovery","disabled\n"),
			"disable recovery through its Linux store");
		check(!sysfs_write_text(path,"enabled\n")&&
			remoteproc_sysfs_text(&rproc,"recovery","enabled\n"),
			"enable recovery through its Linux store");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/coredump",
			rproc.index);
		check(!sysfs_write_text(path,"inline\n")&&
			remoteproc_sysfs_text(&rproc,"coredump","inline\n"),
			"select inline coredumps through sysfs");
		check(!sysfs_write_text(path,"enabled\n")&&
			remoteproc_sysfs_text(&rproc,"coredump","enabled\n"),
			"enable coredumps through sysfs");
		check(sysfs_write_text(path,"bogus\n")==EINVAL,
			"reject an invalid coredump mode");
	}
	check(bus_text("State","offline"),"ipcbus reports the offline state");
	backend=log_register_flush_cb_no_replay(
		"remoteproc-firmware-error",LOG_ERROR,capture_firmware_error,&firmware_error);
	check(backend!=NULL,"capture the missing firmware diagnostic");
	error=backend?remoteproc_boot(&rproc):EIO;
	if(backend)log_unregister_flush_cb(backend),backend=NULL;
	check(error==ENOENT,"a missing firmware is not silently accepted");
	check(firmware_error,"the missing firmware error names the requested image");
	check(remoteproc_sysfs_text(&rproc,"state","failed\n"),
	      "a missing firmware leaves the explicit failed state");
	check(bus_text("State","failed"),"ipcbus reports the failed state");
	{
		char path[128];
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/state",
			rproc.index);
		check(sysfs_write_text(path,"stop\n")==EINVAL&&
			remoteproc_sysfs_text(&rproc,"state","failed\n"),
			"stop rejects a failed processor like Linux");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/firmware",
			rproc.index);
		check(!sysfs_write_text(path,"corrected.mdt\n")&&
			remoteproc_sysfs_text(&rproc,"firmware","corrected.mdt\n"),
			"accept corrective firmware after a failed boot");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/state",
			rproc.index);
		test_firmware_available=true;
		check(!sysfs_write_text(path,"start\n")&&
			remoteproc_sysfs_text(&rproc,"state","running\n"),
			"start boots a processor after firmware is corrected");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/firmware",
			rproc.index);
		check(sysfs_write_text(path,"other.mdt\n")==EBUSY,
			"firmware changes are rejected while running");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/state",
			rproc.index);
		check(!sysfs_write_text(path,"start\n")&&test_start_count==1,
			"starting an already running processor is idempotent");
		check(!sysfs_write_text(path,"stop\n")&&
			remoteproc_sysfs_text(&rproc,"state","running\n")&&
			test_stop_count==0,
			"stop drops one Linux power reference without shutting down");
		check(!sysfs_write_text(path,"stop\n")&&
			remoteproc_sysfs_text(&rproc,"state","offline\n")&&
			test_stop_count==1,
			"stop shuts down after the final Linux power reference");
		check(sysfs_write_text(path,"stop\n")==EINVAL,
			"stopping an offline processor is rejected");
	}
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
	{
		char path[128];
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/state",rproc.index);
		check(file_open(NULL,&stale,path,FILE_READ)==ENOENT&&!stale,
	      "unregister removes the processor's sysfs attributes");
	}
	check(ipcbus_kproperty_get("/kernel/remoteproc/remoteproc-reference-test","State",
			value,sizeof(value),&length,NULL)==ENOENT,
	      "unregister removes the processor's ipcbus view");
	check(!remoteproc_register(&rproc)&&!remoteproc_unregister(&rproc),"republish and remove the same processor cleanly");
	if(rproc.registered)(void)remoteproc_unregister(&rproc);
	error=remoteproc_init(&rproc,&dev,"qcom,remoteproc@1000",&ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_register(&rproc);
	check(!error,"register a processor whose DT identity contains punctuation");
	if(!error){
		check(bus_text_at("/kernel/remoteproc/qcom_2cremoteproc_401000",
			"Name","qcom,remoteproc@1000"),
			"encode the bus path while retaining the processor name");
		check(bus_text_at("/kernel/remoteproc/qcom_2cremoteproc_401000",
			"State","offline"),"publish the punctuation-named processor state");
		check(!remoteproc_unregister(&rproc),
			"remove a processor with an encoded bus identity");
		check(ipcbus_kproperty_get("/kernel/remoteproc/qcom_2cremoteproc_401000","State",
			value,sizeof(value),&length,NULL)==ENOENT,
			"remove the encoded property on unregister");
	}
	if(rproc.registered)(void)remoteproc_unregister(&rproc);
	{
		remoteproc alias;
		device alias_dev={0};
		char path[128],escaped[128],literal[128];

		check(!kobject_bus_path(path,sizeof(path),"/kernel/remoteproc","a@1")&&
			!strcmp(path,"/kernel/remoteproc/a_401"),
			"encode an at sign with its exact byte value");
		check(!kobject_bus_path(escaped,sizeof(escaped),"/kernel/remoteproc","a_401")&&
			!strcmp(escaped,"/kernel/remoteproc/a_5f401")&&strcmp(path,escaped),
			"an encoded-looking literal cannot alias an encoded name");
		check(!kobject_bus_path(literal,sizeof(literal),"/kernel/remoteproc","a_2b1")&&
			!strcmp(literal,"/kernel/remoteproc/a_5f2b1")&&strcmp(path,literal),
			"retain uniqueness for a different escaped-looking alias");
		error=remoteproc_init(&rproc,&dev,"a@1",&ops,"unused.mdt",NULL,false);
		if(!error)error=remoteproc_register(&rproc);
		check(!error,"publish an at-sign processor identity");
		if(!error){
			error=remoteproc_init(&alias,&alias_dev,"a_401",&ops,
				"unused.mdt",NULL,false);
			if(!error)error=remoteproc_register(&alias);
			check(!error,"publish the escaped-looking identity simultaneously");
			check(bus_text_at(path,"Name","a@1"),"retain the exact raw at-sign Name");
			if(!error){
				check(bus_text_at(escaped,"Name","a_401"),
					"retain the literal alias Name");
				check(!remoteproc_unregister(&alias),
					"remove the literal alias independently");
			}
			check(bus_text_at(path,"Name","a@1"),
				"alias removal retains the other processor");
			check(!remoteproc_unregister(&rproc),"remove the at-sign identity");
		}
	}
	log_info("Remoteproc reference self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(remoteproc_reference,"remoteproc-reference","Remote processor consumer references",remoteproc_reference_selftest,SELFTEST_DEFAULT);
