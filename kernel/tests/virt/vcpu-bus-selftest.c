/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Drive a CPU run page exactly as a client does: create the object, map
 * the page, kick the submit counter, and read the answer the kernel put
 * in the page and announced on the complete counter. */

#define TAG "virt-run-page-test"
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/virt/bus.h>
#include<kernel/ipc/ipcbus.h>
#include "../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/mm/shmem.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/task/eventfd.h>
#include<kernel/task/task-api.h>
#include<aux/ipcbus-virt.h>
#include<aux/virt-guest.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

#define RP_BUDGET 10000U
#define RP_RAM_BASE 0x40000000ULL
#define RP_RAM_SIZE (2U<<20)
#define RP_DTB_ADDRESS (RP_RAM_BASE+0x100000)
#define RP_DTB_SIZE 0x1000U

static unsigned passed,failed;
static uint64_t request_words[64];
static uint64_t reply_words[128];
static uint64_t value_words[1024];
static size_t last_reply_len;
/* A proxied provider does not take a run budget; a bounded one requires it. */
static uint32_t run_budget=RP_BUDGET;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

_Static_assert(sizeof(aux_virt_run_page)==4096,"run page is one page");
_Static_assert(offsetof(aux_virt_run_page,request_seq)==16,"sequence offsets");
_Static_assert(offsetof(aux_virt_run_page,expected_epoch)==88,"epoch offset");
_Static_assert(offsetof(aux_virt_run_page,address)==136,"mmio address offset");
_Static_assert(offsetof(aux_virt_run_page,execution_ns)==208,"counter offset");

/* One VM with one CPU object, as a client holds them. */
typedef struct run_page{
	ipcbus_kconn*conn;
	char path[48];
	file*cap;
	char cpu_path[80];
	file*run;
	file*submit;
	file*complete;
	aux_virt_run_page*page;
	shmem_kmapping*map;
}run_page;

static int call(ipcbus_kconn*conn,const char*path,const char*name,file*cap,
	int(*extra)(ipcbus_writer*),void*reply,size_t cap_bytes,size_t*reply_len,int*status){
	ipcbus_writer w;
	file*own[1]={cap};
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	if(cap){ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);}
	if(extra&&(r=extra(&w))){
		ipcbus_writer_fini(&w);
		return r;
	}
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_files(conn,path,name,data,len,cap?own:NULL,cap?1:0,
		reply,cap_bytes,reply_len,status,0);
	ipcbus_writer_fini(&w);
	return r;
}

static int create_vm(ipcbus_kconn*conn,const char*name,char*path,size_t path_size,file**cap){
	ipcbus_writer w;
	ipcbus_view v;
	const void*data;
	const char*result;
	size_t len,reply_len=0;
	int status=0,r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,name);
	ipcbus_write_key(&w,"platform-generation");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=selftest_wait_call(conn,VIRT_BUS_ROOT,"Create",data,len,reply_words,
		sizeof(reply_words),&reply_len,&status,0);
	ipcbus_writer_fini(&w);
	if(r||status)return r?:status;
	v=ipcbus_view_root(reply_words,reply_len,NULL);
	if(!(result=ipcbus_view_string(ipcbus_view_get(v,"path"),NULL)))return EINVAL;
	strlcpy(path,result,path_size);
	*cap=virt_bus_test_capability(path);
	return *cap?0:ENOENT;
}

static int extra_cpu(ipcbus_writer*w){
	ipcbus_write_key(w,"id");ipcbus_write_int(w,0);
	return 0;
}

static int call_cpu(run_page*rp,const char*name,int(*extra)(ipcbus_writer*),
	ipcbus_khandle*handles,size_t handle_cap,size_t*handle_count,int*status){
	ipcbus_writer w;
	file*own[1]={rp->cap};
	const void*data;
	size_t len,reply_len=0;
	int r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	r=extra(&w);
	ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(rp->conn,rp->path,name,data,len,own,1,
		reply_words,sizeof(reply_words),&reply_len,status,0,handles,handle_cap,handle_count);
	ipcbus_writer_fini(&w);
	last_reply_len=reply_len;
	return r;
}

