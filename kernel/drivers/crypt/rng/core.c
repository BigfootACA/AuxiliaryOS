/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Hardware random-number generator registry and kernel CSPRNG. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/crypt/hwrng.h>
#include<platform.h>

#define CRNG_BLOCK_SIZE   64U
#define CRNG_KEY_WORDS    8U
#define CRNG_NONCE_WORDS  3U
#define CRNG_SEED_SIZE    ((CRNG_KEY_WORDS+CRNG_NONCE_WORDS)*sizeof(uint32_t))
#define CRNG_RESEED_BYTES (1024U*1024U)

typedef struct kernel_crng{
	mutex lock;
	uint32_t key[CRNG_KEY_WORDS];
	uint32_t nonce[CRNG_NONCE_WORDS];
	uint32_t counter;
	size_t generated;
	bool seeded;
}kernel_crng;

static spinlock hwrng_lock=spinlock_initiator;
static hwrng_device*hwrng_devices;
static wait_queue hwrng_available=wait_queue_initiator("hwrng-available");
static kernel_crng crng={.lock=mutex_initiator("crng")};

static void hwrng_changed(void){
	FOREACH_INITDATA(INITDATA_HWRNG_OBSERVER,item){
		hwrng_observer observer=item.data->value;
		if(observer)observer();
	}
}

static hwrng_device*hwrng_best_locked(void){
	hwrng_device*best=NULL;
	for(hwrng_device*it=hwrng_devices;it;it=it->next)
		if(it->registered&&(!best||it->quality>best->quality))best=it;
	return best;
}

int hwrng_register(hwrng_device*rng){
	hwrng_device*it;
	if(unlikely(!rng||!rng->name||!rng->name[0]||!rng->dev||!rng->ops||!rng->ops->read))RET(EINVAL);
	spinlock_lock(&hwrng_lock);
	for(it=hwrng_devices;it;it=it->next)if(it==rng||strcmp(it->name,rng->name)==0)break;
	if(it){
		spinlock_unlock(&hwrng_lock);
		RET(EEXIST);
	}
	mutex_init(&rng->lock,"hwrng");
	rng->idle=(wait_queue)wait_queue_initiator("hwrng-idle");
	rng->readers=0;
	rng->next=hwrng_devices,hwrng_devices=rng,rng->registered=true;
	spinlock_unlock(&hwrng_lock);
	wait_queue_wake_all(&hwrng_available);
	hwrng_changed();
	return 0;
}

int hwrng_unregister(hwrng_device*rng){
	hwrng_device**at;
	if(unlikely(!rng))RET(EINVAL);
	spinlock_lock(&hwrng_lock);
	for(at=&hwrng_devices;*at&&*at!=rng;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&hwrng_lock);
		RET(ENOENT);
	}
	*at=rng->next,rng->next=NULL,rng->registered=false;
	while(rng->readers){
		if(!sched_is_enabled()){
			spinlock_unlock(&hwrng_lock);
			cpu_relax();
			spinlock_lock(&hwrng_lock);
			continue;
		}
		(void)wait_queue_wait_guarded(&rng->idle,&hwrng_lock);
	}
	spinlock_unlock(&hwrng_lock);
	hwrng_changed();
	return 0;
}

hwrng_device*hwrng_get(const char*name){
	hwrng_device*rng;
	spinlock_lock(&hwrng_lock);
	for(rng=hwrng_devices;rng;rng=rng->next)
		if(rng->registered&&(!name||!strcmp(rng->name,name)))break;
	spinlock_unlock(&hwrng_lock);
	return rng;
}

int hwrng_read(hwrng_device*rng,void*buffer,size_t length){
	uint8_t*out=buffer;
	size_t actual;
	int r;
	if(unlikely(!rng||!rng->registered||(!buffer&&length)))RET(EINVAL);
	if(!length)return 0;
	if((r=mutex_lock(&rng->lock))!=0)return r;
	while(length){
		actual=0;
		r=rng->ops->read(rng,out,length,&actual);
		if(r||!actual||actual>length){
			if(!r)r=EIO;
			break;
		}
		out+=actual,length-=actual;
	}
	mutex_unlock(&rng->lock);
	return r;
}

