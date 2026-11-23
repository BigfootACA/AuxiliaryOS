/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dm-teardown"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/storage/block.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/dm/dm-internal.h"

typedef struct dm_teardown_fixture dm_teardown_fixture;

typedef struct dm_teardown_job{
	dm_teardown_fixture*fixture;
	int remove,detach,io;
}dm_teardown_job;

struct dm_teardown_fixture{
	blk_crypto_profile profile;
	dm_default_key_binding binding;
	gendisk*source,*mapped;
	const blk_crypto_key*last_programmed;
	completion io_entered,io_release,teardown_started,evict_waiting;
	unsigned programs,evicts,submits;
	int program_error,evict_error;
	bool block_io;
	uint8_t buffer[4096];
};

static dm_teardown_fixture*teardown_waiting;

static void teardown_evict_wait_hook(void){
	if(teardown_waiting)complete(&teardown_waiting->evict_waiting);
}

static void teardown_started_hook(void){
	if(teardown_waiting)complete(&teardown_waiting->teardown_started);
}

static int teardown_program(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	dm_teardown_fixture*fixture=profile?profile->private:NULL;
	if(!fixture||slot||!key||key->size!=100)return EINVAL;
	fixture->programs++;
	fixture->last_programmed=key;
	return fixture->program_error;
}

static int teardown_evict(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	dm_teardown_fixture*fixture=profile?profile->private:NULL;
	if(!fixture||slot||!key||key->size!=100)return EINVAL;
	fixture->evicts++;
	return fixture->evict_error;
}

static int teardown_submit(gendisk*disk,bio*b){
	dm_teardown_fixture*fixture=disk?disk->private:NULL;
	if(!fixture)return EINVAL;
	fixture->submits++;
	if(fixture->block_io){
		fixture->block_io=false;
		complete(&fixture->io_entered);
		while(wait_for_completion(&fixture->io_release))task_yield();
	}
	bio_endio(b,0);
	return 0;
}

static const block_device_operations teardown_ops={.submit=teardown_submit};

