/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "driver-remove-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>

typedef struct remove_fixture{
	device*dev;
	completion entered;
	completion release;
	unsigned calls;
	bool hold;
	int callback_result;
	int worker_result;
}remove_fixture;

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static int remove_callback(device*dev){
	remove_fixture*fixture=dev->data;
	__atomic_fetch_add(&fixture->calls,1,__ATOMIC_RELEASE);
	complete(&fixture->entered);
	if(fixture->hold)while(wait_for_completion(&fixture->release))task_yield();
	return fixture->callback_result;
}

static int remove_worker(void*data){
	remove_fixture*fixture=data;
	fixture->worker_result=driver_call_remove(fixture->dev);
	return 0;
}

static const driver test_driver={
	.id="remove-concurrency-selftest",
	.name="Driver removal concurrency fixture",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(remove_fixture),
	.remove=remove_callback,
};

static int driver_remove_selftest(void){
	device*dev=NULL;
	remove_fixture*fixture;
	task*worker=NULL;
	bool started=false;
	int code=-1;
	passed=failed=0;
	dev=device_create_by_driver(&test_driver);
	if(!check(dev!=NULL,"allocate a real driver object with callback backing"))goto done;
	fixture=dev->data;
	fixture->dev=dev;
	fixture->hold=true;
	completion_init(&fixture->entered,"remove-test-entered");
	completion_init(&fixture->release,"remove-test-release");
	dev->status=DEVICE_STARTED;
	worker=task_create_kernel_ex("remove-test",remove_worker,fixture,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker!=NULL,"create an independent removal caller"))goto cleanup;
	started=task_start(worker)==0;
	if(!check(started,"start the removal caller"))goto cleanup;
	if(!check(wait_for_completion_timeout(&fixture->entered,1000)==0,"remove callback is suspended outside the device lock"))goto cleanup;
	check(driver_call_remove(dev)==EBUSY,"a competing caller cannot execute the active remove callback");
	check(__atomic_load_n(&fixture->calls,__ATOMIC_ACQUIRE)==1,"only one callback enters while hardware teardown is suspended");
	spinlock_lock(&dev->lock);
	bool owned=dev->remove_running&&dev->remove_pending&&dev->status==DEVICE_REMOVING;
	spinlock_unlock(&dev->lock);
	check(owned,"the suspended removal retains explicit ownership and pending state");
	complete_all(&fixture->release);
	int joined=task_join(worker,&code);
	check(joined==0&&!code&&!fixture->worker_result,"the owning callback resumes and completes successfully");
	if(joined)goto cleanup;
	started=false;
	worker=NULL;
	check(dev->status==DEVICE_STOPPED&&!dev->remove_running&&!dev->remove_pending,"successful removal clears ownership and pending callbacks");
	check(driver_call_remove(dev)==0&&fixture->calls==1,"removing a stopped device never repeats the completed callback");
	fixture->hold=false;
	fixture->callback_result=EBUSY;
	dev->status=DEVICE_STARTED;
	check(driver_call_remove(dev)==EBUSY,"a busy callback retains a retryable device");
	check(dev->status==DEVICE_STARTED&&!dev->remove_running&&dev->remove_pending,"a busy result releases active ownership without losing the pending callback");
	fixture->callback_result=0;
	check(driver_call_remove(dev)==0&&fixture->calls==3,"a later retry invokes the pending callback exactly once");
	check(dev->status==DEVICE_STOPPED&&!dev->remove_running&&!dev->remove_pending,"retry success clears all removal state");
	dev->status=DEVICE_PROBING;
	check(driver_call_remove(dev)==EBUSY&&!dev->remove_running&&fixture->calls==3,"probe contention never claims removal ownership");
cleanup:
	complete_all(&fixture->release);
	if(started){
		if(task_join(worker,NULL)){
			check(false,"drain the removal task before releasing its backing");
			goto done;
		}
	}else if(worker)task_free(worker);
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
done:
	log_info("driver removal self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(driver_remove,"driver-remove","Concurrent device removal",driver_remove_selftest,SELFTEST_DEFAULT);
