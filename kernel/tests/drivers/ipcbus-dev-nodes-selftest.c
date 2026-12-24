/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * ipcbus device nodes self test: qcom stats fields, the QSEE log stream,
 * the transport neutral TPM core, and the ivshmem transport publish their
 * state and commands as ipcbus objects while their Linux-compatible
 * interfaces keep working.
 */
#define TAG "ipcbus-dev-nodes-test"
#include"../../drivers/misc/tpm-tis.h"
#include"../../drivers/pci/qemu/ivshmem.h"
#include"../../drivers/soc/firmware/qcom-qsee-log.h"
#include"../../drivers/soc/qcom/qcom-stats/qcom-stats.h"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/fs/filesystem.h>
#include<stdio.h>

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else{
		failed++;
		log_error("FAIL: %s",message);
	}
	return good;
}

typedef struct parsed{
	ipcbus_writer*w;
	const void*data;
	size_t len;
	ipcbus_view view;
	int error;
}parsed;

static void parsed_fini(parsed*p){
	if(!p->w)return;
	ipcbus_writer_fini(p->w);
	free(p->w);
	p->w=NULL;
}

static parsed __attribute__((noinline)) parsed_finish(parsed*p){
	if(!p->error)p->error=ipcbus_writer_finish(p->w,&p->data,&p->len);
	if(!p->error)p->view=ipcbus_view_root(p->data,p->len,NULL);
	return *p;
}

static parsed __attribute__((noinline)) read_property(ipcbus_kproperty*prop){
	parsed p={0};
	if(!(p.w=malloc(sizeof(*p.w))))return (parsed){.error=ENOMEM};
	ipcbus_writer_init(p.w,NULL,0);
	p.error=ipcbus_kproperty_read(prop,p.w);
	return parsed_finish(&p);
}

static parsed __attribute__((noinline)) read_stats(qcom_stats*stats,qcom_stats_field field){
	parsed p={0};
	if(!(p.w=malloc(sizeof(*p.w))))return (parsed){.error=ENOMEM};
	ipcbus_writer_init(p.w,NULL,0);
	p.error=qcom_stats_read_field(stats,field,p.w);
	return parsed_finish(&p);
}

static bool view_int_is(ipcbus_view view,const char*key,int64_t want){
	int64_t value=INT64_MIN;
	return ipcbus_view_int(ipcbus_view_get(view,key),&value)&&value==want;
}

static bool view_bool_is(ipcbus_view view,const char*key,bool want){
	bool value=!want;
	return ipcbus_view_bool(ipcbus_view_get(view,key),&value)&&value==want;
}

static bool view_string_is(ipcbus_view view,const char*key,const char*want){
	size_t len=0;
	const char*value=ipcbus_view_string(ipcbus_view_get(view,key),&len);
	return value&&len==strlen(want)&&!memcmp(value,want,len);
}

/* ------------------------------------------------------------- qcom stats */

static uint8_t stats_base[0x400] __attribute__((aligned(8)));

static void put32(size_t offset,uint32_t value){
	memcpy(stats_base+offset,&value,sizeof(value));
}

static void put64(size_t offset,uint64_t value){
	memcpy(stats_base+offset,&value,sizeof(value));
}

static void stats_record(size_t offset,uint32_t type,uint32_t count,
	uint64_t entered,uint64_t exited,uint64_t accumulated,uint32_t votes){
	put32(offset+STAT_TYPE_OFFSET,type);
	put32(offset+STAT_COUNT_OFFSET,count);
	put64(offset+STAT_LAST_ENTERED_OFFSET,entered);
	put64(offset+STAT_LAST_EXITED_OFFSET,exited);
	put64(offset+STAT_ACCUMULATED_OFFSET,accumulated);
	put32(offset+STAT_CLIENT_VOTES_OFFSET,votes);
}

