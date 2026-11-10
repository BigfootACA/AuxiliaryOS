/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "image-backend-test"
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<image-plugin.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

#define RACE_WORKERS 8
#define RACE_ROUNDS 8

extern void image_backend_test_reset(void);

static int race_probe(const image_input*input,const char*mime,const char*extension){
	(void)input,(void)mime,(void)extension;
	return 0;
}

static int race_info(const image_input*input,const image_limits*limits,inspected_image*image){
	(void)input,(void)limits,(void)image;
	return ENOTSUP;
}

static int race_decode(const image_input*input,const image_limits*limits,bool animate,
	image_output*output){
	(void)input,(void)limits,(void)animate,(void)output;
	return ENOTSUP;
}

#define RACE_BACKEND(_round) { \
	.struct_size=sizeof(image_backend), \
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR, \
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR, \
	.name="race-" #_round, \
	.encoding=IMAGE_ENCODING_UNKNOWN, \
	.probe=race_probe,.info=race_info,.decode=race_decode, \
}

static image_backend race_backends[RACE_ROUNDS]={
	RACE_BACKEND(0),RACE_BACKEND(1),RACE_BACKEND(2),RACE_BACKEND(3),
	RACE_BACKEND(4),RACE_BACKEND(5),RACE_BACKEND(6),RACE_BACKEND(7),
};

static unsigned race_ready,race_go;
static int race_registered,race_duplicates,race_errors;
static unsigned checks_passed,checks_failed;

static int race_worker(void*data){
	const image_backend*backend=data;
	int r;
	__atomic_add_fetch(&race_ready,1,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&race_go,__ATOMIC_ACQUIRE))task_yield();
	r=image_backend_register(backend);
	if(!r)__atomic_add_fetch(&race_registered,1,__ATOMIC_RELAXED);
	else if(r==EEXIST)__atomic_add_fetch(&race_duplicates,1,__ATOMIC_RELAXED);
	else __atomic_add_fetch(&race_errors,1,__ATOMIC_RELAXED);
	return 0;
}

static bool check(bool ok,const char*what){
	if(ok){
		checks_passed++;
		return true;
	}
	checks_failed++;
	log_error("FAIL: %s",what);
	return false;
}

static int image_backend_selftest(void){
	checks_passed=checks_failed=0;
	for(unsigned round=0;round<RACE_ROUNDS;round++){
		task*tasks[RACE_WORKERS]={0};
		bool running[RACE_WORKERS]={0};
		bool started=true;
		image_backend_test_reset();
		__atomic_store_n(&race_ready,0,__ATOMIC_RELAXED);
		__atomic_store_n(&race_go,0,__ATOMIC_RELAXED);
		__atomic_store_n(&race_registered,0,__ATOMIC_RELAXED);
		__atomic_store_n(&race_duplicates,0,__ATOMIC_RELAXED);
		__atomic_store_n(&race_errors,0,__ATOMIC_RELAXED);
		for(unsigned index=0;index<RACE_WORKERS;index++){
			tasks[index]=task_create_kernel_ex("image-backend",race_worker,
				&race_backends[round],TASK_PRIORITY_DEFAULT,false);
			if(!tasks[index]){
				started=false;
				break;
			}
			if(task_start(tasks[index])!=0)started=false;
			else running[index]=true;
			if(!started)break;
		}
		if(started){
			while(__atomic_load_n(&race_ready,__ATOMIC_ACQUIRE)<RACE_WORKERS)
				task_yield();
			__atomic_store_n(&race_go,true,__ATOMIC_RELEASE);
		}else __atomic_store_n(&race_go,true,__ATOMIC_RELEASE);
		for(unsigned index=0;index<RACE_WORKERS;index++)if(tasks[index]){
			if(running[index])task_join(tasks[index],NULL);
			else task_free(tasks[index]);
		}
		check(started,"start every concurrent image backend registrar");
		check(race_registered==1&&race_duplicates==RACE_WORKERS-1&&
			race_errors==0,"publish one winner for a concurrent backend registration");
	}
	image_backend_test_reset();
	log_info("image backend self test done: %u passed, %u failed",
		checks_passed,checks_failed);
	return checks_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(image_backend,"image-backend",
	"image backend publication is serialized",image_backend_selftest,SELFTEST_DEFAULT);