static int teardown_fixture_init(dm_teardown_fixture*f,const char*name,dev_t dev){
	dm_default_key_params params={.sector_size=4096,.wrapped_key=true,.skip=true};
	uint8_t bytes[100];
	blk_crypto_key key;
	gendisk*reference=NULL;
	int r;
	for(size_t index=0;index<sizeof(bytes);index++)bytes[index]=(uint8_t)(index+0x30);
	memzero(f,sizeof(*f));
	completion_init(&f->io_entered,"dm-teardown-io-entered");
	completion_init(&f->io_release,"dm-teardown-io-release");
	completion_init(&f->teardown_started,"dm-teardown-started");
	completion_init(&f->evict_waiting,"dm-teardown-evict-waiting");
	if((r=blk_crypto_init_key(&key,bytes,sizeof(bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096))!=0)return r;
	if((r=blk_crypto_profile_init(&f->profile,1))!=0)return r;
	f->profile.private=f;
	f->profile.ll_ops=(blk_crypto_ll_ops){.keyslot_program=teardown_program,.keyslot_evict=teardown_evict};
	f->profile.max_dun_bytes_supported=8;
	f->profile.key_types_supported=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED;
	f->profile.modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=4096;
	if((r=ramdisk_create(name,dev,32768,&f->source))!=0)goto fail_profile;
	f->source->queue->crypto_profile=&f->profile;
	f->source->ops=&teardown_ops;
	f->source->private=f;
	if(!(reference=blk_disk_get_by_name(name))){r=ENODEV;goto fail_source;}
	{
		dm_target target={0};
		if((r=dm_target_default_key(&target,0,32,reference,0,&params,&key))!=0){
			blk_disk_put(reference);
			reference=NULL;
			goto fail_source;
		}
		reference=NULL;
		if((r=dm_create(name,NULL,&target,1,false,&f->mapped))!=0){
			dm_target_destroy(&target);
			goto fail_source;
		}
	}
	explicit_bzero(&key,sizeof(key));
	explicit_bzero(bytes,sizeof(bytes));
	return 0;
fail_source:
	del_disk(f->source);
	f->source=NULL;
fail_profile:
	blk_crypto_profile_destroy(&f->profile);
	explicit_bzero(&key,sizeof(key));
	explicit_bzero(bytes,sizeof(bytes));
	return r;
}

static int teardown_io_job(void*arg){
	dm_teardown_job*job=arg;
	job->io=blk_read(job->fixture->mapped,0,job->fixture->buffer,sizeof(job->fixture->buffer));
	return 0;
}

static int teardown_remove_job(void*arg){
	dm_teardown_job*job=arg;
	job->remove=dm_remove(job->fixture->mapped);
	return 0;
}

static int teardown_detach_job(void*arg){
	dm_teardown_job*job=arg;
	job->detach=dm_default_key_detach(job->fixture->mapped,&job->fixture->binding);
	return 0;
}

static bool teardown_task_start(task**task,const char*name,runnable_t*entry,void*arg){
	*task=task_create_kernel_ex(name,entry,arg,TASK_PRIORITY_DEFAULT,false);
	return *task&&!task_start(*task);
}

static bool teardown_join(task**task,int*code){
	bool ok=*task&&!task_join(*task,code)&&!*code;
	*task=NULL;
	return ok;
}

static bool teardown_registered(dm_teardown_fixture*f){
	static dm_default_key_state states[DM_DEVICES_MAX];
	size_t count;
	bool found=false;
	if(!f->mapped->registered||!f->mapped->registry_registered||!f->mapped->removing)return false;
	count=dm_default_key_states(states,DM_DEVICES_MAX);
	found=false;
	for(size_t index=0;index<count&&index<DM_DEVICES_MAX;index++)
		if(!strcmp(states[index].name,f->mapped->name)){found=true;break;}
	return found;
}

static bool teardown_binding_zero(const dm_default_key_binding*binding){
	const uint8_t*bytes=(const uint8_t*)binding;
	for(size_t index=0;index<sizeof(*binding);index++)if(bytes[index])return false;
	return true;
}

static bool teardown_lease_evicts_once(unsigned*passed,unsigned*failed){
	static dm_teardown_fixture fixture;
	dm_teardown_job job={.fixture=&fixture};
	blk_crypto_keyslot*extra=NULL;
	task*worker=NULL;
	unsigned created=0,freed=0,zeroed=0,evicts;
	int code=0;
	#define verify(c,w) do{if(c){(*passed)++;}else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	dm_default_key_test_key_stats_reset();
	if(teardown_fixture_init(&fixture,"dm-teardown-lease",makedev(243,237))){
		verify(false,"initialize lease fixture");return false;
	}
	verify(!blk_read(fixture.mapped,0,fixture.buffer,sizeof(fixture.buffer)),"program lease key");
	verify(!blk_crypto_get_keyslot(&fixture.profile,fixture.last_programmed,&extra),
		"hold a request reference for delayed eviction");
	teardown_waiting=&fixture;
	verify(teardown_task_start(&worker,"dm-lease-detach",teardown_detach_job,&job),
		"start a blocked Detach");
	verify(!wait_for_completion(&fixture.evict_waiting),"Detach waits before the delayed clear");
	evicts=fixture.evicts;
	verify(!evicts,"Detach has not called the provider while a request is active");
	if(extra){blk_crypto_put_keyslot(extra);extra=NULL;}
	verify(teardown_join(&worker,&code)&&!job.detach,"Detach returns after the delayed eviction");
	verify(fixture.evicts==1,"the lease key is evicted exactly once");
	verify(fixture.binding.valid,"Detach publishes a valid lease");
	verify(!blk_crypto_evict_key_sync(&fixture.profile,fixture.binding.key)&&fixture.evicts==1,
		"a completed lease eviction is not repeated");
	verify(!dm_default_key_binding_close(&fixture.binding),"Close releases the detached lease");
	dm_default_key_test_key_stats(&created,&freed,&zeroed);
	verify(created&&freed==created&&zeroed==freed,"every mapping key is zeroed and freed once");
	teardown_waiting=NULL;
	if(fixture.source)del_disk(fixture.source);
	if(fixture.profile.initialized)blk_crypto_profile_destroy(&fixture.profile);
	#undef verify
	return true;
}

static bool teardown_delayed_failure(unsigned*passed,unsigned*failed){
	static dm_teardown_fixture fixture;
	dm_teardown_job job={.fixture=&fixture};
	blk_crypto_keyslot*extra=NULL;
	task*worker=NULL;
	unsigned evicts;
	int code=0;
	#define verify(c,w) do{if(c){(*passed)++;}else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(teardown_fixture_init(&fixture,"dm-teardown-fail",makedev(243,238))){
		verify(false,"initialize delayed-failure fixture");return false;
	}
	verify(!blk_read(fixture.mapped,0,fixture.buffer,sizeof(fixture.buffer)),"program failure key");
	verify(!blk_crypto_get_keyslot(&fixture.profile,fixture.last_programmed,&extra),
		"hold a request reference for a delayed failure");
	fixture.evict_error=EIO;
	teardown_waiting=&fixture;
	verify(teardown_task_start(&worker,"dm-fail-detach",teardown_detach_job,&job),
		"start a Detach awaiting the delayed failure");
	verify(!wait_for_completion(&fixture.evict_waiting),"Detach waits before the delayed clear failure");
	evicts=fixture.evicts;
	if(extra){blk_crypto_put_keyslot(extra);extra=NULL;}
	verify(teardown_join(&worker,&code)&&job.detach==EIO,
		"Detach returns the delayed clear error instead of dropping it");
	verify(fixture.evicts==1&&evicts==0,"the delayed clear called the provider once");
	verify(!fixture.binding.valid&&teardown_registered(&fixture),
		"a failed Detach leaves a fully registered, queryable mapping");
	verify(teardown_binding_zero(&fixture.binding),
		"a failed Detach leaves the binding all-zero");
	verify(dm_default_key_detach(fixture.mapped,&fixture.binding)==EIO&&fixture.evicts==1,
		"retrying the failed Detach returns poison without another provider call");
	teardown_waiting=NULL;
	#undef verify
	return true;
}