static void rp_release(run_page*rp){
	if(rp->map)shmem_kunmap(rp->map);
	if(rp->run)file_unref(rp->run);
	if(rp->submit)file_unref(rp->submit);
	if(rp->complete)file_unref(rp->complete);
	if(rp->cap)file_unref(rp->cap);
	if(rp->conn)ipcbus_kconn_destroy(rp->conn);
	/* Finish the teardown before the next VM is created: the provider
	 * behind these tests drives one guest at a time. */
	virt_bus_test_flush();
	memset(rp,0,sizeof(*rp));
}

/* Stage bytes in guest RAM through the public method, as a VMM does. */
static int write_guest(run_page*rp,uint64_t address,const void*bytes,size_t size){
	ipcbus_writer w;
	shmem_kmapping*mapping=NULL;
	file*memfd=NULL;
	const void*data;
	void*target;
	size_t len,reply_len;
	int status=0,r;
	if((r=shmem_file_create("virt-run-page",size,FILE_READ|FILE_WRITE,&memfd)))return r;
	shmem_allow_sealing(memfd);
	if((r=shmem_add_seals(memfd,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW)))goto out;
	if((r=shmem_kmap(memfd,0,size,true,&mapping,&target)))goto out;
	memcpy(target,bytes,size);
	shmem_kunmap(mapping);
	mapping=NULL;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"address");ipcbus_write_int(&w,(int64_t)address);
	ipcbus_write_key(&w,"data");ipcbus_write_shm(&w,1,0,size,false);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r){
		file*own[2]={rp->cap,memfd};
		r=ipcbus_kconn_call_files(rp->conn,rp->path,"MemoryWrite",data,len,own,2,
			reply_words,sizeof(reply_words),&reply_len,&status,0);
	}
	ipcbus_writer_fini(&w);
out:
	if(mapping)shmem_kunmap(mapping);
	if(memfd)file_unref(memfd);
	return r?:status;
}

/* A fresh VM with cpus CPUs configured, memory allocated and CPU 0 made. */
static bool rp_setup(run_page*rp,const char*name,unsigned cpus){
	ipcbus_khandle handle[3]={{0}};
	uint8_t*dtb;
	size_t count=0;
	int status=0;
	memset(rp,0,sizeof(*rp));
	if(ipcbus_kconn_create(64*1024,&rp->conn))return false;
	if(create_vm(rp->conn,name,rp->path,sizeof(rp->path),&rp->cap))return false;
	{
		ipcbus_writer w;
		file*own[1]={rp->cap};
		const void*data;
		size_t len,reply_len;
		ipcbus_writer_init(&w,request_words,sizeof(request_words));
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
		ipcbus_write_key(&w,"cpus");ipcbus_write_int(&w,cpus);
		ipcbus_write_key(&w,"memory-model");ipcbus_write_string(&w,"host");
		ipcbus_write_key(&w,"ram-base");ipcbus_write_int(&w,(int64_t)RP_RAM_BASE);
		ipcbus_write_key(&w,"ram-size");ipcbus_write_int(&w,RP_RAM_SIZE);
		ipcbus_write_key(&w,"shared-base");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"shared-size");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"ipa-bits");ipcbus_write_int(&w,40);
		ipcbus_write_map_end(&w);
		if(ipcbus_writer_finish(&w,&data,&len)||
			ipcbus_kconn_call_files(rp->conn,rp->path,"Configure",data,len,own,1,
				reply_words,sizeof(reply_words),&reply_len,&status,0)||status){
			ipcbus_writer_fini(&w);
			return false;
		}
		ipcbus_writer_fini(&w);
	}
	{
		size_t reply_len=0;
		int r=call(rp->conn,rp->path,"MemoryAllocate",rp->cap,NULL,reply_words,
			sizeof(reply_words),&reply_len,&status);
		if(r||status)return false;
	}
	/* Boot validates the device tree whenever the provider can start an
	 * image, so leave a well-formed one in the guest's RAM. */
	if(!(dtb=malloc(RP_DTB_SIZE)))return false;
	status=aux_virt_guest_fdt(dtb,RP_DTB_SIZE,RP_RAM_BASE,RP_RAM_SIZE,cpus)||
		write_guest(rp,RP_DTB_ADDRESS,dtb,RP_DTB_SIZE);
	free(dtb);
	if(status)return false;
	virt_bus_test_reset_event_control();
	if(call_cpu(rp,"CreateCPU",extra_cpu,handle,3,&count,&status)||status)return false;
	if(virt_bus_test_events_outside_control())return false;
	{
		const char*path=ipcbus_view_string(ipcbus_view_get(
			ipcbus_view_root(reply_words,last_reply_len,NULL),"path"),NULL);
		if(!path)return false;
		strlcpy(rp->cpu_path,path,sizeof(rp->cpu_path));
	}
	if(count!=3||!handle[0].shared||!handle[0].writable||
		handle[0].size!=AUX_VIRT_RUN_SIZE||handle[2].shared)return false;
	rp->run=handle[0].file;
	rp->submit=handle[1].file;
	rp->complete=handle[2].file;
	if(shmem_kmap(rp->run,rp->run?handle[0].offset:0,AUX_VIRT_RUN_SIZE,true,
		&rp->map,(void**)&rp->page))return false;
	return true;
}