static void stats_tests(void){
	static const qcom_stats_config config={
		.stats_offset=0x40,
		.ddr_stats_offset=0x200,
		.records=2,
		.appended=true,
	};
	qcom_stats stats={.config=&config,.base=stats_base,.size=sizeof(stats_base),.index=3};
	parsed p;
	size_t stride=STAT_RECORD_SIZE+STAT_APPENDED_SIZE;
	memzero(stats_base,sizeof(stats_base));
	stats_record(0x40,0x50504100U,5,50,100,1000,7);
	stats_record(0x40+stride,0,2,0,0,0,0);
	put32(0x200+DDR_STATS_MAGIC_OFFSET,DDR_STATS_MAGIC);
	put32(0x200+DDR_STATS_COUNT_OFFSET,2);
	put32(0x200+DDR_STATS_ENTRIES_OFFSET,2);
	put32(0x200+DDR_STATS_ENTRIES_OFFSET+4,3);
	put64(0x200+DDR_STATS_ENTRIES_OFFSET+8,9);
	put32(0x200+DDR_STATS_ENTRIES_OFFSET+DDR_STATS_ENTRY_SIZE,
		(1000U<<16)|(1U<<8)|1U);
	put32(0x200+DDR_STATS_ENTRIES_OFFSET+DDR_STATS_ENTRY_SIZE+4,4);
	put64(0x200+DDR_STATS_ENTRIES_OFFSET+DDR_STATS_ENTRY_SIZE+8,10);

	p=read_stats(&stats,QCOM_STATS_FIELD_INFO);
	check(!p.error&&view_int_is(p.view,"version",1)&&view_int_is(p.view,"index",3)&&
		view_int_is(p.view,"records",2)&&view_bool_is(p.view,"appended",true)&&
		view_bool_is(p.view,"dynamic_offset",false)&&
		view_bool_is(p.view,"subsystems",false)&&view_bool_is(p.view,"ddr",true),
		"stats Info describes the configuration");
	parsed_fini(&p);

	p=read_stats(&stats,QCOM_STATS_FIELD_SOC);
	check(!p.error&&ipcbus_view_count(p.view)==2,"stats Soc holds one entry per record");
	ipcbus_view first=ipcbus_view_at(p.view,0),second=ipcbus_view_at(p.view,1);
	check(view_string_is(first,"name","APP")&&view_int_is(first,"count",5)&&
		view_int_is(first,"last_entered",50)&&view_int_is(first,"last_exited",100)&&
		view_int_is(first,"accumulated",1000)&&view_int_is(first,"client_votes",7),
		"an appended stats record names its type and carries its counters");
	check(view_string_is(second,"name","record1")&&view_int_is(second,"count",2)&&
		view_int_is(second,"client_votes",0),
		"a blank record type gets an index name and zero votes");
	parsed_fini(&p);

	p=read_stats(&stats,QCOM_STATS_FIELD_DDR);
	check(!p.error&&ipcbus_view_count(p.view)==2,"DDR stats with the magic hold both entries");
	first=ipcbus_view_at(p.view,0),second=ipcbus_view_at(p.view,1);
	check(view_string_is(first,"type","lpm")&&view_int_is(first,"lpm",2)&&
		view_int_is(first,"count",3)&&view_int_is(first,"duration",9),
		"a DDR low power mode entry is decoded");
	check(view_string_is(second,"type","frequency")&&
		view_int_is(second,"frequency",1000)&&view_int_is(second,"plan",1)&&
		view_int_is(second,"count",4)&&view_int_is(second,"duration",10),
		"a DDR frequency entry is decoded");
	parsed_fini(&p);

	put32(0x200+DDR_STATS_MAGIC_OFFSET,0);
	p=read_stats(&stats,QCOM_STATS_FIELD_DDR);
	check(!p.error&&!ipcbus_view_count(p.view),"DDR stats without the magic are empty");
	parsed_fini(&p);
	put32(0x200+DDR_STATS_MAGIC_OFFSET,DDR_STATS_MAGIC);
	put32(0x200+DDR_STATS_COUNT_OFFSET,DDR_STATS_MAX_MODES+1);
	p=read_stats(&stats,QCOM_STATS_FIELD_DDR);
	check(p.error==EINVAL,"an oversized DDR mode count is refused");
	parsed_fini(&p);
	put32(0x200+DDR_STATS_COUNT_OFFSET,2);

	qcom_stats_config short_config=config;
	short_config.records=5;
	qcom_stats short_stats=stats;
	short_stats.config=&short_config;
	short_stats.size=0x100;
	p=read_stats(&short_stats,QCOM_STATS_FIELD_SOC);
	check(p.error==ERANGE,"a record beyond the buffer is refused");
	parsed_fini(&p);

	/* A dynamic offset comes from the RPM header in the same buffer. */
	qcom_stats_config dynamic_config={
		.stats_offset=0x40,
		.records=1,
		.dynamic_offset=true,
	};
	put32(RPM_DYNAMIC_ADDR,0x80);
	stats_record(0x80,0x44414200U,1,0,0,0,0);
	qcom_stats dynamic_stats={.config=&dynamic_config,.base=stats_base,
		.size=sizeof(stats_base)};
	p=read_stats(&dynamic_stats,QCOM_STATS_FIELD_SOC);
	check(!p.error&&ipcbus_view_count(p.view)==1&&
		view_string_is(ipcbus_view_at(p.view,0),"name","BAD"),
		"a dynamic stats offset is taken from the RPM header");
	parsed_fini(&p);

	p=read_stats(&stats,QCOM_STATS_FIELD_SUBSYSTEMS);
	check(!p.error&&ipcbus_view_type(p.view)==IPCBUS_TYPE_MAP,
		"subsystem stats publish a map even without SMEM");
	parsed_fini(&p);
}

