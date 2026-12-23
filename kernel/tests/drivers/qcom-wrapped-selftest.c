/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/firmware/qcom-scm/wrapped-key.h"
#include"../../drivers/soc/qcom/ice/qcom-ice.h"
#include<kernel/tests/selftest.h>

typedef struct wrapped_fake{
	uint8_t page[4096],key[100];
	qcom_scm_desc desc;
	unsigned allocs,shares,calls,unshares,syncs,frees;
	int alloc_error,share_error,call_error,unshare_error;
	bool bad,retained;
	struct ice_race*race;
}wrapped_fake;

typedef struct ice_race{
	qcom_ice*ice;
	const blk_crypto_key*key;
	completion entered,release,started,enabled;
	int program_result,enable_result;
}ice_race;

static bool zero(const void*data,size_t size){
	const uint8_t*p=data;
	for(size_t i=0;i<size;i++)if(p[i])return false;
	return true;
}

static int alloc(void*data,qcom_scm_wrapped_buffer*b){
	wrapped_fake*f=data;f->allocs++;
	*b=(qcom_scm_wrapped_buffer){.data=f->page,.size=4096,.address=0x123000};
	return f->alloc_error;
}

static int share(void*data,qcom_scm_wrapped_buffer*b){
	wrapped_fake*f=data;f->shares++;
	if(b->size!=4096||memcmp(b->data,f->key,100)||!zero((uint8_t*)b->data+100,3996))f->bad=true;
	return f->share_error;
}

static int call(void*data,const qcom_scm_desc*d){
	wrapped_fake*f=data;f->calls++;f->desc=*d;
	if(d->cmd==5&&(!f->shares||f->unshares||f->syncs!=1||memcmp(f->page,f->key,100)))f->bad=true;
	return f->call_error;
}

static int unshare(void*data,qcom_scm_wrapped_buffer*b){
	wrapped_fake*f=data;f->unshares++;
	if(!b->shared||!f->calls||memcmp(f->page,f->key,100))f->bad=true;
	return f->unshare_error;
}

static void sync(void*data,qcom_scm_wrapped_buffer*b){
	wrapped_fake*f=data;(void)b;f->syncs++;
}

static void release(void*data,qcom_scm_wrapped_buffer*b){
	wrapped_fake*f=data;f->frees++;
	if(!zero(b->data,b->size))f->bad=true;
}

static const qcom_scm_wrapped_ops ops={.alloc=alloc,.share=share,.call=call,.unshare=unshare,.sync=sync,.free=release};

static int set(void*data,uint32_t index,const uint8_t*key,size_t size,bool*retained){
	wrapped_fake*f=data;
	if(f->race){
		complete(&f->race->entered);
		selftest_wait_completion(&f->race->release);
	}
	f->calls++,f->desc.args[0]=index;
	if(size!=100||memcmp(key,f->key,100))f->bad=true;
	*retained=f->retained;
	return f->call_error;
}

static int clear(void*data,uint32_t index){
	wrapped_fake*f=data;f->unshares++,f->desc.args[1]=index;
	return f->unshare_error;
}

static const qcom_ice_wrapped_ops ice_ops={.set=set,.clear=clear};

static int ice_race_program(void*data){
	ice_race*race=data;
	race->program_result=qcom_ice_program_key(race->ice,0,race->key);
	return 0;
}

static int ice_race_enable(void*data){
	ice_race*race=data;
	complete(&race->started);
	race->enable_result=qcom_ice_enable(race->ice);
	complete(&race->enabled);
	return 0;
}

/* Hold a program just before the key is set and let an enable fail BIST meanwhile. */
static bool ice_race_run(wrapped_fake*f,ice_race*race){
	uint8_t*registers=race->ice->base;
	task*program=task_create_kernel_ex("ice-race-program",ice_race_program,race,TASK_PRIORITY_DEFAULT,false);
	task*enable=task_create_kernel_ex("ice-race-enable",ice_race_enable,race,TASK_PRIORITY_DEFAULT,false);
	bool excluded=false;
	int code;
	completion_init(&race->entered,"ice-race-entered");
	completion_init(&race->release,"ice-race-release");
	completion_init(&race->started,"ice-race-started");
	completion_init(&race->enabled,"ice-race-enabled");
	f->race=race;
	if(!program||!enable||task_start(program)){
		if(program)task_free(program);
		if(enable)task_free(enable);
		f->race=NULL;
		return false;
	}
	selftest_wait_completion(&race->entered);
	mmio_write32(registers+QCOM_ICE_REG_HWKM_TZ_KM_STATUS,0x286);
	if(task_start(enable))task_free(enable),enable=NULL;
	else{
		selftest_wait_completion(&race->started);
		excluded=wait_for_completion_timeout(&race->enabled,100)==ETIMEDOUT&&race->ice->hwkm_initialized;
	}
	complete(&race->release);
	selftest_task_join(program,&code);
	if(enable)selftest_task_join(enable,&code);
	f->race=NULL;
	return excluded;
}