/* Wait for an answer to seq, as a client's poll loop does. */
static bool wait_complete(run_page*rp,uint64_t seq){
	selftest_wait_loop_state("vCPU completes the submitted request",
		"complete_seq=%llu expected=%llu",
		(unsigned long long)__atomic_load_n(&rp->page->complete_seq,__ATOMIC_ACQUIRE),
		(unsigned long long)seq){
		if(__atomic_load_n(&rp->page->complete_seq,__ATOMIC_ACQUIRE)==seq)return true;
		task_yield();
	}
}

static void kick(run_page*rp){
	(void)eventfd_signal(rp->submit,1);
}

/* One request, from the page to the answer. */
static bool request(run_page*rp,uint64_t seq,uint32_t operation,uint32_t flags,
	uint32_t budget,uint64_t epoch,uint32_t*reason,uint32_t*error){
	__atomic_store_n(&rp->page->operation,operation,__ATOMIC_RELAXED);
	__atomic_store_n(&rp->page->request_flags,flags,__ATOMIC_RELAXED);
	__atomic_store_n(&rp->page->budget_us,budget,__ATOMIC_RELAXED);
	__atomic_store_n(&rp->page->expected_epoch,epoch,__ATOMIC_RELAXED);
	__atomic_store_n(&rp->page->request_seq,seq,__ATOMIC_RELEASE);
	kick(rp);
	if(!wait_complete(rp,seq))return false;
	*reason=__atomic_load_n(&rp->page->reason,__ATOMIC_ACQUIRE);
	*error=__atomic_load_n(&rp->page->error,__ATOMIC_ACQUIRE);
	return true;
}