/* -------------------------------------------------------------- QSEE log */

static void qsee_test_work(work_struct*work){
	(void)work;
}

struct qsee_probe_log {
	unsigned int warnings;
	bool found;
};

static bool qsee_probe_capture(log_level level, const char *text, size_t length,
			       void *data)
{
	struct qsee_probe_log *log = data;

	(void)length;
	if (level == LOG_WARNING) {
		log->warnings++;
		if (text && strstr(text, "probe failed at driver data"))
			log->found = true;
	}
	return true;
}

static void qsee_probe_tests(void)
{
	static const struct {
		const char *name;
		unsigned int shape;
	} fixtures[] = {
		{ "plain qsee-log node", 0 },
		{ "qsee-log node with a reserved memory-region", 1 },
		{ "qsee-log node with a static reg range", 2 },
	};
	const driver *drv = driver_find_by_compatible("qcom,qsee-log",
						       strlen("qcom,qsee-log"), NULL);
	unsigned int index;

	for (index = 0; index < ARRAY_SIZE(fixtures); index++) {
		uint8_t storage[512];
		fdt tree = storage;
		device dev = { 0 };
		struct qsee_probe_log capture = { 0 };
		log_backend *backend;
		int node, r;

		check(drv && drv->probe, "find QSEE log driver for probe fixtures");
		if (!drv || !drv->probe)
			continue;
		r = fdt_create_empty_tree(tree, sizeof(storage));
		if (!check(!r, "create QSEE probe fixture tree"))
			continue;
		node = fdt_add_subnode(tree, 0, "qsee-log");
		if (!check(node >= 0, "add qsee-log fixture node"))
			continue;
		r = fdt_setprop_string(tree, node, "compatible", "qcom,qsee-log");
		if (!check(!r, fixtures[index].name))
			continue;
		if (fixtures[index].shape == 1) {
			int reserved = fdt_add_subnode(tree, 0, "reserved-memory");
			int region = reserved < 0 ? -1 :
				fdt_add_subnode(tree, reserved, "log-buffer");
			fdt32_t phandle = cpu_to_fdt32(1);

			r = region < 0 ? EINVAL :
				fdt_setprop(tree, region, "phandle", &phandle,
					    sizeof(phandle));
			if (!r)
				r = fdt_setprop_u32(tree, region, "size", 0x10000);
			if (!r)
				r = fdt_setprop(tree, node, "memory-region", &phandle,
						sizeof(phandle));
			check(!r, "add the fixture's reserved-memory reference");
		} else if (fixtures[index].shape == 2) {
			fdt32_t reg[] = {
				cpu_to_fdt32(0), cpu_to_fdt32(0x10000000),
				cpu_to_fdt32(0), cpu_to_fdt32(0x10000),
			};

			r = fdt_setprop(tree, node, "reg", reg, sizeof(reg));
			check(!r, "add the fixture's static memory range");
		}
		snprintf(dev.id, sizeof(dev.id), "qsee-log");
		dev.driver = drv;
		dev.of = (of_node) { .fdt = &tree, .node = node };
		backend = log_register_flush_cb_no_replay("qsee-probe-test",
							  LOG_WARNING,
							  qsee_probe_capture,
							  &capture);
		check(backend != NULL, "capture QSEE probe diagnostics");
		if (!backend)
			continue;
		dev.data = NULL;
		r = drv->probe(&dev);
		check(r == EINVAL && capture.warnings == 1 && capture.found,
		      "identify missing driver data for each QSEE DT shape");
		(void)log_unregister_flush_cb(backend);
	}
}