static bool teardown_failed_remove(unsigned*passed,unsigned*failed){
	static dm_teardown_fixture fixture;
	unsigned evicts;
	#define verify(c,w) do{if(c){(*passed)++;}else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(teardown_fixture_init(&fixture,"dm-teardown-remove-fail",makedev(243,239))){
		verify(false,"initialize failed-remove fixture");return false;
	}
	verify(!blk_read(fixture.mapped,0,fixture.buffer,sizeof(fixture.buffer)),"program failed-remove key");
	fixture.evict_error=EIO;
	verify(dm_remove(fixture.mapped)==EIO,"dm_remove reports the clear failure");
	evicts=fixture.evicts;
	verify(evicts==1,"dm_remove attempted the provider clear once");
	verify(teardown_registered(&fixture),"failed dm_remove keeps the device registered and queryable");
	verify(dm_remove(fixture.mapped)==EIO&&fixture.evicts==evicts,
		"retrying failed removal returns poison without another clear");
	#undef verify
	return true;
}

static bool teardown_concurrent_remove(unsigned*passed,unsigned*failed){
	static dm_teardown_fixture fixture;
	dm_teardown_job io={.fixture=&fixture},remove={.fixture=&fixture};
	task*io_task=NULL,*remove_task=NULL;
	int io_code=0,remove_code=0;
	unsigned freed=0,created=0,zeroed=0;
	#define verify(c,w) do{if(c){(*passed)++;}else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	dm_default_key_test_key_stats_reset();
	if(teardown_fixture_init(&fixture,"dm-teardown-concurrent",makedev(243,240))){
		verify(false,"initialize concurrent-remove fixture");return false;
	}
	fixture.block_io=true;
	verify(teardown_task_start(&io_task,"dm-io-blocked",teardown_io_job,&io),"start blocked I/O");
	verify(!wait_for_completion(&fixture.io_entered),"observe I/O holding the request reference");
	teardown_waiting=&fixture;
	verify(teardown_task_start(&remove_task,"dm-remove-waits",teardown_remove_job,&remove),
		"start removal while I/O is active");
	verify(!wait_for_completion(&fixture.teardown_started),"removal enters the teardown wait injection");
	complete_all(&fixture.io_release);
	verify(teardown_join(&io_task,&io_code)&&!io.io,"blocked I/O completes");
	verify(teardown_join(&remove_task,&remove_code)&&!remove.remove,
		"removal completes after the blocked I/O releases its reference");
	verify(fixture.evicts==1,"concurrent removal evicts exactly once");
	dm_default_key_test_key_stats(&created,&freed,&zeroed);
	verify(created&&freed==created&&zeroed==freed,"concurrent removal frees the mapping key once");
	teardown_waiting=NULL;
	if(fixture.source)del_disk(fixture.source);
	if(fixture.profile.initialized)blk_crypto_profile_destroy(&fixture.profile);
	#undef verify
	return true;
}