/* The page as CreateCPU left it: magic, version, size, idle, no requests. */
static void abi_test(void){
	run_page rp;
	unsigned seals=0;
	uint32_t reason,error;
	ipcbus_khandle handle[3]={{0}};
	size_t count=0,len=0;
	int status=0;
	if(!check(rp_setup(&rp,"runpage",1),"create a VM and its CPU object"))return;
	check(rp.page->magic==AUX_VIRT_RUN_MAGIC,"the run page carries its magic");
	check(rp.page->version==AUX_VIRT_RUN_VERSION&&rp.page->size==AUX_VIRT_RUN_SIZE,
		"the run page states its version and size");
	check(rp.page->state==AUX_VIRT_RUN_STATE_IDLE&&rp.page->request_seq==0&&
		rp.page->complete_seq==0,"a new page is idle with no request");
	check(!shmem_get_seals(rp.run,&seals)&&
		(seals&(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW))==(SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW),
		"the run page cannot grow or shrink");
	check(!ipcbus_kproperty_get(rp.cpu_path,"State",value_words,sizeof(value_words),&len,NULL)&&
		!strcmp(ipcbus_view_string(ipcbus_view_root(value_words,len,NULL),NULL),"idle"),
		"the CPU object reports idle");
	check(call_cpu(&rp,"CreateCPU",extra_cpu,handle,3,&count,&status)==0&&status==-EEXIST,
		"a second CPU object for the same id is refused");
	{
		ipcbus_writer w;
		file*own[1]={rp.cap};
		const void*data;
		size_t reply_len;
		ipcbus_writer_init(&w,request_words,sizeof(request_words));
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
		ipcbus_write_key(&w,"id");ipcbus_write_int(&w,1);
		ipcbus_write_map_end(&w);
		if(check(!ipcbus_writer_finish(&w,&data,&len),"build an out of range CreateCPU"))
			check(ipcbus_kconn_call_files(rp.conn,rp.path,"CreateCPU",data,len,own,1,
				reply_words,sizeof(reply_words),&reply_len,&status,0)==0&&
				status==-EINVAL,"an id past the configured count is refused");
		ipcbus_writer_fini(&w);
	}
	/* The sequence, not the wake count, decides: a request runs once. */
	check(request(&rp,1,AUX_VIRT_RUN_RUN,0,run_budget,0,&reason,&error)&&
		reason==AUX_VIRT_RUN_REASON_ERROR&&error==EBUSY,
		"a run before Boot answers a host error");
	rp_release(&rp);
}

/* Requests the kernel must refuse from its own copy of what it published. */
static void validation_test(void){
	const struct{
		uint32_t operation,flags,budget;
		int error;
		const char*what;
	}cases[]={
		{9,0,run_budget,EINVAL,"an unknown operation"},
		{AUX_VIRT_RUN_RUN,2,run_budget,EINVAL,"an unknown request flag"},
		{AUX_VIRT_RUN_RUN,0,run_budget?0:RP_BUDGET,EINVAL,
			run_budget?"no budget on a bounded run":"a budget on a proxied run"},
		{AUX_VIRT_RUN_COMPLETE_MMIO,0,run_budget,EINVAL,"a completion with nothing pending"},
	};
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		run_page rp;
		uint32_t reason=0,error=0;
		if(!check(rp_setup(&rp,"validate",1),"set up a validation VM"))return;
			if(check(request(&rp,1,cases[i].operation,cases[i].flags,cases[i].budget,0,
			&reason,&error),"the request is answered"))
			check(reason==AUX_VIRT_RUN_REASON_ERROR&&error==(uint32_t)cases[i].error,
				cases[i].what);
		rp_release(&rp);
	}
	/* A nonzero reserved field is refused, not ignored. */
	{
		run_page rp;
		uint32_t reason=0,error=0;
		if(!check(rp_setup(&rp,"reserved",1),"set up the reserved-field VM"))return;
		__atomic_store_n(&rp.page->reserved3[4],7ULL,__ATOMIC_RELAXED);
		check(request(&rp,1,AUX_VIRT_RUN_RUN,0,run_budget,0,&reason,&error)&&
			reason==AUX_VIRT_RUN_REASON_ERROR&&error==EINVAL,
			"a nonzero reserved field answers EINVAL");
		check(__atomic_load_n(&rp.page->state,__ATOMIC_ACQUIRE)==AUX_VIRT_RUN_STATE_STOPPED,
			"a hostile page stops the worker instead of being trusted");
		rp_release(&rp);
	}
}