static int qsee_receive(ipcbus_kconn*conn,void*buffer,size_t cap,size_t*want){
	struct ipcbus_recv_ent entries[4];
	uint32_t release[4];
	size_t count=0,released=0,ignored=0,len=0;
	const void*blob;
	int r;
	*want=0;
	r=selftest_wait_recv(conn,NULL,0,entries,ARRAY_SIZE(entries),&count);
	if(r)return r;
	if(!count)return EAGAIN;
	size_t event=0;
	while(event<count&&entries[event].type!=IPCBUS_MSG_EVENT)event++;
	if(event==count){
		for(size_t i=0;i<count;i++)if(entries[i].handle)release[released++]=entries[i].handle;
		ipcbus_kconn_recv(conn,release,released,NULL,0,0,&ignored);
		return EAGAIN;
	}
	ipcbus_view root=ipcbus_kconn_value(conn,&entries[event]);
	ipcbus_view data=ipcbus_view_get(root,"Data");
	blob=ipcbus_view_blob(data,&len);
	if(blob&&len<=cap)memcpy(buffer,blob,len);
	else r=EMSGSIZE;
	for(size_t i=0;i<count;i++)if(entries[i].handle)release[released++]=entries[i].handle;
	ipcbus_kconn_recv(conn,release,released,NULL,0,0,&ignored);
	if(!r)*want=len;
	return r;
}

static void qsee_tests(void){
	qsee_log_data log={0};
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	uint8_t buffer[64],received[64];
	uint64_t version=((uint64_t)9<<22)|((uint64_t)2<<12);
	size_t len=0;
	parsed p;
	memzero(buffer,sizeof(buffer));
	memzero(received,sizeof(received));
	mutex_init(&log.lock,"qsee-test");
	INIT_DELAYED_WORK(&log.poll,qsee_test_work);
	log.buffer=buffer,log.size=sizeof(buffer),log.version=version;
	if(!check(!qsee_log_stream_init(&log,"/kernel/test/qsee-log",version)&&
		!ipcbus_kconn_create(0,&conn)&&
		!ipcbus_kconn_subscribe(conn,"/kernel/test/qsee-log","Data",0,&sub),
		"publish the QSEE log and listen on its Data channel"))goto done;
	log.available=true;
	p=read_property(log.state);
	check(!p.error&&view_string_is(p.view,"state","online")&&
		view_bool_is(p.view,"ready",true)&&view_int_is(p.view,"version",(int64_t)version)&&
		view_int_is(p.view,"size",(int64_t)sizeof(buffer))&&view_int_is(p.view,"length",0),
		"QSEE State reports the buffer and its version");
	parsed_fini(&p);

	memcpy(buffer,"hello",5);
	qsee_log_flush(&log);
	int qr=qsee_receive(conn,received,sizeof(received),&len);
	check(!qr&&len==5&&
		!memcmp(received,"hello",5),"the QSEE log sends new text as a Data blob");
	memcpy(buffer+5," world",6);
	qsee_log_flush(&log);
	memzero(received,sizeof(received));
	check(!qsee_receive(conn,received,sizeof(received),&len)&&len==6&&
		!memcmp(received," world",6),"only the text added since the last flush is sent");

	ipcbus_ksub_destroy(sub);
	sub=NULL;
	check(!ipcbus_kchannel_listening(log.data),"the channel is idle without a listener");
	memcpy(buffer+11," again",6);
	qsee_log_flush(&log);
	check(!log.cursor,"a flush without a listener rewinds the stream");
	check(!ipcbus_kconn_subscribe(conn,"/kernel/test/qsee-log","Data",0,&sub),
		"listen on the QSEE log again");
	qsee_log_flush(&log);
	memzero(received,sizeof(received));
	qr=qsee_receive(conn,received,sizeof(received),&len);
	check(!qr&&len==17&&
		!memcmp(received,"hello world again",17),
		"a new listener gets the whole current log");
done:
	log.available=false;
	ipcbus_ksub_destroy(sub);
	qsee_log_stream_destroy(&log);
	ipcbus_kconn_destroy(conn);
}

/* ------------------------------------------------------------------- TPM */

