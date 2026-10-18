/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "crypto-hash-test"
#include<kernel/crypt/hash.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<string.h>
#include<limits.h>
#include"../fixtures/hash-vectors.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static void algorithm_tests(crypto_algorithm algorithm,const hash_vector*vector){
	crypto_hash*hash=crypto_hash_create(algorithm),*copy=NULL;
	uint8_t digest[CRYPTO_SHA512_DIGEST_SIZE+1];
	if(!hash){
		check(false,"allocate a supported hash context");
		return;
	}
	check(crypto_hash_size(algorithm)==vector->size,"advertise the exact digest size");
	check(!crypto_hash_update(hash,NULL,0)&&!crypto_hash_update(hash,"a",1),"zero update and first streaming fragment");
	copy=crypto_hash_clone(hash);
	if(check(copy!=NULL,"clone an in-progress context")){
		check(!crypto_hash_update(hash,"bc",2)&&!crypto_hash_update(copy,"b",1)&&!crypto_hash_update(copy,"c",1),"independent split updates");
		check(crypto_hash_final(hash,digest,vector->size-1)==EMSGSIZE,"short output leaves the stream active");
		memset(digest,0xa5,sizeof(digest));
		check(!crypto_hash_final(hash,digest,vector->size)&&hash_matches(digest,vector->abc,vector->size),"standard abc digest after a rejected final");
		check(digest[vector->size]==0xa5,"final writes only its exact digest length");
		check(!crypto_hash_final(copy,digest,sizeof(digest))&&hash_matches(digest,vector->abc,vector->size),"cloned stream matches its independent known answer");
		check(crypto_hash_update(hash,"x",1)==EINVAL&&crypto_hash_final(hash,digest,sizeof(digest))==EINVAL,"finalized contexts reject update and final");
		crypto_hash*invalid=crypto_hash_clone(hash);
		check(!invalid&&errno==EINVAL,"finalized contexts cannot be cloned");
		crypto_hash_free(invalid);
	}
	crypto_hash_free(copy);
	crypto_hash_free(hash);
	hash=crypto_hash_create(algorithm);
	if(!hash){
		check(false,"allocate an empty-message context");
		return;
	}
	check(crypto_hash_update(hash,NULL,1)==EINVAL,"nonempty NULL source is rejected without consuming the stream");
	check(!crypto_hash_final(hash,digest,sizeof(digest))&&hash_matches(digest,vector->empty,vector->size),"empty digest survives rejected updates");
	crypto_hash_free(hash);
#if SIZE_MAX==UINT64_MAX
	hash=crypto_hash_create(algorithm);
	if(check(hash!=NULL,"allocate an overflow-check context")){
		check(!crypto_hash_update(hash,"abc",3)&&crypto_hash_update(hash,"a",SIZE_MAX)==EOVERFLOW,"overflow is rejected before reading the source");
		check(!crypto_hash_final(hash,digest,sizeof(digest))&&hash_matches(digest,vector->abc,vector->size),"overflow preserves the previous stream");
		crypto_hash_free(hash);
	}
#endif
}

typedef struct hash_worker{
	crypto_hash*hash;
	completion*start;
}hash_worker;

static int update_worker(void*context){
	hash_worker*worker=context;
	if(wait_for_completion_timeout(worker->start,3000))return ETIMEDOUT;
	for(unsigned i=0;i<400;i++)if(crypto_hash_update(worker->hash,"a",1))return EIO;
	return 0;
}

static void concurrent_test(void){
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	if(!hash){
		check(false,"allocate concurrent SHA256 context");
		return;
	}
	completion start;
	completion_init(&start,"hash-start");
	hash_worker worker={hash,&start};
	task*threads[4]={0};
	bool started[4]={0},ready=true;
	for(unsigned i=0;i<ARRAY_SIZE(threads);i++){
		threads[i]=task_create_kernel_ex("hash-update",update_worker,&worker,TASK_PRIORITY_DEFAULT,false);
		if(!threads[i]||task_start(threads[i]))ready=false;
		else started[i]=true;
	}
	check(ready,"start competing incremental hash workers");
	complete_all(&start);
	for(unsigned i=0;i<ARRAY_SIZE(threads);i++){
		int code=-1;
		if(started[i])check(!task_join(threads[i],&code)&&!code,"concurrent updates complete without lost fragments");
		else if(threads[i])task_free(threads[i]);
	}
	uint8_t digest[CRYPTO_SHA256_DIGEST_SIZE];
	if(ready)check(
		!crypto_hash_final(hash,digest,sizeof(digest))&&
		hash_matches(digest,"02bd176809d7b8345bc400174bf2003f5d9826b979d46359d7e873226f3e7038",sizeof(digest)),
		"four serialized streams produce the independent 1600-byte known answer"
	);
	crypto_hash_free(hash);
}

static int hash_selftest(void){
	static const crypto_algorithm algorithms[]={
		CRYPTO_ALGORITHM_MD5,CRYPTO_ALGORITHM_SHA1,CRYPTO_ALGORITHM_SHA224,
		CRYPTO_ALGORITHM_SHA256,CRYPTO_ALGORITHM_SHA384,CRYPTO_ALGORITHM_SHA512,
	};
	passed=failed=0;
	check(!crypto_hash_size(CRYPTO_ALGORITHM_AES_CBC),"non-hash algorithms have no digest size");
	crypto_hash*invalid=crypto_hash_create(CRYPTO_ALGORITHM_AES_CBC);
	check(!invalid&&errno==ENOTSUP,"non-hash algorithms cannot allocate a context");
	crypto_hash_free(invalid);
	uint8_t digest[64];
	check(crypto_hash_update(NULL,"a",1)==EINVAL&&crypto_hash_final(NULL,digest,sizeof(digest))==EINVAL,"NULL contexts fail safely");
	for(unsigned i=0;i<ARRAY_SIZE(algorithms);i++)algorithm_tests(algorithms[i],&hash_vectors[i]);
	concurrent_test();
	log_info("Crypto hash self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(crypto_hash,"crypto-hash","portable streaming hash known answers and concurrent updates",hash_selftest,SELFTEST_DEFAULT);
