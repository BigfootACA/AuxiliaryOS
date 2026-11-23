/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dm-negative"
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
#include<kernel/task/sync.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/storage/dm/dm-internal.h"

/*
 * The owned detached lease added this callout.  The pre-fix trees only have a
 * borrowed key, so their red run compiles with DM_NEGATIVE_OLD_TREE and uses
 * this test-side shim instead of an unresolved symbol.
 */
#ifdef DM_NEGATIVE_OLD_TREE
static int dm_negative_binding_close(dm_default_key_binding*binding){
	if(!binding)return EINVAL;
	memzero(binding,sizeof(*binding));
	return 0;
}
#define dm_default_key_binding_close dm_negative_binding_close
#else
extern int dm_default_key_binding_close(dm_default_key_binding*binding);
#endif

typedef struct neg_fixture{
	blk_crypto_profile profile;
	gendisk*source,*mapped;
	dm_default_key_binding binding;
	const blk_crypto_key*last_key;
	blk_crypto_key programmed;
	unsigned programs,evicts,derives,submits;
	int program_error,evict_error,derive_error;
	bool programmed_valid;
	uint8_t buffer[4096];
}neg_fixture;

typedef struct neg_job{
	neg_fixture*fixture;
	completion started,done;
	int rc;
}neg_job;

static int neg_program(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	neg_fixture*fixture=profile?profile->private:NULL;
	(void)slot;
	if(!fixture||!key||key->size!=100)return EINVAL;
	fixture->programs++;
	fixture->last_key=key;
	fixture->programmed=*key;
	fixture->programmed_valid=true;
	return fixture->program_error;
}

static int neg_evict(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	neg_fixture*fixture=profile?profile->private:NULL;
	(void)slot;
	if(!fixture||!key||key->size!=100)return EINVAL;
	fixture->evicts++;
	return fixture->evict_error;
}

static int neg_derive(blk_crypto_profile*profile,const uint8_t*eph_key,
	size_t eph_key_size,uint8_t secret[BLK_CRYPTO_SW_SECRET_SIZE]
){
	neg_fixture*fixture=profile?profile->private:NULL;
	(void)eph_key;(void)eph_key_size;
	if(!fixture||!secret)return EINVAL;
	fixture->derives++;
	memzero(secret,BLK_CRYPTO_SW_SECRET_SIZE);
	return fixture->derive_error;
}

static int neg_submit(gendisk*disk,bio*b){
	neg_fixture*fixture=disk?disk->private:NULL;
	if(!fixture)return EINVAL;
	fixture->submits++;
	bio_endio(b,0);
	return 0;
}

static const block_device_operations neg_ops={.submit=neg_submit};

static bool neg_all_zero(const void*data,size_t size){
	const uint8_t*bytes=data;
	for(size_t index=0;index<size;index++)if(bytes[index])return false;
	return true;
}

static int neg_profile_init(neg_fixture*fixture,unsigned slots){
	memzero(fixture,sizeof(*fixture));
	if(blk_crypto_profile_init(&fixture->profile,slots))return EIO;
	fixture->profile.private=fixture;
	fixture->profile.ll_ops=(blk_crypto_ll_ops){
		.keyslot_program=neg_program,.keyslot_evict=neg_evict,.derive_sw_secret=neg_derive,
	};
	fixture->profile.max_dun_bytes_supported=8;
	fixture->profile.key_types_supported=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED;
	fixture->profile.modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=4096;
	return 0;
}

static int neg_map_init(neg_fixture*fixture,const char*name,dev_t dev,blk_crypto_key*key){
	dm_default_key_params params={.sector_size=4096,.wrapped_key=true,.skip=true};
	gendisk*reference=NULL;
	dm_target target={0};
	int r;
	if((r=neg_profile_init(fixture,1))!=0)return r;
	if((r=ramdisk_create(name,dev,32768,&fixture->source))!=0)goto fail;
	fixture->source->queue->crypto_profile=&fixture->profile;
	fixture->source->ops=&neg_ops;
	fixture->source->private=fixture;
	if(!(reference=blk_disk_get_by_name(name))){r=ENODEV;goto fail;}
	if((r=dm_target_default_key(&target,0,32,reference,0,&params,key))!=0){
		blk_disk_put(reference);
		reference=NULL;
		goto fail;
	}
	reference=NULL;
	if((r=dm_create(name,NULL,&target,1,false,&fixture->mapped))!=0){
		dm_target_destroy(&target);
		goto fail;
	}
	return 0;
fail:
	if(reference)blk_disk_put(reference);
	if(fixture->source){del_disk(fixture->source);fixture->source=NULL;}
	if(fixture->profile.initialized)blk_crypto_profile_destroy(&fixture->profile);
	return r?r:EIO;
}

static void neg_key_bytes(uint8_t*bytes,size_t size,uint8_t tag){
	for(size_t index=0;index<size;index++)bytes[index]=(uint8_t)(tag+index);
}