static const uint8_t tpm_request[10]={0x80,0x01,0,0,0,10,0,0,1,0x7b};
static const uint8_t tpm_answer[12]={0x80,0x01,0,0,0,12,0,0,0,0,0xaa,0xbb};

typedef struct fake_tpm{
	unsigned calls;
}fake_tpm;

static int tpm_fake_submit(void*data,const uint8_t*command,size_t command_len,
	uint8_t*response,size_t*response_len){
	fake_tpm*fake=data;
	if(command_len!=sizeof(tpm_request)||memcmp(command,tpm_request,command_len))
		return EIO;
	fake->calls++;
	memcpy(response,tpm_answer,sizeof(tpm_answer));
	*response_len=sizeof(tpm_answer);
	return 0;
}

typedef struct tpm_lock_wait_test{
	tpm_tis*tpm;
	const uint8_t*command;
	uint8_t*response;
	size_t*response_len;
	int result;
}tpm_lock_wait_test;

static int tpm_lock_wait_worker(void*argument){
	tpm_lock_wait_test*test=argument;
	test->result=tpm_tis_execute(test->tpm,test->command,sizeof(tpm_request),
		test->response,test->response_len);
	return 0;
}

static bool tpm_wait_for_lock(task*worker,mutex*lock){
	selftest_wait wait=selftest_wait_begin(
		"TPM worker enters the command lock wait",__FILE__,__LINE__
	);
	for(;;){
		bool sleeping;
		sched_lock_acquire();
		sleeping=worker&&(worker->state==TASK_SLEEP||worker->state==TASK_UNINTERRUPT)&&
			worker->waiting==&lock->wait;
		sched_lock_release();
		if(sleeping)return true;
		selftest_wait_check(&wait,true,"worker=%p waiting=%p expected=%p",
			worker,worker?worker->waiting:NULL,&lock->wait);
		task_msleep(1);
	}
}

static void tpm_lock_interruption_test(void){
	static const uint8_t command[sizeof(tpm_request)]={
		0x80,0x01,0,0,0,10,0,0,1,0x7b,
	};
	fake_tpm fake={0};
	tpm_tis tpm={
		.submit=tpm_fake_submit,.transport_data=&fake,.online=true,
	};
	uint8_t response[sizeof(tpm_answer)];
	size_t response_len=0;
	tpm_lock_wait_test test={
		.tpm=&tpm,.command=command,.response=response,
		.response_len=&response_len,.result=EIO,
	};
	task*worker=NULL;
	int code=-1,joined=-1;
	mutex_init(&tpm.command_lock,"tpm-lock-interruption-test");
	if(mutex_lock_uninterruptible(&tpm.command_lock)!=0){
		check(false,"hold the TPM command lock for interruption test");
		return;
	}
	worker=task_create_kernel_ex("tpm-lock-interruption",tpm_lock_wait_worker,
		&test,TASK_PRIORITY_DEFAULT,false);
	if(!worker||!(worker->signals=signal_state_new())||task_start(worker)!=0){
		if(worker)task_free(worker);
		mutex_unlock(&tpm.command_lock);
		check(false,"start the TPM lock interruption worker");
		return;
	}
	if(!tpm_wait_for_lock(worker,&tpm.command_lock)){
		signal_send(worker,SIGKILL,SI_KERNEL,0);
		(void)task_join(worker,&code);
		mutex_unlock(&tpm.command_lock);
		check(false,"TPM worker waits for the command lock");
		return;
	}
	check(!signal_send(worker,SIGUSR1,SI_KERNEL,0),
		"send a signal to the blocked TPM command");
	joined=task_join(worker,&code);
	check(!joined&&code==0&&test.result==EINTR&&fake.calls==0,
		"an interrupted TPM command returns before touching the transport");
	check(mutex_is_locked(&tpm.command_lock),
		"an interrupted TPM command leaves its owner's lock held");
	mutex_unlock(&tpm.command_lock);
}

typedef struct tpm_close_wait_test{
	file*opened;
	int result;
}tpm_close_wait_test;

static int tpm_close_wait_worker(void*argument){
	tpm_close_wait_test*test=argument;
	test->result=file_close(test->opened);
	return 0;
}