static bool teardown_concurrent_remove_detach(unsigned*passed,unsigned*failed){
	static dm_teardown_fixture fixture;
	dm_teardown_job io={.fixture=&fixture},remove={.fixture=&fixture},detach={.fixture=&fixture};
	task*io_task=NULL,*remove_task=NULL,*detach_task=NULL;
	int io_code=0,remove_code=0,detach_code=0;
	unsigned successes;
	#define verify(c,w) do{if(c){(*passed)++;}else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(teardown_fixture_init(&fixture,"dm-teardown-race",makedev(243,241))){
		verify(false,"initialize remove/detach race fixture");return false;
	}
	fixture.block_io=true;
	verify(teardown_task_start(&io_task,"dm-race-io",teardown_io_job,&io),"start race I/O");
	verify(!wait_for_completion(&fixture.io_entered),"observe race I/O reference");
	teardown_waiting=&fixture;
	verify(teardown_task_start(&remove_task,"dm-race-remove",teardown_remove_job,&remove),
		"start remove in the teardown race");
	verify(teardown_task_start(&detach_task,"dm-race-detach",teardown_detach_job,&detach),
		"start Detach in the teardown race");
	verify(!wait_for_completion(&fixture.teardown_started),"one teardown enters the teardown wait injection");
	complete_all(&fixture.io_release);
	verify(teardown_join(&io_task,&io_code)&&!io.io,"race I/O completes");
	verify(teardown_join(&remove_task,&remove_code),"join racing remove");
	verify(teardown_join(&detach_task,&detach_code),"join racing Detach");
	successes=(!remove.remove)+(!detach.detach);
	verify(successes==1,"exactly one remove or Detach wins the mapping teardown");
	if(fixture.evicts!=1)log_info("race evicts=%u programs=%u submits=%u remove=%d detach=%d",
		fixture.evicts,fixture.programs,fixture.submits,remove.remove,detach.detach);
	verify(fixture.evicts==1,"racing teardown evicts exactly once");
	if(fixture.binding.valid)verify(!dm_default_key_binding_close(&fixture.binding),"close raced lease");
	teardown_waiting=NULL;
	#undef verify
	return true;
}

static int dm_teardown_selftest(void){
	unsigned passed=0,failed=0;
	blk_crypto_test_set_evict_wait_hook(teardown_evict_wait_hook);
	dm_test_set_teardown_wait_hook(teardown_started_hook);
	teardown_lease_evicts_once(&passed,&failed);
	teardown_delayed_failure(&passed,&failed);
	teardown_failed_remove(&passed,&failed);
	teardown_concurrent_remove(&passed,&failed);
	teardown_concurrent_remove_detach(&passed,&failed);
	dm_test_set_teardown_wait_hook(NULL);
	blk_crypto_test_set_evict_wait_hook(NULL);
	teardown_waiting=NULL;
	log_info("=== dm teardown self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dm_teardown,"dm-teardown",
	"Wrapped key lease and teardown ordering",dm_teardown_selftest,SELFTEST_DEFAULT);