static int hwrng_read_selected(hwrng_device*rng,void*buffer,size_t length,bool nonblock){
	if(!nonblock)return hwrng_read(rng,buffer,length);
	if(!rng->ops->read_nonblock||mutex_trylock(&rng->lock))return EAGAIN;
	size_t actual=0;
	int r=rng->ops->read_nonblock(rng,buffer,length,&actual);
	if(!r&&actual>length)r=EIO;
	else if(!r&&actual!=length)r=EAGAIN;
	mutex_unlock(&rng->lock);
	return r;
}

static int hwrng_reader_put(hwrng_device*rng,int error){
	spinlock_lock(&hwrng_lock);
	if(error==EINVAL&&!rng->registered)error=ENODEV;
	assert(rng->readers>0);
	rng->readers--;
	/* The last reader must finish touching the embedded wait queue before
	 * unregister can observe zero readers and release the device storage. */
	if(!rng->readers)wait_queue_wake_all(&rng->idle);
	spinlock_unlock(&hwrng_lock);
	return error;
}

int hwrng_read_raw(void*buffer,size_t length,bool nonblock){
	if(!buffer&&length)RET(EINVAL);
	if(!length)return 0;
	spinlock_lock(&hwrng_lock);
	hwrng_device*rng=hwrng_best_locked();
	if(!rng){
		spinlock_unlock(&hwrng_lock);
		RET(EAGAIN);
	}
	rng->readers++;
	spinlock_unlock(&hwrng_lock);
	int r=hwrng_read_selected(rng,buffer,length,nonblock);
	return hwrng_reader_put(rng,r);
}

static uint32_t crng_load32(const uint8_t*value){
	return (uint32_t)value[0]|((uint32_t)value[1]<<8)|
		((uint32_t)value[2]<<16)|((uint32_t)value[3]<<24);
}

static void crng_store32(uint8_t*value,uint32_t word){
	value[0]=(uint8_t)word;
	value[1]=(uint8_t)(word>>8);
	value[2]=(uint8_t)(word>>16);
	value[3]=(uint8_t)(word>>24);
}

static uint32_t crng_rotate(uint32_t value,unsigned shift){
	return (value<<shift)|(value>>(32U-shift));
}

static void crng_quarter(
	uint32_t*a,uint32_t*b,uint32_t*c,uint32_t*d
){
	*a+=*b,*d=crng_rotate(*d^*a,16);
	*c+=*d,*b=crng_rotate(*b^*c,12);
	*a+=*b,*d=crng_rotate(*d^*a,8);
	*c+=*d,*b=crng_rotate(*b^*c,7);
}

static void crng_block_locked(kernel_crng*generator,uint8_t output[CRNG_BLOCK_SIZE]){
	uint32_t state[16],working[16];
	state[0]=UINT32_C(0x61707865);
	state[1]=UINT32_C(0x3320646e);
	state[2]=UINT32_C(0x79622d32);
	state[3]=UINT32_C(0x6b206574);
	memcpy(&state[4],generator->key,sizeof(generator->key));
	state[12]=generator->counter;
	memcpy(&state[13],generator->nonce,sizeof(generator->nonce));
	memcpy(working,state,sizeof(working));
	for(unsigned round=0;round<10;round++){
		crng_quarter(&working[0],&working[4],&working[8],&working[12]);
		crng_quarter(&working[1],&working[5],&working[9],&working[13]);
		crng_quarter(&working[2],&working[6],&working[10],&working[14]);
		crng_quarter(&working[3],&working[7],&working[11],&working[15]);
		crng_quarter(&working[0],&working[5],&working[10],&working[15]);
		crng_quarter(&working[1],&working[6],&working[11],&working[12]);
		crng_quarter(&working[2],&working[7],&working[8],&working[13]);
		crng_quarter(&working[3],&working[4],&working[9],&working[14]);
	}
	for(unsigned word=0;word<ARRAY_SIZE(state);word++)
		crng_store32(output+word*sizeof(uint32_t),working[word]+state[word]);
	if(++generator->counter==0){
		if(++generator->nonce[0]==0&&++generator->nonce[1]==0)
			generator->nonce[2]++;
	}
	memzero(working,sizeof(working));
	memzero(state,sizeof(state));
}