static void tpm_close_signal_test(void){
	fake_tpm fake={0};
	tpm_tis tpm={0};
	char path[64];
	file*opened=NULL;
	tpm_close_wait_test test={.result=EIO};
	task*worker=NULL;
	int code=-1,joined=-1,r;
	r=tpm_tis_register(&tpm,NULL,"close-test",0x12340056,
		tpm_fake_submit,&fake);
	if(!check(!r,"register the TPM close interruption fixture"))return;
	snprintf(path,sizeof(path),"/dev/%s",tpm.name);
	if(!check(!file_open(NULL,&opened,path,FILE_READ|FILE_WRITE),
		"open the TPM before the close interruption")){
		tpm_tis_unregister(&tpm);
		return;
	}
	test.opened=opened;
	mutex_lock_uninterruptible(&tpm.command_lock);
	worker=task_create_kernel_ex("tpm-close-interruption",tpm_close_wait_worker,
		&test,TASK_PRIORITY_DEFAULT,false);
	if(!worker||!(worker->signals=signal_state_new())||task_start(worker)!=0){
		if(worker)task_free(worker);
		mutex_unlock(&tpm.command_lock);
		(void)file_close(opened);
		tpm_tis_unregister(&tpm);
		check(false,"start the TPM close interruption worker");
		return;
	}
	if(!tpm_wait_for_lock(worker,&tpm.command_lock)){
		signal_send(worker,SIGKILL,SI_KERNEL,0);
		(void)task_join(worker,&code);
		mutex_unlock(&tpm.command_lock);
		(void)file_close(opened);
		tpm_tis_unregister(&tpm);
		check(false,"TPM close worker waits for the command lock");
		return;
	}
	check(!signal_send(worker,SIGUSR1,SI_KERNEL,0),
		"send a signal to the blocked TPM close");
	mutex_unlock(&tpm.command_lock);
	joined=task_join(worker,&code);
	check(!joined&&code==0&&test.result==0&&tpm.open_count==0,
		"a signaled TPM close completes and drops open_count");
	/* The close dropped the file whatever it returned: it cannot be retried. */
	opened=NULL;
	if(!check(!file_open(NULL,&opened,path,FILE_READ|FILE_WRITE),
		"the TPM can be reopened after a signaled close")){
		if(opened)file_close(opened);
		tpm_tis_unregister(&tpm);
		return;
	}
	check(!file_close(opened),"close the reopened TPM");
	check(!tpm_tis_unregister(&tpm),"unregister the TPM after a signaled close");
}

static tpm_tis acl_fixture_tpm;
static fake_tpm acl_fixture_fake;
static ipcbus_kproperty*acl_fixture_index;

static int tpm_acl_fixture_register(void){
	ipcbus_writer writer;
	const void*value;
	size_t length;
	int r;
	if(acl_fixture_index)return 0;
	r=tpm_tis_register(&acl_fixture_tpm,NULL,"fixture",0x12340056,
		tpm_fake_submit,&acl_fixture_fake);
	if(r)return r;
	ipcbus_writer_init(&writer,NULL,0);
	r=ipcbus_write_int(&writer,acl_fixture_tpm.index);
	if(!r)r=ipcbus_writer_finish(&writer,&value,&length);
	if(!r)r=ipcbus_kproperty_create("/kernel/test/device-acl","Index",
		IPCBUS_PROP_READONLY,value,length,NULL,NULL,&acl_fixture_index);
	ipcbus_writer_fini(&writer);
	if(r)(void)tpm_tis_unregister(&acl_fixture_tpm);
	return r;
}
REGISTER_DRIVER_SELFTEST(device_acl_fixture,"device-acl-fixture",
	"Device ACL test fixture",tpm_acl_fixture_register,SELFTEST_EXPLICIT);

static uint8_t call_request[512] __attribute__((aligned(8)));
static uint8_t call_reply[4096] __attribute__((aligned(8)));

static size_t make_blob_request(const char*key,const void*blob,size_t blob_len){
	ipcbus_writer w;
	const void*data=NULL;
	size_t len=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_map_begin(&w);
	if(!r)r=ipcbus_write_key(&w,key);
	if(!r)r=ipcbus_write_blob(&w,blob,blob_len);
	if(!r)r=ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r&&len<=sizeof(call_request))memcpy(call_request,data,len);
	else len=0;
	ipcbus_writer_fini(&w);
	return len;
}