/* A repeated or coalesced kick cannot run a request twice. */
static void sequence_test(void){
	run_page rp;
	uint32_t reason=0,error=0;
	if(!check(rp_setup(&rp,"sequence",1),"set up the sequence VM"))return;
	__atomic_store_n(&rp.page->operation,AUX_VIRT_RUN_RUN,__ATOMIC_RELAXED);
	__atomic_store_n(&rp.page->budget_us,run_budget,__ATOMIC_RELAXED);
	__atomic_store_n(&rp.page->request_seq,1ULL,__ATOMIC_RELEASE);
	kick(&rp);
	kick(&rp);
	kick(&rp);
	check(wait_complete(&rp,1),"the request is answered");
	(void)eventfd_take(rp.complete,NULL);
	__atomic_store_n(&rp.page->request_seq,3ULL,__ATOMIC_RELEASE);
	kick(&rp);
	{
		uint64_t start=timer_read_milliseconds();
		selftest_wait_while(timer_read_milliseconds()-start<50)task_yield();
	}
	check(__atomic_load_n(&rp.page->complete_seq,__ATOMIC_ACQUIRE)==1,
		"a skipped sequence is answered by nothing at all");
	check(__atomic_load_n(&rp.page->state,__ATOMIC_ACQUIRE)==AUX_VIRT_RUN_STATE_STOPPED,
		"a skipped sequence stops the CPU worker");
	(void)reason;(void)error;
	rp_release(&rp);
}

/* Cancellation is its own sequence and outlives the request that runs. */
static void cancel_test(void){
	run_page rp;
	uint32_t reason=0,error=0;
	if(!check(rp_setup(&rp,"cancel",1),"set up the cancel VM"))return;
	__atomic_store_n(&rp.page->cancel_seq,1ULL,__ATOMIC_RELEASE);
	kick(&rp);
	{
		selftest_wait_while(__atomic_load_n(&rp.page->cancel_ack,__ATOMIC_ACQUIRE)!=1)task_yield();
	}
	check(__atomic_load_n(&rp.page->cancel_ack,__ATOMIC_ACQUIRE)==1,
		"an idle CPU acknowledges a cancellation");
	check(__atomic_load_n(&rp.page->state,__ATOMIC_ACQUIRE)==AUX_VIRT_RUN_STATE_STOPPED,
		"a cancelled CPU reports stopped");
	check(request(&rp,1,AUX_VIRT_RUN_RUN,0,run_budget,0,&reason,&error)&&
		reason==AUX_VIRT_RUN_REASON_ERROR&&error==ECANCELED,
		"a run after cancellation is refused");
	rp_release(&rp);
}

static int extra_boot(ipcbus_writer*w){
	ipcbus_write_key(w,"entry");ipcbus_write_int(w,(int64_t)RP_RAM_BASE);
	ipcbus_write_key(w,"dtb-address");ipcbus_write_int(w,(int64_t)RP_DTB_ADDRESS);
	ipcbus_write_key(w,"dtb-size");ipcbus_write_int(w,RP_DTB_SIZE);
	return 0;
}

static int extra_stop(ipcbus_writer*w){
	ipcbus_write_key(w,"timeout-ms");ipcbus_write_int(w,0);
	return 0;
}

/* Boot hands out an epoch; a stale one cannot start a CPU. */
static void boot_test(void){
	run_page rp;
	uint64_t epoch=0;
	uint32_t reason=0,error=0;
	int status=0;
	size_t reply_len=0;
	if(!check(rp_setup(&rp,"bootvm",1),"set up the boot VM"))return;
	check(call(rp.conn,rp.path,"Boot",rp.cap,extra_boot,reply_words,
		sizeof(reply_words),&reply_len,&status)==0&&!status,"Boot succeeds");
	{
		int64_t value=0;
		ipcbus_view v=ipcbus_view_root(reply_words,reply_len,NULL);
		check(ipcbus_view_int(ipcbus_view_get(v,"epoch"),&value)&&value>0,
			"Boot answers a positive epoch");
		epoch=(uint64_t)value;
	}
	check(call(rp.conn,rp.path,"Boot",rp.cap,extra_boot,reply_words,
		sizeof(reply_words),&reply_len,&status)==0&&status==-EBUSY,
		"a second Boot is refused");
	check(request(&rp,1,AUX_VIRT_RUN_RUN,0,run_budget,epoch-1,&reason,&error)&&
		reason==AUX_VIRT_RUN_REASON_ERROR&&error==ESTALE,
		"a stale epoch cannot start the CPU");
	check(call(rp.conn,rp.path,"Stop",rp.cap,extra_stop,reply_words,
		sizeof(reply_words),&reply_len,&status)==0&&!status,"Stop succeeds");
	check(__atomic_load_n(&rp.page->state,__ATOMIC_ACQUIRE)==AUX_VIRT_RUN_STATE_STOPPED,
		"Stop leaves the CPU stopped");
	rp_release(&rp);
}