static void crng_generate_locked(kernel_crng*generator,void*buffer,size_t length){
	uint8_t block[CRNG_BLOCK_SIZE];
	uint8_t*out=buffer;
	while(length){
		size_t take=MIN(length,sizeof(block));
		crng_block_locked(generator,block);
		memcpy(out,block,take);
		out+=take,length-=take;
	}
	memzero(block,sizeof(block));
}

static void crng_install_seed_locked(kernel_crng*generator,const uint8_t seed[CRNG_SEED_SIZE]){
	for(unsigned word=0;word<CRNG_KEY_WORDS;word++)
		generator->key[word]=crng_load32(seed+word*sizeof(uint32_t));
	for(unsigned word=0;word<CRNG_NONCE_WORDS;word++)
		generator->nonce[word]=crng_load32(
			seed+(CRNG_KEY_WORDS+word)*sizeof(uint32_t)
		);
	generator->counter=1;
	generator->generated=0;
	generator->seeded=true;
}

static void crng_rekey_locked(kernel_crng*generator){
	uint8_t seed[CRNG_SEED_SIZE];
	size_t generated=generator->generated;
	crng_generate_locked(generator,seed,sizeof(seed));
	crng_install_seed_locked(generator,seed);
	generator->generated=generated;
	memzero(seed,sizeof(seed));
}

static int hwrng_read_best(void*buffer,size_t length,bool nonblock){
	hwrng_device*rng;
	int r;
	spinlock_lock(&hwrng_lock);
	while(!(rng=hwrng_best_locked())){
		if(nonblock||!sched_is_enabled()){
			spinlock_unlock(&hwrng_lock);
			RET(EAGAIN);
		}
		r=wait_queue_wait_guarded(&hwrng_available,&hwrng_lock);
		if(r){
			spinlock_unlock(&hwrng_lock);
			return r;
		}
	}
	rng->readers++;
	spinlock_unlock(&hwrng_lock);
	r=hwrng_read_selected(rng,buffer,length,nonblock);
	return hwrng_reader_put(rng,r);
}

bool hwrng_random_ready(void){
	bool ready;
	spinlock_lock(&hwrng_lock);
	ready=hwrng_best_locked()!=NULL;
	spinlock_unlock(&hwrng_lock);
	return ready;
}

int hwrng_read_random(void*buffer,size_t length,bool nonblock){
	uint8_t seed[CRNG_SEED_SIZE];
	int r;
	if(unlikely(!buffer&&length))RET(EINVAL);
	if(!length)return 0;
	if((r=mutex_lock(&crng.lock))!=0)return r;
	if(!crng.seeded){
		if((r=hwrng_read_best(seed,sizeof(seed),nonblock))!=0)goto done;
		crng_install_seed_locked(&crng,seed);
	}else if(crng.generated>=CRNG_RESEED_BYTES&&
		hwrng_read_best(seed,sizeof(seed),true)==0){
		crng_install_seed_locked(&crng,seed);
	}
	crng_generate_locked(&crng,buffer,length);
	crng.generated=length>SIZE_MAX-crng.generated?SIZE_MAX:
		crng.generated+length;
	crng_rekey_locked(&crng);
	r=0;
	done:
	memzero(seed,sizeof(seed));
	mutex_unlock(&crng.lock);
	return r;
}
