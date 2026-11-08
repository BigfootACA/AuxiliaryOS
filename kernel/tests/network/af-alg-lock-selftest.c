/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "af-alg-lock-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<linux/if_alg.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/crypt/hash.h>
#include<kernel/net/socket.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

#define ALG_RACE_INPUT (1U<<20)
#define ALG_RACE_KEY_SIZE 32U
#define ALG_RACE_ROUNDS 8U

typedef struct alg_key_race{
	socket*sock;
	uint8_t key[ALG_RACE_KEY_SIZE];
	bool started,stop;
	int error;
}alg_key_race;

static unsigned checks,failures;

static void check(bool ok,const char*message){
	checks++;
	if(ok)return;
	failures++;
	log_error("failed: %s",message);
}

static int alg_set_key(socket*sock,const uint8_t*key,size_t length){
	socket_buffer option={
		.address=(uintn_t)key,
		.length=length,
	};
	return socket_setsockopt(sock,SOL_ALG,ALG_SET_KEY,&option);
}

static int alg_hash_socket(file**out,const char*name){
	struct sockaddr_alg address={
		.salg_family=AF_ALG,
	};
	socket_address socket_address={.length=sizeof(address)};
	socket*sock;
	file*fo=NULL;
	int ret;
	strcpy((char*)address.salg_type,"hash");
	strncpy((char*)address.salg_name,name,sizeof(address.salg_name)-1);
	memcpy(socket_address.data,&address,sizeof(address));
	if((ret=socket_create_file(AF_ALG,SOCK_SEQPACKET,0,&fo)))return ret;
	sock=socket_from_file(fo);
	if((ret=socket_bind(sock,&socket_address))){
		file_unref(fo);
		return ret;
	}
	*out=fo;
	return 0;
}

static int alg_key_race_task(void*arg){
	alg_key_race*race=arg;
	while(!__atomic_load_n(&race->started,__ATOMIC_ACQUIRE))task_yield();
	while(!__atomic_load_n(&race->stop,__ATOMIC_ACQUIRE)){
		int ret=alg_set_key(race->sock,race->key,sizeof(race->key));
		if(ret){
			__atomic_store_n(&race->error,ret,__ATOMIC_RELEASE);
			break;
		}
		task_yield();
	}
	return 0;
}

static int alg_lock_round(const uint8_t*input,const uint8_t key1[ALG_RACE_KEY_SIZE],
	const uint8_t key2[ALG_RACE_KEY_SIZE],const uint8_t digest1[32],const uint8_t digest2[32]){
	file*parent_file=NULL,*child_file=NULL;
	socket*parent=NULL,*child=NULL;
	alg_key_race race={0};
	task*worker=NULL;
	uint8_t output[32];
	socket_iovec send_iov={.base=(uintn_t)input,.length=ALG_RACE_INPUT};
	socket_iovec recv_iov={.base=(uintn_t)output,.length=sizeof(output)};
	socket_message send_message={.iov=&send_iov,.iov_count=1,.length=ALG_RACE_INPUT};
	socket_message recv_message={.iov=&recv_iov,.iov_count=1,.length=sizeof(output)};
	size_t sent=0,received=0;
	int ret,code=0;
	if((ret=alg_hash_socket(&parent_file,"hmac(sha256)")))goto done;
	parent=socket_from_file(parent_file);
	if((ret=alg_set_key(parent,key1,sizeof(race.key))))goto done;
	if((ret=socket_accept(parent,0,NULL,&child_file)))goto done;
	child=socket_from_file(child_file);
	race.sock=child;memcpy(race.key,key2,sizeof(race.key));
	if(!(worker=task_create_kernel_ex("af-alg-key-race",alg_key_race_task,
		&race,TASK_PRIORITY_DEFAULT,false))){ret=ENOMEM;goto done;}
	if((ret=task_start(worker)))goto done;
	__atomic_store_n(&race.started,true,__ATOMIC_RELEASE);
	ret=socket_sendmsg(child,&send_message,&sent);
	__atomic_store_n(&race.stop,true,__ATOMIC_RELEASE);
	while(task_join(worker,&code)==EINTR);
	worker=NULL;
	check(!ret&&sent==ALG_RACE_INPUT,"send accepts a maximum-size HMAC request");
	check(!code&&!__atomic_load_n(&race.error,__ATOMIC_ACQUIRE),
		"concurrent key replacement completes without an error");
	check(!socket_recvmsg(child,&recv_message,&received)&&received==sizeof(output),
		"receive the HMAC digest after key replacement");
	check(!memcmp(output,digest1,sizeof(output))||!memcmp(output,digest2,sizeof(output)),
		"HMAC output matches one complete key, not a partial replacement");
	done:
	if(worker){
		__atomic_store_n(&race.stop,true,__ATOMIC_RELEASE);
		while(task_join(worker,NULL)==EINTR);
	}
	if(child_file)file_unref(child_file);
	if(parent_file)file_unref(parent_file);
	return ret;
}

static int alg_lock_selftest(void){
	uint8_t *input=NULL,key1[ALG_RACE_KEY_SIZE],key2[ALG_RACE_KEY_SIZE];
	uint8_t digest1[32],digest2[32];
	int ret=0;
	if(!(input=malloc(ALG_RACE_INPUT)))return ENOMEM;
	for(size_t i=0;i<ALG_RACE_INPUT;i++)input[i]=(uint8_t)(i*131U+17U);
	memset(key1,0x11,sizeof(key1));
	memset(key2,0x22,sizeof(key2));
	if((ret=crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA256,key1,sizeof(key1),
		input,ALG_RACE_INPUT,digest1,sizeof(digest1))))goto done;
	if((ret=crypto_hmac(CRYPTO_ALGORITHM_HMAC_SHA256,key2,sizeof(key2),
		input,ALG_RACE_INPUT,digest2,sizeof(digest2))))goto done;
	for(unsigned round=0;round<ALG_RACE_ROUNDS;round++){
		if((ret=alg_lock_round(input,key1,key2,digest1,digest2)))break;
	}
	done:
	crypto_memzero(key1,sizeof(key1));
	crypto_memzero(key2,sizeof(key2));
	crypto_memzero(digest1,sizeof(digest1));
	crypto_memzero(digest2,sizeof(digest2));
	free(input);
	log_info("af-alg lock self test done: %u passed, %u failed",checks,failures);
	return ret?:failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(af_alg_lock,"af-alg-lock",
	"AF_ALG key replacement serialization",alg_lock_selftest,
	SELFTEST_ALLOW_ENOTSUP);