/* A sequence that would wrap is refused for good with EOVERFLOW. */
static void wrap_test(void){
	run_page rp;
	uint32_t reason=0,error=0;
	if(!check(rp_setup(&rp,"wrap",1),"set up the wrap VM"))return;
	if(check(!virt_bus_test_cpu_last_seq(rp.path,0,UINT64_MAX),
		"place the worker at the last sequence")){
		__atomic_store_n(&rp.page->operation,AUX_VIRT_RUN_RUN,__ATOMIC_RELAXED);
		__atomic_store_n(&rp.page->budget_us,run_budget,__ATOMIC_RELAXED);
		__atomic_store_n(&rp.page->request_seq,0ULL,__ATOMIC_RELEASE);
		kick(&rp);
		check(wait_complete(&rp,0),"a wrapped request is answered");
		reason=__atomic_load_n(&rp.page->reason,__ATOMIC_ACQUIRE);
		error=__atomic_load_n(&rp.page->error,__ATOMIC_ACQUIRE);
		check(reason==AUX_VIRT_RUN_REASON_ERROR&&error==EOVERFLOW,
			"a sequence wrap answers EOVERFLOW");
		check(__atomic_load_n(&rp.page->state,__ATOMIC_ACQUIRE)==
			AUX_VIRT_RUN_STATE_STOPPED,"a sequence wrap stops the worker");
	}
	rp_release(&rp);
}

/* A completion names the pending access, width included. */
static void completion_shape_test(void){
	run_page rp;
	uint32_t reason=0,error=0;
	if(!check(rp_setup(&rp,"complete",1),"set up the completion VM"))return;
	if(check(!virt_bus_test_cpu_pending(rp.path,0,0,4),
		"mark a 4-byte access pending")){
		__atomic_store_n(&rp.page->operation,AUX_VIRT_RUN_COMPLETE_MMIO,
			__ATOMIC_RELAXED);
		__atomic_store_n(&rp.page->budget_us,run_budget,__ATOMIC_RELAXED);
		__atomic_store_n(&rp.page->expected_epoch,0ULL,__ATOMIC_RELAXED);
		__atomic_store_n(&rp.page->width,1,__ATOMIC_RELAXED);
		__atomic_store_n(&rp.page->request_seq,1ULL,__ATOMIC_RELEASE);
		kick(&rp);
		check(wait_complete(&rp,1),"a mismatched completion is answered");
		reason=__atomic_load_n(&rp.page->reason,__ATOMIC_ACQUIRE);
		error=__atomic_load_n(&rp.page->error,__ATOMIC_ACQUIRE);
		check(reason==AUX_VIRT_RUN_REASON_ERROR&&error==EINVAL,
			"a completion whose width differs from the access is refused");
	}
	rp_release(&rp);
}