static void neg_caller_key_cleared(unsigned*passed,unsigned*failed){
	static neg_fixture fixture;
	blk_crypto_key caller;
	uint8_t bytes[100];
	bool ready=false;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: caller-key: %s",w);}}while(0)
	neg_key_bytes(bytes,sizeof(bytes),0x20);
	if(blk_crypto_init_key(&caller,bytes,sizeof(bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize the caller key");goto out;}
	if(neg_map_init(&fixture,"dm-negative-caller",makedev(243,242),&caller)){
		verify(false,"create the caller-key mapping");goto out;
	}
	ready=true;
	explicit_bzero(&caller,sizeof(caller));
	verify(!blk_read(fixture.mapped,0,fixture.buffer,sizeof(fixture.buffer)),
		"mapping I/O succeeds after the caller clears its key");
	verify(fixture.programmed_valid&&!memcmp(fixture.programmed.bytes,bytes,sizeof(bytes)),
		"the programmed key is the original copy, not the cleared caller key");
out:
	if(ready&&fixture.mapped)verify(!dm_remove(fixture.mapped),"remove the caller-key mapping");
	if(fixture.source)del_disk(fixture.source);
	if(fixture.profile.initialized)blk_crypto_profile_destroy(&fixture.profile);
	explicit_bzero(&caller,sizeof(caller));
	explicit_bzero(bytes,sizeof(bytes));
	#undef verify
}

static int neg_detach_job(void*arg){
	neg_job*job=arg;
	complete(&job->started);
	job->rc=dm_default_key_detach(job->fixture->mapped,&job->fixture->binding);
	complete(&job->done);
	return 0;
}

static void neg_evict_once(unsigned*passed,unsigned*failed){
	static neg_fixture fixture;
	blk_crypto_key caller;
	blk_crypto_keyslot*extra=NULL;
	task*worker=NULL;
	neg_job job={0};
	uint8_t bytes[100];
	int code=0,r;
	bool started=false,finished=false;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: evict-once: %s",w);}}while(0)
	neg_key_bytes(bytes,sizeof(bytes),0x40);
	if(blk_crypto_init_key(&caller,bytes,sizeof(bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize the detached key");goto out;}
	if(neg_map_init(&fixture,"dm-negative-evict",makedev(243,243),&caller)){
		verify(false,"create the delayed-evict mapping");goto out;
	}
	verify(!blk_read(fixture.mapped,0,fixture.buffer,sizeof(fixture.buffer)),
		"program the mapping key before Detach");
	verify(fixture.last_key&&!blk_crypto_get_keyslot(&fixture.profile,fixture.last_key,&extra),
		"hold a request reference across Detach");
	job=(neg_job){.fixture=&fixture};
	completion_init(&job.started,"dm-negative-detach-started");
	completion_init(&job.done,"dm-negative-detach-done");
	worker=task_create_kernel_ex("dm-negative-detach",neg_detach_job,&job,TASK_PRIORITY_DEFAULT,false);
	started=worker&&!task_start(worker);
	verify(started,"start Detach while the request reference is held");
	if(started)verify(!wait_for_completion(&job.started),"Detach reached the provider wait");
	r=started?wait_for_completion_timeout(&job.done,50):ETIMEDOUT;
	if(!r)finished=true;
	verify(r==ETIMEDOUT,"Detach does not return before the request reference leaves");
	if(extra){blk_crypto_put_keyslot(extra);extra=NULL;}
	if(started&&!finished)finished=!wait_for_completion_timeout(&job.done,5000);
	verify(finished,"Detach finishes after the reference leaves");
	if(worker&&finished)verify(!task_join(worker,&code)&&!code,"join the Detach task");
	worker=NULL;
	verify(finished&&!job.rc,"Detach returns success after the delayed eviction");
	verify(fixture.evicts==1,"the provider evicts exactly once");
	verify(fixture.binding.valid,"a successful Detach publishes the binding");
out:
	if(extra)blk_crypto_put_keyslot(extra);
	if(worker)task_join(worker,&code);
	if(fixture.binding.valid)
		verify(!dm_default_key_binding_close(&fixture.binding),"close the detached lease");
	if(fixture.source)del_disk(fixture.source);
	if(fixture.profile.initialized)blk_crypto_profile_destroy(&fixture.profile);
	explicit_bzero(&caller,sizeof(caller));
	explicit_bzero(bytes,sizeof(bytes));
	#undef verify
}

static void neg_poison_entries(unsigned*passed,unsigned*failed){
	static neg_fixture fixture;
	blk_crypto_key key_a,key_b,key_c;
	blk_crypto_keyslot*slot=NULL;
	uint8_t bytes[100],secret[BLK_CRYPTO_SW_SECRET_SIZE];
	unsigned programs,evicts,derives;
	bool destroyed=false;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: poison: %s",w);}}while(0)
	if(neg_profile_init(&fixture,2)){verify(false,"initialize the two-slot profile");goto out;}
	neg_key_bytes(bytes,sizeof(bytes),0x60);
	if(blk_crypto_init_key(&key_a,bytes,sizeof(bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize key A");goto out;}
	bytes[0]^=0x80;
	if(blk_crypto_init_key(&key_b,bytes,sizeof(bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize key B");goto out;}
	bytes[0]^=0x40;
	if(blk_crypto_init_key(&key_c,bytes,sizeof(bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize key C");goto out;}
	verify(!blk_crypto_get_keyslot(&fixture.profile,&key_a,&slot),"program the first slot");
	if(slot){blk_crypto_put_keyslot(slot);slot=NULL;}
	fixture.program_error=EIO;
	verify(blk_crypto_get_keyslot(&fixture.profile,&key_b,&slot)==EIO,
		"a later program failure poisons the profile");
	if(slot){blk_crypto_put_keyslot(slot);slot=NULL;}
	fixture.program_error=0;
	programs=fixture.programs,evicts=fixture.evicts,derives=fixture.derives;
	verify(blk_crypto_get_keyslot(&fixture.profile,&key_c,&slot)==EIO,
		"a fresh reservation returns the poison error");
	if(slot){blk_crypto_put_keyslot(slot);slot=NULL;}
	verify(blk_crypto_evict_key(&fixture.profile,&key_a)==EIO,
		"eviction returns the poison error");
	verify(blk_crypto_reprogram_all_keys(&fixture.profile)==EIO,
		"reprogram returns the poison error");
	memzero(secret,sizeof(secret));
	verify(blk_crypto_derive_sw_secret(&fixture.profile,bytes,sizeof(bytes),secret)==EIO,
		"software-secret derivation returns the poison error");
	verify(blk_crypto_profile_destroy(&fixture.profile)==EIO,
		"profile destruction returns the poison error");
	destroyed=true;
	verify(fixture.programs==programs&&fixture.evicts==evicts&&fixture.derives==derives,
		"no provider entry runs after poison");
out:
	if(slot)blk_crypto_put_keyslot(slot);
	if(!destroyed&&fixture.profile.initialized)blk_crypto_profile_destroy(&fixture.profile);
	explicit_bzero(&key_a,sizeof(key_a));explicit_bzero(&key_b,sizeof(key_b));
	explicit_bzero(&key_c,sizeof(key_c));explicit_bzero(bytes,sizeof(bytes));
	explicit_bzero(secret,sizeof(secret));
	#undef verify
}

static void neg_detach_failure(unsigned*passed,unsigned*failed){
	static neg_fixture fixture;
	static dm_default_key_state states[DM_DEVICES_MAX];
	blk_crypto_key caller;
	dm_default_key_binding binding;
	uint8_t bytes[100];
	size_t count;
	bool found=false;
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: detach-failure: %s",w);}}while(0)
	neg_key_bytes(bytes,sizeof(bytes),0x10);
	if(blk_crypto_init_key(&caller,bytes,sizeof(bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize the failure key");goto out;}
	if(neg_map_init(&fixture,"dm-negative-failure",makedev(243,244),&caller)){
		verify(false,"create the failed-Detach mapping");goto out;
	}
	verify(!blk_read(fixture.mapped,0,fixture.buffer,sizeof(fixture.buffer)),
		"program the failure mapping key");
	fixture.evict_error=EIO;
	memzero(&binding,sizeof(binding));
	r=dm_default_key_detach(fixture.mapped,&binding);
	verify(r==EIO,"Detach reports the provider clear failure");
	verify(neg_all_zero(&binding,sizeof(binding)),"a failed Detach leaves the binding all-zero");
	verify(fixture.mapped->registered&&fixture.mapped->registry_registered,
		"a failed Detach keeps the mapping registered");
	count=dm_default_key_states(states,DM_DEVICES_MAX);
	for(size_t index=0;index<count&&index<DM_DEVICES_MAX;index++)
		if(!strcmp(states[index].name,fixture.mapped->name)){found=true;break;}
	verify(found,"a failed Detach keeps the mapping queryable");
out:
	/* The poisoned mapping is terminal until reboot; keep it and its key. */
	explicit_bzero(&caller,sizeof(caller));
	explicit_bzero(&binding,sizeof(binding));
	explicit_bzero(bytes,sizeof(bytes));
	#undef verify
}

static int dm_negative_selftest(void){
	unsigned passed=0,failed=0,before_passed,before_failed;
	#define run(name,test) do{ \
		before_passed=passed,before_failed=failed; \
		test(&passed,&failed); \
		log_info("dm-negative: %s: %u passed, %u failed",name, \
			passed-before_passed,failed-before_failed); \
	}while(0)
	run("caller-key-clearing",neg_caller_key_cleared);
	run("provider-evict-once",neg_evict_once);
	run("poison-provider-entries",neg_poison_entries);
	run("failed-detach-binding",neg_detach_failure);
	#undef run
	log_info("=== dm wrapped negative self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dm_negative,"dm-negative",
	"Wrapped key clearing, single eviction and poison paths",dm_negative_selftest,SELFTEST_DEFAULT);