static size_t make_int_request(const char*key,int64_t value){
	ipcbus_writer w;
	const void*data=NULL;
	size_t len=0;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_map_begin(&w);
	if(!r)r=ipcbus_write_key(&w,key);
	if(!r)r=ipcbus_write_int(&w,value);
	if(!r)r=ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r&&len<=sizeof(call_request))memcpy(call_request,data,len);
	else len=0;
	ipcbus_writer_fini(&w);
	return len;
}

static int __attribute__((noinline)) call_method(const char*path,const char*name,
	const void*data,size_t len,
	size_t*reply_len,int32_t*status){
	return selftest_wait_call(NULL,path,name,data,len,call_reply,sizeof(call_reply),
		reply_len,status,0);
}

static void tpm_tests(void){
	tpm_tis first={0},second={0},reused={0};
	fake_tpm fake={0};
	uint8_t bad[sizeof(tpm_request)];
	char name[32];
	size_t len=0;
	int32_t status=0;
	int r;
	parsed p;
	check(!tpm_tis_register(&first,NULL,"mmio",0x12340056,tpm_fake_submit,&fake)&&
		!tpm_tis_register(&second,NULL,"i2c",0x000b0001,tpm_fake_submit,&fake),
		"register an MMIO and an I2C TPM on the shared core");
	check(first.index!=second.index,"both transports take distinct shared indexes");
	snprintf(name,sizeof(name),"tpm%u",first.index);
	check(!strcmp(first.name,name),"the first TPM is named after its shared index");
	snprintf(name,sizeof(name),"tpm%u",second.index);
	check(!strcmp(second.name,name),"the second TPM is named after its shared index");

	p=read_property(first.state);
	check(!p.error&&view_int_is(p.view,"index",(int64_t)first.index)&&
		view_bool_is(p.view,"online",true)&&view_string_is(p.view,"transport","mmio")&&
		view_int_is(p.view,"vendor_id",0x56)&&view_int_is(p.view,"device_id",0x1234)&&
		view_int_is(p.view,"buffer_size",(int64_t)TPM_TIS_MAX_BUFFER),
		"TPM State reports the transport and device identity");
	parsed_fini(&p);

	len=make_blob_request("Command",tpm_request,sizeof(tpm_request));
	r=call_method(first.path,"Command",call_request,len,&len,&status);
	size_t answer_len=0;
	const void*answer=ipcbus_view_blob(ipcbus_view_root(call_reply,len,NULL),
		&answer_len);
	check(!r&&!status&&answer_len==sizeof(tpm_answer)&&
		!memcmp(answer,tpm_answer,sizeof(tpm_answer)),
		"the Command method carries a raw request and its raw answer");
	check(fake.calls==1,"the fake transport ran the command once");

	memcpy(bad,tpm_request,sizeof(bad));
	bad[3]=(uint8_t)(sizeof(bad)+1);
	len=make_blob_request("Command",bad,sizeof(bad));
	r=call_method(first.path,"Command",call_request,len,&len,&status);
	check(!r&&status==-EINVAL,"a command whose declared size lies is refused");

	check(!tpm_tis_unregister(&first),"unregister the first TPM");
	r=call_method(first.path,"Command",call_request,len,&len,&status);
	check(r==ENOENT,"the command method goes away with its TPM");
	check(!tpm_tis_register(&reused,NULL,"i2c",0x000b0001,tpm_fake_submit,&fake)&&
		reused.index==first.index,"a freed shared index is reused");
	check(!tpm_tis_unregister(&second)&&!tpm_tis_unregister(&reused),
		"unregister the remaining TPMs");
	tpm_lock_interruption_test();
	tpm_close_signal_test();
}

/* --------------------------------------------------------------- ivshmem */

#define TEST_IVSHMEM_MMIO_SIZE 0x10U
#define TEST_IVSHMEM_DOORBELL  0x0cU

static uint8_t ivshmem_mmio[TEST_IVSHMEM_MMIO_SIZE] __attribute__((aligned(8)));
static uint8_t ivshmem_shared[0x100] __attribute__((aligned(4096)));

static uint32_t ivshmem_mmio32(unsigned offset){
	uint32_t value;
	memcpy(&value,ivshmem_mmio+offset,sizeof(value));
	return value;
}