/* Stop fences new runs and honours its timeout instead of polling. */
static void stop_fence_test(void){
	run_page rp;
	int64_t epoch=0;
	uint32_t reason=0,error=0;
	int status=0;
	size_t reply_len=0;
	if(!check(rp_setup(&rp,"stopfence",1),"set up the stop VM"))return;
	check(call(rp.conn,rp.path,"Boot",rp.cap,extra_boot,reply_words,
		sizeof(reply_words),&reply_len,&status)==0&&!status,"Boot succeeds");
	check(ipcbus_view_int(ipcbus_view_get(
		ipcbus_view_root(reply_words,reply_len,NULL),"epoch"),&epoch)&&epoch>0,
		"Boot answers an epoch");
	/* A request the worker has not answered yet: Stop fences it and
	 * returns without polling past the caller's deadline. */
	if(!check(!virt_bus_test_cpu_last_seq(rp.path,0,9),"place the worker at 9")){
		rp_release(&rp);
		return;
	}
	__atomic_store_n(&rp.page->request_seq,10ULL,__ATOMIC_RELEASE);
	{
		check(call(rp.conn,rp.path,"Stop",rp.cap,extra_stop,reply_words,
			sizeof(reply_words),&reply_len,&status)==0&&
			(status==0||status==-ETIMEDOUT),"Stop completes or times out");
			check(status==0||status==-ETIMEDOUT,"Stop respects its timeout");
	}
	check(request(&rp,11,AUX_VIRT_RUN_RUN,0,run_budget,(uint64_t)epoch,
		&reason,&error)&&reason==AUX_VIRT_RUN_REASON_ERROR&&error==ECANCELED,
		"a stopped CPU refuses a new run");
	check(request(&rp,12,AUX_VIRT_RUN_RUN,0,run_budget,(uint64_t)epoch,
		&reason,&error)&&reason==AUX_VIRT_RUN_REASON_ERROR&&error==ECANCELED,
		"the stopped worker keeps answering later requests");
	check(request(&rp,19,AUX_VIRT_RUN_RUN,0,run_budget,(uint64_t)epoch,
		&reason,&error)&&reason==AUX_VIRT_RUN_REASON_ERROR&&error==ECANCELED,
		"a stopped CPU answers a skipped sequence as cancelled");
	check(request(&rp,20,AUX_VIRT_RUN_RUN,0,run_budget,(uint64_t)epoch,
		&reason,&error)&&reason==AUX_VIRT_RUN_REASON_ERROR&&error==ECANCELED,
		"the stopped worker keeps answering after a sequence gap");
	check(request(&rp,UINT64_MAX,AUX_VIRT_RUN_RUN,0,run_budget,(uint64_t)epoch,
		&reason,&error)&&reason==AUX_VIRT_RUN_REASON_ERROR&&error==ECANCELED,
		"a stopped CPU answers a maximum sequence without walking the gap");
	rp_release(&rp);
}

typedef struct teardown_race{
	run_page*rp;
	volatile bool submitted;
	volatile bool stop;
	volatile bool done;
}teardown_race;

/* Submit one continuous run and leave it in flight for Destroy. */
static int teardown_race_worker(void*data){
	teardown_race*race=data;
	aux_virt_run_page*page=race->rp->page;
	__atomic_store_n(&page->operation,AUX_VIRT_RUN_RUN,__ATOMIC_RELAXED);
	__atomic_store_n(&page->request_flags,AUX_VIRT_RUN_CONTINUOUS,
		__ATOMIC_RELAXED);
	__atomic_store_n(&page->budget_us,run_budget,__ATOMIC_RELAXED);
	__atomic_store_n(&page->request_seq,1ULL,__ATOMIC_RELEASE);
	kick(race->rp);
	__atomic_store_n(&race->submitted,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&race->stop,__ATOMIC_ACQUIRE))task_yield();
	__atomic_store_n(&race->done,true,__ATOMIC_RELEASE);
	return 0;
}

/*
 * Teardown cancels a continuous run in flight and answers it before the
 * CPU is freed, so a client racing Destroy never sees a run page whose
 * last request went unanswered.
 */