static int derive(blk_crypto_profile *profile, const uint8_t *key, size_t size,
		  uint8_t secret[BLK_CRYPTO_SW_SECRET_SIZE])
{
	const int *error = profile->private;

	if (size < BLK_CRYPTO_SW_SECRET_SIZE)
		return EINVAL;
	memcpy(secret, key, BLK_CRYPTO_SW_SECRET_SIZE);
	return *error;
}

static int wrapped_selftest(void){
	wrapped_fake*f=zalloc(sizeof(*f));
	qcom_ice*ice=zalloc(sizeof(*ice));
	uint8_t*registers=zalloc(QCOM_ICE_HWKM_MIN_LENGTH);
	blk_crypto_key key;
	bool retained;
	uint32_t translated;
	unsigned passed=0,failed=0;
	if(!f||!ice||!registers){free(f);free(ice);free(registers);return ENOMEM;}
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	for(unsigned failure=0;failure<6;failure++){
		memzero(f,sizeof(*f));memset(f->key,0xa6,sizeof(f->key));
		if(failure==1)f->alloc_error=ENOMEM;
		if(failure==2)f->share_error=EACCES;
		if(failure==3)f->call_error=EIO;
		if(failure==4)f->unshare_error=EBUSY;
		if(failure==5)f->call_error=EBUSY;
		int r=qcom_scm_wrapped_program(&ops,f,10,f->key,100,&retained);
		check((!failure?!r:!!r)&&!f->bad,"injected wrapped transport failures preserve ordering");
		check(retained==(failure==4)&&f->calls==(failure==1||failure==2?0U:1U),"one program attempt and explicit retention");
		check(f->frees==(failure==1||failure==4?0U:1U),"no free while bridge ownership is uncertain");
		if(f->calls){
			check(f->desc.owner==2&&f->desc.svc==0x10&&f->desc.cmd==5&&f->desc.arginfo==0x86&&f->desc.no_retry,
				"ES5 six arguments second RW and no busy retry");
			check(f->desc.args[0]==10&&f->desc.args[1]==0x123000&&f->desc.args[2]==100&&
				zero(f->desc.args+3,sizeof(f->desc.args)-3*sizeof(f->desc.args[0])),"full 100-byte blob and zero cipher/DUS/CE");
		}
		if(failure==4)check(!memcmp(f->page,f->key,100),"retain shared key bytes without racing a wipe");
		else check(zero(f->page,sizeof(f->page)),"wipe all DMA padding before free");
		check(!qcom_scm_wrapped_clear(&ops,f,10)==!f->call_error&&f->desc.owner==2&&f->desc.svc==0x10&&
			f->desc.cmd==6&&f->desc.arginfo==2&&f->desc.args[0]==10&&!f->desc.args[1]&&f->desc.no_retry,"ES6 scoped clear ABI");
	}
	unsigned calls=f->calls;
	check(qcom_scm_wrapped_program(&ops,f,0,f->key,99,&retained)==EINVAL&&f->calls==calls,"reject malformed wrapped key before calls");
	memzero(f,sizeof(*f));memset(f->key,0xa6,sizeof(f->key));
	check(!blk_crypto_init_key(&key,f->key,100,BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096),"initialize hardware wrapped key");
	*ice=(qcom_ice){.base=registers,.length=QCOM_ICE_HWKM_MIN_LENGTH,.ready=true,.hardware_supported=true,
		.key_programming_available=true,.use_hwkm=true,.hwkm_version=2,.wrapped_ops=&ice_ops,.wrapped_data=f};
	spinlock_init(&ice->lock);
	mutex_init(&ice->state_lock,"ice-wrapped-test");
	mmio_write32(registers+QCOM_ICE_REG_HWKM_VERSION,0x02000000);
	mmio_write32(registers+QCOM_ICE_REG_HWKM_TZ_KM_STATUS,0x287);
	check(!qcom_ice_enable(ice)&&ice->hwkm_initialized,"HWKM initializes only after exact BIST status");
	check(!qcom_ice_translate_slot(ice,0,&translated)&&translated==10,"HWKM 2.0 slot zero translates to ten");
	key.crypto_cfg.key_type = BLK_CRYPTO_KEY_TYPE_RAW;
	key.size = BLK_CRYPTO_MAX_RAW_KEY_SIZE;
	check(qcom_ice_program_key(ice, 0, &key) == ENOTSUP && !f->calls,
		"HWKM profile rejects raw key before slot programming");
	key.crypto_cfg.key_type = BLK_CRYPTO_KEY_TYPE_HW_WRAPPED;
	key.size = QCOM_ICE_HWKM_WRAPPED_KEY_SIZE_V2;
	check(!qcom_ice_program_key(ice,0,&key)&&f->calls==1&&f->desc.args[0]==10&&
		mmio_read32(registers+QCOM_ICE_REG_CRYPTOCFG(0))==0x80000308U,"ES5 plus AES-XTS4096 CFGE");
	check(!qcom_ice_evict_key(ice,0)&&f->unshares==1&&f->desc.args[1]==10&&
		!mmio_read32(registers+QCOM_ICE_REG_CRYPTOCFG(0)),"disable CFGE before matching ES6 clear");
	ice->hwkm_ip_version=0x02010000;
	check(!qcom_ice_translate_slot(ice,1,&translated)&&translated==2,"HWKM 2.1 has no reserved slot offset");
	ice->hwkm_ip_version=0x03000000;
	check(qcom_ice_translate_slot(ice,0,&translated)==EAGAIN,"unknown HWKM version cannot select a slot");
	ice->hwkm_ip_version=0x02000000;
	check(qcom_ice_translate_slot(ice,UINT_MAX,&translated)==EOVERFLOW,"slot translation overflow stops");
	key.size=99;calls=f->calls;
	check(qcom_ice_program_key(ice,0,&key)==EINVAL&&f->calls==calls,"no partial or truncated blob installation");
	key.size=100;f->call_error=EIO;
	check(qcom_ice_program_key(ice,0,&key)==EIO&&!mmio_read32(registers+QCOM_ICE_REG_CRYPTOCFG(0)),"partial program leaves data reads disabled");
	f->call_error=0;f->retained=true;
	check(qcom_ice_program_key(ice,0,&key)==EBUSY&&ice->wrapped_retained&&
		!mmio_read32(registers+QCOM_ICE_REG_CRYPTOCFG(0)),"retain backend uncertainty with CFGE disabled");
	calls=f->calls;
	check(qcom_ice_program_key(ice,0,&key)==EBUSY&&qcom_ice_evict_key(ice,0)==EBUSY&&f->calls==calls,"retention forbids more secure calls");
	ice->wrapped_retained=false;
	mmio_write32(registers+QCOM_ICE_REG_HWKM_TZ_KM_STATUS,0x286);
	check(qcom_ice_enable(ice)==EIO&&!ice->hwkm_initialized,"BIST mismatch fails closed");
	check(qcom_ice_program_key(ice,0,&key)==EAGAIN&&f->calls==calls,"no key is programmed after a BIST mismatch");
	/* The version is only read once BIST passed. */
	mmio_write32(registers+QCOM_ICE_REG_HWKM_TZ_KM_STATUS,0x287);
	mmio_write32(registers+QCOM_ICE_REG_HWKM_VERSION,0x03000000);
	check(qcom_ice_enable(ice)==ENOTSUP&&!ice->hwkm_initialized,"unknown major fails before program");
	check(qcom_ice_program_key(ice,0,&key)==EAGAIN&&f->calls==calls,"no key is programmed on an unknown major");
	{
		ice_race race={.ice=ice,.key=&key,.program_result=EIO};

		f->retained=false;
		mmio_write32(registers+QCOM_ICE_REG_HWKM_VERSION,0x02000000);
		check(!qcom_ice_enable(ice)&&ice->hwkm_initialized,"a passing BIST restores HWKM");
		check(ice_race_run(f,&race),"an enable waits for the program that already checked HWKM");
		check(!race.program_result&&f->calls==calls+1U&&
			mmio_read32(registers+QCOM_ICE_REG_CRYPTOCFG(0))==0x80000308U,"the held program finishes its slot");
		check(race.enable_result==EIO&&!ice->hwkm_initialized,"the waiting enable then fails closed");
		check(qcom_ice_program_key(ice,0,&key)==EAGAIN&&f->calls==calls+1U,"no key is programmed after the raced enable");
	}
	{
		blk_crypto_profile profile;
		uint8_t secret[BLK_CRYPTO_SW_SECRET_SIZE];
		int error = EIO;
		int r;

		check(!blk_crypto_profile_init(&profile, 0), "initialize derivation profile");
		profile.key_types_supported = BLK_CRYPTO_KEY_TYPE_HW_WRAPPED;
		profile.ll_ops.derive_sw_secret = derive;
		profile.private = &error;
		r = blk_crypto_derive_sw_secret(&profile, f->key, sizeof(f->key), secret);
		check(r == EIO && zero(secret, sizeof(secret)), "wipe failed derivation output");
		error = 0;
		r = blk_crypto_derive_sw_secret(&profile, f->key, sizeof(f->key), secret);
		check(!r && !memcmp(secret, f->key, sizeof(secret)), "return successful result");
		explicit_bzero(secret, sizeof(secret));
		check(!blk_crypto_profile_destroy(&profile), "destroy the derivation profile");
	}
	free(registers);explicit_bzero(f,sizeof(*f));free(f);free(ice);
	log_info("=== Qualcomm wrapped key self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_wrapped,"qcom-wrapped","Qualcomm wrapped key volatile ABI",wrapped_selftest,SELFTEST_DEFAULT);