static void ivshmem_tests(void){
	ivshmem_device device={0};
	ivshmem_device doorbell_only={0};
	file*backing=NULL;
	uint64_t start=0;
	size_t len=0;
	int32_t status=0;
	int r;
	parsed p;
	memzero(ivshmem_mmio,sizeof(ivshmem_mmio));
	memzero(ivshmem_shared,sizeof(ivshmem_shared));
	device.index=7,device.position=0x55;
	device.mmio=ivshmem_mmio;
	device.shared=ivshmem_shared;
	device.shared_size=sizeof(ivshmem_shared);
	if(!check(!ivshmem_publish(&device,"/kernel/test/ivshmem"),
		"publish an ivshmem device"))return;
	check(ivshmem_publish(&device,"/kernel/test/ivshmem")==EBUSY,
		"publishing twice is refused");

	p=read_property(device.info);
	check(!p.error&&view_bool_is(p.view,"ready",true)&&view_int_is(p.view,"index",7)&&
		view_int_is(p.view,"size",(int64_t)sizeof(ivshmem_shared))&&
		view_int_is(p.view,"position",0x55)&&view_bool_is(p.view,"doorbell_only",false)&&
		view_bool_is(p.view,"irq_available",false),
		"ivshmem Info describes the shared region");
	parsed_fini(&p);

	len=make_int_request("vector",1);
	r=call_method(device.path,"Doorbell",call_request,len,&len,&status);
	p.view=ipcbus_view_root(call_reply,len,NULL);
	check(!r&&!status&&ivshmem_mmio32(TEST_IVSHMEM_DOORBELL)==1&&
		view_int_is(p.view,"vector",1),"the Doorbell method rings the doorbell");

	r=call_method(device.path,"SharedMemory",NULL,0,&len,&status);
	p.view=ipcbus_view_root(call_reply,len,NULL);
	ipcbus_view shm=ipcbus_view_get(p.view,"SharedMemory");
	uint32_t shm_tag=0;
	uint64_t shm_offset=0,shm_size=0;
	if(ipcbus_view_type(shm)==IPCBUS_TYPE_SHM&&shm.at){
		memcpy(&shm_tag,shm.at,sizeof(shm_tag));
		memcpy(&shm_offset,shm.at+8,sizeof(shm_offset));
		memcpy(&shm_size,shm.at+16,sizeof(shm_size));
	}
	check(!r&&!status&&ipcbus_view_type(shm)==IPCBUS_TYPE_SHM&&
		!shm_offset&&shm_size==sizeof(ivshmem_shared)&&
		(((shm_tag>>8)&0xffU)&IPCBUS_VALUE_WRITE),
		"the SharedMemory method names the whole writable region");
	check(device.backing&&device.backing->ops->shm_backing&&
		!ipcbus_shm_resolve(device.backing,0,sizeof(ivshmem_shared),true,&backing,&start)&&
		backing==device.backing&&!start,"ipcbus resolves a driver exported shared backing");

	ivshmem_unpublish(&device);
	check(!device.backing&&device.info==NULL&&device.events==NULL,
		"unpublishing drops the objects and the backing file");
	r=call_method("/kernel/test/ivshmem","Doorbell",NULL,0,&len,&status);
	check(r==ENOENT,"the Doorbell method goes away with its device");

	doorbell_only.index=8;
	doorbell_only.mmio=ivshmem_mmio;
	doorbell_only.doorbell_only=true;
	if(!check(!ivshmem_publish(&doorbell_only,"/kernel/test/ivshmem-db"),
		"publish a doorbell only ivshmem device"))return;
	p=read_property(doorbell_only.info);
	check(!p.error&&view_bool_is(p.view,"doorbell_only",true)&&
		view_int_is(p.view,"size",0),"a doorbell only device has no shared region");
	parsed_fini(&p);
	r=call_method(doorbell_only.path,"SharedMemory",NULL,0,&len,&status);
	check(!r&&status==-ENODEV,"a doorbell only device refuses SharedMemory");
	ivshmem_unpublish(&doorbell_only);
}

static int ipcbus_dev_nodes_selftest(void){
	passed=failed=0;
	stats_tests();
	qsee_probe_tests();
	qsee_tests();
	tpm_tests();
	ivshmem_tests();
	log_info("ipcbus device nodes self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(ipcbus_dev_nodes,"ipcbus-dev-nodes",
	"ipcbus device nodes for qcom stats, QSEE log, TPM and ivshmem",
	ipcbus_dev_nodes_selftest,SELFTEST_DEFAULT);