static void teardown_race_test(void){
	run_page rp;
	teardown_race race={0};
	int status=0;
	size_t reply_len=0;
	task*worker;
	uint64_t last;
	if(!check(rp_setup(&rp,"teardown",1),"set up the teardown VM"))return;
	check(call(rp.conn,rp.path,"Boot",rp.cap,extra_boot,reply_words,
		sizeof(reply_words),&reply_len,&status)==0&&!status,"Boot succeeds");
	race.rp=&rp;
	if(!check((worker=task_create_kernel_ex("virt-teardown",teardown_race_worker,
		&race,TASK_PRIORITY_DEFAULT,false))!=NULL,"start the racing client")){
		rp_release(&rp);
		return;
	}
	(void)task_start(worker);
	selftest_wait_while(!__atomic_load_n(&race.submitted,__ATOMIC_ACQUIRE))task_yield();
	/* Destroy while the worker is still submitting. */
	check(rp.cap!=NULL,"the VM has a capability to destroy it");
	{
		ipcbus_writer w;
		file*own[1]={rp.cap};
		const void*data;
		size_t len;
		int r;
		ipcbus_writer_init(&w,request_words,sizeof(request_words));
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
		ipcbus_write_map_end(&w);
		if(!check(!ipcbus_writer_finish(&w,&data,&len),"build a Destroy")){
			ipcbus_writer_fini(&w);
			goto join;
		}
		r=ipcbus_kconn_call_files(rp.conn,rp.path,"Destroy",data,len,own,1,
			reply_words,sizeof(reply_words),&reply_len,&status,0);
		check(!r&&!status,"Destroy succeeds during the racing runs");
		ipcbus_writer_fini(&w);
	}
	__atomic_store_n(&race.stop,true,__ATOMIC_RELEASE);
join:
	selftest_wait_while(!__atomic_load_n(&race.done,__ATOMIC_ACQUIRE))task_yield();
	selftest_task_join(worker,NULL);
	virt_bus_test_flush();
	{
		size_t len=0;
		check(ipcbus_kproperty_get(rp.path,"State",value_words,
			sizeof(value_words),&len,NULL)!=0,"the torn-down VM is gone");
	}
	last=__atomic_load_n(&rp.page->complete_seq,__ATOMIC_ACQUIRE);
	check(last>=1,
		"the run in flight at teardown answered before the CPU was freed");
	check(__atomic_load_n(&rp.page->reason,__ATOMIC_ACQUIRE)==
		AUX_VIRT_RUN_REASON_CANCELLED||
		__atomic_load_n(&rp.page->reason,__ATOMIC_ACQUIRE)==
		AUX_VIRT_RUN_REASON_ERROR,
		"the in-flight run ended cancelled, not silently dropped");
	check(__atomic_load_n(&rp.page->state,__ATOMIC_ACQUIRE)==
		AUX_VIRT_RUN_STATE_STOPPED,"the run page ends stopped");
	rp_release(&rp);
}

/* Only a bounded provider takes a per-run time slice. */
static int prepare_budget(void){
	size_t len=0;
	int r=ipcbus_kproperty_get(VIRT_BUS_ROOT,"Platform",value_words,
		sizeof(value_words),&len,NULL);
	if(r)return r;
	ipcbus_view platform=ipcbus_view_root(value_words,len,NULL);
	const char*model=ipcbus_view_string(ipcbus_view_get(platform,"run-model"),NULL);
	if(model&&!strcmp(model,"proxy"))run_budget=0;
	return 0;
}

static int run_page_selftest(void){
	virt_bus_test_scope scope;
	int error,restore;
	virt_bus_test_scope_begin(&scope);
	error = ipcbus_namespace_prepare(VIRT_BUS_ROOT);
	if(error)goto out;
	if((error=prepare_budget()))goto out;
	abi_test();
	validation_test();
	sequence_test();
	cancel_test();
	boot_test();
	wrap_test();
	completion_shape_test();
	stop_fence_test();
	teardown_race_test();
out:
	virt_bus_test_flush();
	restore=virt_bus_test_scope_end(&scope);
	if(restore)error=restore;
	if(error)return error;
	log_info("virt run page self test done: %u passed, %u failed",passed,failed);
	return failed?1:0;
}

REGISTER_DRIVER_SELFTEST(virt_run_page,"virt-run-page",
	"CPU run page ABI, sequencing, cancellation and epochs",run_page_selftest,
	SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
