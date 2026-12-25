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
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/workqueue.h>
#include<kernel/firmware/smbios-platform.h>
#include<kernel/time/timer.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<platform.h>

#define CRNG_BLOCK_SIZE   64U
#define CRNG_KEY_WORDS    8U
#define CRNG_NONCE_WORDS  3U
#define CRNG_SEED_SIZE    ((CRNG_KEY_WORDS+CRNG_NONCE_WORDS)*sizeof(uint32_t))
#define CRNG_RESEED_BYTES (1024U*1024U)

/* Domain tags keep differently sourced input from cancelling in the mix. */
#define CRNG_DOMAIN_TIMER    1U
#define CRNG_DOMAIN_RNG_SEED 2U
#define CRNG_DOMAIN_KASLR    3U
#define CRNG_DOMAIN_DEVICE   4U
#define CRNG_DOMAIN_HWRNG    5U
#define CRNG_DOMAIN_PLATFORM 6U

typedef struct kernel_crng{
	mutex lock;
	uint32_t key[CRNG_KEY_WORDS];
	uint32_t nonce[CRNG_NONCE_WORDS];
	uint32_t counter;
	size_t generated;
	bool seeded;
	bool hardware;
}kernel_crng;

static spinlock hwrng_lock=spinlock_initiator;
static hwrng_device*hwrng_devices;
static wait_queue hwrng_available=wait_queue_initiator("hwrng-available");
static kernel_crng crng={.lock=mutex_initiator("crng")};

static void crng_mix_available(void);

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
	crng_mix_available();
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

bool hwrng_raw_quality_ready(unsigned int minimum_quality)
{
	bool ready;
	hwrng_device *rng;

	spinlock_lock(&hwrng_lock);
	rng = hwrng_best_locked();
	ready = rng && rng->quality >= minimum_quality;
	spinlock_unlock(&hwrng_lock);
	return ready;
}

int hwrng_read_raw_quality(void *buffer, size_t length, bool nonblock,
	unsigned int minimum_quality)
{
	hwrng_device *rng;
	int result;

	if (!buffer && length)
		RET(EINVAL);
	if (!length)
		return 0;
	spinlock_lock(&hwrng_lock);
	rng = hwrng_best_locked();
	if (!rng || rng->quality < minimum_quality) {
		spinlock_unlock(&hwrng_lock);
		RET(EAGAIN);
	}
	rng->readers++;
	spinlock_unlock(&hwrng_lock);
	result = hwrng_read_selected(rng, buffer, length, nonblock);
	return hwrng_reader_put(rng, result);
}

