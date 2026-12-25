/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A namespace's prepare runs on every lookup under its path: it publishes
 * once however many callers race, and leaves the state in use alone.
 */
#define TAG "prepare-once-test"
#include<defines.h>
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"../../ipc/ipcbus/ipcbus-private.h"

extern void(*dma_heap_test_create_hook)(unsigned i);
extern mutex*dma_heap_test_lock(void);
extern void dma_heap_test_unpublish(void);
extern void(*dma_cpu_test_create_hook)(void);
extern void dma_cpu_test_unpublish(void);
extern int(*media_test_virtual_hook)(void);
extern void media_test_virtual_reset(void);
extern int media_root_prepare(void);

#define HEAPS "/kernel/memory/heaps"
#define SYSTEM_HEAP HEAPS "/system"
#define CPU_BUFFERS "/kernel/memory/buffers"
#define RACERS 2U
#define USERS 4U
#define ROUNDS 200U

static unsigned passed,failed;

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)

typedef struct worker{
	const char*path;
	int result;
	completion done;
}worker;

static unsigned arrived;

/* Holds the first creator until a second one reaches the same place, or clearly will not. */
static void meet(void){
	__atomic_add_fetch(&arrived,1,__ATOMIC_ACQ_REL);
	for(unsigned i=0;i<100&&__atomic_load_n(&arrived,__ATOMIC_ACQUIRE)<RACERS;i++)task_msleep(1);
}

static void meet_heap(unsigned i){
	if(!i)meet();
}

static int lookup(void*arg){
	worker*w=arg;
	w->result=ipcbus_namespace_prepare(w->path);
	complete(&w->done);
	return 0;
}

static int heap_user(void*arg){
	static const char name[]="size";
	worker*w=arg;
	int r=0;
	for(unsigned i=0;!r&&i<ROUNDS;i++){
		uint8_t request[64],reply[64];
		ipcbus_writer q;
		const void*data;
		size_t len=0,out=0,nhandles=0;
		ipcbus_khandle handle[1];
		int status=0;
		if((r=ipcbus_namespace_prepare("/kernel")))break;
		ipcbus_writer_init(&q,request,sizeof(request));
		ipcbus_write_map_begin(&q);
		ipcbus_write_key(&q,name);
		ipcbus_write_int(&q,4096);
		ipcbus_write_map_end(&q);
		if(!(r=ipcbus_writer_finish(&q,&data,&len)))r=ipcbus_kconn_call_handles(NULL,SYSTEM_HEAP,"Allocate",data,len,NULL,0,
			reply,sizeof(reply),&out,&status,0,handle,1,&nhandles);
		ipcbus_writer_fini(&q);
		if(!r)r=status<0?-status:status;
		if(!r&&nhandles!=1)r=EIO;
		if(nhandles)file_unref(handle[0].file);
	}
	w->result=r;
	complete(&w->done);
	return 0;
}

static completion starting,release;
static int virtual_result,nested;

/* The starting caller: its own registration comes back, then it is held until the test lets it go. */
static int hold_start(void){
	nested=media_root_prepare();
	complete(&starting);
	wait_for_completion(&release);
	return virtual_result;
}

static int root(void*arg){
	worker*w=arg;
	w->result=media_root_prepare();
	complete(&w->done);
	return 0;
}

static bool spawn(worker*w){
	*w=(worker){.result=EINPROGRESS};
	completion_init(&w->done,"prepare-once");
	task*t=task_create_kernel("prepare-once",root,w);
	return t&&!task_start(t);
}

/* A second caller returns only once the devices are there, or with the first one's failure. */
static void virtual_start_tests(int result){
	static worker first,second;
	completion_init(&starting,"prepare-starting");
	completion_init(&release,"prepare-release");
	virtual_result=result;
	nested=EINPROGRESS;
	media_test_virtual_reset();
	media_test_virtual_hook=hold_start;
	if(!spawn(&first)||wait_for_completion_timeout(&starting,5000)){
		CHECK(false,"a first caller starts the virtual codecs");
		media_test_virtual_hook=NULL;
		complete(&release);
		return;
	}
	media_test_virtual_hook=NULL;
	bool waited=spawn(&second)&&wait_for_completion_timeout(&second.done,200)==ETIMEDOUT;
	complete(&release);
	CHECK(waited,"a second caller waits while the codecs register");
	CHECK(!nested,"the registration's own lookup does not wait for itself");
	bool done=!wait_for_completion_timeout(&first.done,5000)&&(!waited||!wait_for_completion_timeout(&second.done,5000));
	CHECK(done&&first.result==result&&second.result==result,result?"both see the failure":"both succeed");
}

/* Runs fn on n tasks and waits, bounded: a corrupted lock would leave them asleep for good. */
static bool run(int(*fn)(void*),worker*w,unsigned n,const char*path){
	for(unsigned i=0;i<n;i++){
		w[i]=(worker){.path=path,.result=EINPROGRESS};
		completion_init(&w[i].done,"prepare-once");
		task*t=task_create_kernel("prepare-once",fn,&w[i]);
		if(!t||task_start(t))return false;
	}
	bool good=true;
	for(unsigned i=0;i<n;i++)if(wait_for_completion_timeout(&w[i].done,20000)||w[i].result)good=false;
	return good;
}

static int prepare_once_selftest(void){
	static worker workers[USERS];
	passed=failed=0;
	CHECK(!ipcbus_namespace_prepare(HEAPS),"publish the heaps");
	mutex*lock=dma_heap_test_lock();
	mutex_lock_uninterruptible(lock);
	CHECK(!ipcbus_namespace_prepare(HEAPS),"look the heaps up while one is in use");
	/* 0 is taken: the lock was no longer held. */
	bool lost=!mutex_trylock(lock);
	mutex_unlock(lock);
	CHECK(!lost,"a lookup leaves a heap's held lock held");

	dma_heap_test_unpublish();
	arrived=0;
	dma_heap_test_create_hook=meet_heap;
	bool good=run(lookup,workers,RACERS,HEAPS);
	dma_heap_test_create_hook=NULL;
	CHECK(good&&arrived==1,"two first lookups publish the heaps once");
	CHECK(!ipcbus_namespace_prepare(HEAPS),"and later ones still succeed");

	dma_cpu_test_unpublish();
	arrived=0;
	dma_cpu_test_create_hook=meet;
	good=run(lookup,workers,RACERS,CPU_BUFFERS);
	dma_cpu_test_create_hook=NULL;
	CHECK(good&&arrived==1,"two first lookups publish the CPU access methods once");
	CHECK(!ipcbus_namespace_prepare(CPU_BUFFERS),"and later ones still succeed");

	CHECK(run(heap_user,workers,USERS,HEAPS),"allocations and lookups run together");

	CHECK(!media_root_prepare(),"set the media namespace up");
	virtual_start_tests(ENOMEM);
	virtual_start_tests(0);
	log_info("prepare once: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(prepare_once,"prepare-once","IPC namespaces publish once under concurrent lookups",
	prepare_once_selftest,SELFTEST_DEFAULT);