int hwrng_read_raw(void *buffer, size_t length, bool nonblock)
{
	return hwrng_read_raw_quality(buffer, length, nonblock, 0);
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

static void crng_stir_locked(kernel_crng*generator){
	uint8_t block[CRNG_BLOCK_SIZE];
	crng_block_locked(generator,block);
	for(unsigned word=0;word<CRNG_KEY_WORDS;word++)
		generator->key[word]=crng_load32(block+word*sizeof(uint32_t));
	for(unsigned word=0;word<CRNG_NONCE_WORDS;word++)
		generator->nonce[word]=crng_load32(
			block+(CRNG_KEY_WORDS+word)*sizeof(uint32_t)
		);
	generator->counter=1;
	memzero(block,sizeof(block));
}

static void crng_absorb_locked(
	kernel_crng*generator,uint32_t domain,const void*data,size_t length
){
	const uint8_t*bytes=data;
	uint8_t block[CRNG_SEED_SIZE]={0};
	crng_store32(block,domain);
	crng_store32(block+4,(uint32_t)length);
	crng_store32(block+8,(uint32_t)((uint64_t)length>>32));
	do{
		size_t take=MIN(length,sizeof(block)-12U);
		if(take)memcpy(block+12,bytes,take);
		for(unsigned int word=0;word<CRNG_KEY_WORDS;word++)
			generator->key[word]^=crng_load32(block+word*sizeof(uint32_t));
		for(unsigned int word=0;word<CRNG_NONCE_WORDS;word++)
			generator->nonce[word]^=crng_load32(
				block+(CRNG_KEY_WORDS+word)*sizeof(uint32_t)
			);
		crng_stir_locked(generator);
		memzero(block+12,sizeof(block)-12U);
		if(take)bytes+=take;
		length-=take;
	}while(length);
	memzero(block,sizeof(block));
}

#ifdef CONFIG_FULL_SELFTEST
void crng_selftest_generate(uint32_t domain,const void*data,size_t length,uint8_t output[64]){
	kernel_crng generator={0};
	crng_absorb_locked(&generator,domain,data,length);
	crng_generate_locked(&generator,output,CRNG_BLOCK_SIZE);
	memzero(&generator,sizeof(generator));
}
#endif

static void crng_absorb_property(
	kernel_crng*generator,uint32_t domain,fdt tree,int node,const char*name
){
	int length=0;
	const void*value;
	if(node<0||!(value=fdt_getprop(tree,node,name,&length))||length<=0)return;
	crng_absorb_locked(generator,domain,value,(size_t)length);
}

/*
 * Seed without any hardware dependency. A platform may have no entropy
 * device at all, and boot code may need random data before one appears, so
 * bootloader seeds, counter jitter and device identity are always enough.
 */
static void crng_seed_software_locked(kernel_crng*generator){
	uint64_t ticks[8];
	if(fdt_virt_address&&!fdt_check_header(fdt_virt_address)){
		int chosen=of_path_offset(fdt_virt_address,"/chosen");
		int root=of_path_offset(fdt_virt_address,"/");
		crng_absorb_property(generator,CRNG_DOMAIN_RNG_SEED,
			fdt_virt_address,chosen,"rng-seed");
		crng_absorb_property(generator,CRNG_DOMAIN_KASLR,
			fdt_virt_address,chosen,"kaslr-seed");
		crng_absorb_property(generator,CRNG_DOMAIN_DEVICE,
			fdt_virt_address,root,"serial-number");
		crng_absorb_property(generator,CRNG_DOMAIN_DEVICE,
			fdt_virt_address,root,"qcom,board-id");
		crng_absorb_property(generator,CRNG_DOMAIN_DEVICE,
			fdt_virt_address,root,"qcom,msm-id");
	}
	for(unsigned sample=0;sample<ARRAY_SIZE(ticks);sample++)
		ticks[sample]=timer_read_tick();
	crng_absorb_locked(generator,CRNG_DOMAIN_TIMER,ticks,sizeof(ticks));
	memzero(ticks,sizeof(ticks));
	generator->seeded=true;
	generator->generated=0;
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

static void crng_read_hardware(work_struct*work){
	uint8_t bytes[32];
	(void)work;
	if(!hwrng_read_raw(bytes,sizeof(bytes),false)&&!mutex_lock(&crng.lock)){
		if(!crng.seeded)crng_seed_software_locked(&crng);
		crng_absorb_locked(&crng,CRNG_DOMAIN_HWRNG,bytes,sizeof(bytes));
		__atomic_store_n(&crng.hardware,true,__ATOMIC_RELEASE);
		mutex_unlock(&crng.lock);
	}
	memzero(bytes,sizeof(bytes));
}

static DECLARE_WORK(crng_hardware_work,crng_read_hardware);

/*
 * Hardware entropy is a bonus, not a prerequisite. A device that has it ready
 * is read at once; one that has to be waited for, as many only can be, is left
 * to a work item, so a slow or suspended device can never stall callers.
 */
static void crng_mix_hardware_locked(kernel_crng*generator){
	uint8_t bytes[32];
	/* One attempt starts the next reseed interval, whether it succeeded. */
	generator->generated=0;
	if(hwrng_read_best(bytes,sizeof(bytes),true)){
		if(hwrng_raw_quality_ready(0))schedule_work(&crng_hardware_work);
	}else{
		crng_absorb_locked(generator,CRNG_DOMAIN_HWRNG,bytes,sizeof(bytes));
		__atomic_store_n(&generator->hardware,true,__ATOMIC_RELEASE);
	}
	memzero(bytes,sizeof(bytes));
}

static void crng_mix_available(void){
	if(mutex_lock(&crng.lock))return;
	if(!crng.seeded)crng_seed_software_locked(&crng);
	crng_mix_hardware_locked(&crng);
	mutex_unlock(&crng.lock);
}

/*
 * Runs after device probing so platform serial numbers and UUIDs from the
 * firmware tables are known, and any entropy device has been registered.
 */
static void crng_seed_platform(void){
	smbios_platform_info info;
	memzero(&info,sizeof(info));
	FOREACH_INITDATA(INITDATA_SMBIOS_SOURCE,item){
		const smbios_platform_source*source=item.data->value;
		if(source&&source->describe)source->describe(&info);
	}
	if(mutex_lock(&crng.lock))return;
	if(!crng.seeded)crng_seed_software_locked(&crng);
	if(info.serial[0]||info.has_uuid)
		crng_absorb_locked(&crng,CRNG_DOMAIN_PLATFORM,&info,sizeof(info));
	crng_mix_hardware_locked(&crng);
	mutex_unlock(&crng.lock);
}

REGISTER_PROBE_INIT(crng_seed_platform);

bool hwrng_random_ready(void){
	return __atomic_load_n(&crng.hardware,__ATOMIC_ACQUIRE);
}

int hwrng_read_random(void*buffer,size_t length,bool nonblock){
	int r;
	/*
	 * This is the kernel CSPRNG, not a raw hardware stream. It is always
	 * seeded from whatever the platform provided, so it never waits for
	 * a hwrng and never reports EAGAIN. The nonblock flag is kept for the
	 * existing callers' API and no longer changes the result.
	 */
	(void)nonblock;
	if(unlikely(!buffer&&length))RET(EINVAL);
	if(!length)return 0;
	if((r=mutex_lock(&crng.lock))!=0)return r;
	if(!crng.seeded)crng_seed_software_locked(&crng);
	if(crng.generated>=CRNG_RESEED_BYTES)crng_mix_hardware_locked(&crng);
	crng_generate_locked(&crng,buffer,length);
	crng.generated=length>SIZE_MAX-crng.generated?SIZE_MAX:
		crng.generated+length;
	crng_rekey_locked(&crng);
	mutex_unlock(&crng.lock);
	return 0;
}
