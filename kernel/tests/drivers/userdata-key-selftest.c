// SPDX-License-Identifier: GPL-2.0-only
#define TAG "userdata-key-test"
#include<errno.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/storage/userdata-key.h>

enum fake_failure{
	FAKE_OK,
	FAKE_UPGRADE,
	FAKE_ROLLBACK,
	FAKE_USAGE,
	FAKE_UNKNOWN_TA,
	FAKE_RPMB_WRITE,
	FAKE_WRONG_FORM,
	FAKE_SHORT,
};

typedef struct fake_keymint{
	enum fake_failure failure;
	userdata_key_form form;
	unsigned acquires,releases;
}fake_keymint;

typedef struct fake_ice{
	unsigned programs,evicts;
	int program_error,evict_error;
	bool bad;
}fake_ice;

static int fake_acquire(void*data,userdata_key_role role,userdata_key_form form,
	userdata_key_material*material){
	fake_keymint*fake=data;
	(void)role;
	fake->acquires++;
	switch(fake->failure){
		case FAKE_UPGRADE:return EKEYREJECTED;
		case FAKE_ROLLBACK:
		case FAKE_USAGE:return EPERM;
		case FAKE_UNKNOWN_TA:return ENOENT;
		case FAKE_RPMB_WRITE:return EROFS;
		default:break;
	}
	material->form=fake->failure==FAKE_WRONG_FORM?
		(form==USERDATA_KEY_RAW?USERDATA_KEY_WRAPPED:USERDATA_KEY_RAW):form;
	material->size=fake->failure==FAKE_SHORT?1U:form==USERDATA_KEY_RAW?
		USERDATA_KEY_RAW_SIZE:USERDATA_KEY_WRAPPED_SIZE;
	for(size_t i=0;i<material->size;i++)material->bytes[i]=(uint8_t)(0x30U+i);
	return 0;
}

static void fake_release(void*data,userdata_key_role role){
	fake_keymint*fake=data;
	(void)role;
	fake->releases++;
}

static const userdata_key_ops fake_ops={
	.acquire=fake_acquire,
	.release=fake_release,
};

static int fake_program(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	fake_ice*fake=profile->private;
	fake->programs++;
	if(fake->program_error)return fake->program_error;
	if(slot||!key||key->size!=USERDATA_KEY_WRAPPED_SIZE||
		key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED||
		key->crypto_cfg.crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||
		key->crypto_cfg.data_unit_size!=USERDATA_KEY_DATA_UNIT_SIZE||
		key->crypto_cfg.dun_bytes!=USERDATA_KEY_DUN_BYTES)fake->bad=true;
	return 0;
}

static int fake_evict(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	fake_ice*fake=profile->private;
	fake->evicts++;
	if(fake->evict_error)return fake->evict_error;
	if(slot||!key||key->size!=USERDATA_KEY_WRAPPED_SIZE)fake->bad=true;
	return 0;
}

static int profile_init(blk_crypto_profile*profile,fake_ice*fake){
	int r=blk_crypto_profile_init(profile,1);
	if(r)return r;
	profile->private=fake;
	profile->ll_ops=(blk_crypto_ll_ops){
		.keyslot_program=fake_program,
		.keyslot_evict=fake_evict,
	};
	profile->key_types_supported=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED;
	profile->max_dun_bytes_supported=USERDATA_KEY_DUN_BYTES;
	profile->modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=USERDATA_KEY_DATA_UNIT_SIZE;
	return 0;
}

static bool zeroed(const void*data,size_t size){
	const uint8_t*p=data;
	for(size_t i=0;i<size;i++)if(p[i])return false;
	return true;
}

static int userdata_key_selftest(void){
	static fake_keymint keymint;
	static fake_ice ice;
	static userdata_key_source source;
	static userdata_key_ice attached;
	static blk_crypto_profile profile;
	const userdata_key_material*material=NULL;
	const uint8_t*software=NULL;
	size_t software_size=0;
	unsigned passed=0,failed=0;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)

	keymint=(fake_keymint){.form=USERDATA_KEY_RAW};
	check(!userdata_key_source_init(&source,&fake_ops,&keymint),
		"initialize a raw software key source");
	check(!userdata_key_source_acquire(&source,USERDATA_KEY_METADATA,
		USERDATA_KEY_RAW,&material)&&
		material&&material->size==USERDATA_KEY_RAW_SIZE&&material->bytes[1]==0x31,
		"acquire existing metadata key material without generating a key");
	check(!userdata_key_source_acquire(&source,USERDATA_KEY_METADATA,
		USERDATA_KEY_RAW,&material)&&keymint.acquires==1,
		"reuse a loaded material without another KeyMint operation");
	check(!userdata_key_source_acquire(&source,USERDATA_KEY_METADATA,
		USERDATA_KEY_WRAPPED,&material)&&
		!material&&keymint.acquires==1,
		"reject a form change without re-reading the container");
	check(!userdata_key_software_key(&source,USERDATA_KEY_METADATA,&software,&software_size)&&
		software_size==USERDATA_KEY_RAW_SIZE&&software[0]==0x30,
		"provide a raw 64-byte key to the software fscrypt/default-key path");
	check(userdata_key_ice_attach(&source,USERDATA_KEY_METADATA,&profile,&attached)==EACCES&&
		ice.programs==0,"never route a raw key through the wrapped-only ICE path");
	userdata_key_source_forget(&source);
	check(keymint.releases==1&&zeroed(&source.material[USERDATA_KEY_METADATA],
		sizeof(source.material[USERDATA_KEY_METADATA])),
		"forget releases and wipes raw material");
	userdata_key_source_destroy(&source);

	keymint=(fake_keymint){.form=USERDATA_KEY_WRAPPED};
	ice=(fake_ice){0};
	attached=(userdata_key_ice){0};
	check(!profile_init(&profile,&ice),"initialize fake ICE profile");
	check(!userdata_key_source_init(&source,&fake_ops,&keymint),
		"initialize a wrapped storage key source");
	check(!userdata_key_source_acquire(&source,USERDATA_KEY_SYSTEM_DE,
		USERDATA_KEY_WRAPPED,&material)&&
		material->size==USERDATA_KEY_WRAPPED_SIZE&&source.wrapped_used,
		"acquire one ephemeral wrapped key and consume the boot conversion");
	check(userdata_key_software_key(&source,USERDATA_KEY_SYSTEM_DE,
		&software,&software_size)==EACCES&&
		!software&&!software_size,"wrapped keys have no software raw-key fallback");
	check(!userdata_key_ice_attach(&source,USERDATA_KEY_SYSTEM_DE,&profile,&attached)&&
		attached.valid&&attached.slot&&ice.programs==1&&!ice.bad,
		"install the wrapped key in an AES-256-XTS 4 KiB ICE slot");
	check(!userdata_key_ice_detach(&source,&attached)&&ice.evicts==1&&
		zeroed(&attached,sizeof(attached))&&!ice.bad,
		"evict the volatile slot and wipe its key on normal teardown");
	check(userdata_key_source_acquire(&source,USERDATA_KEY_USER_DE,
		USERDATA_KEY_WRAPPED,&material)==EBUSY&&
		keymint.acquires==1,"allow only one 0x311d conversion per boot");
	check(!blk_crypto_profile_destroy(&profile),"destroy fake ICE profile");
	userdata_key_source_destroy(&source);

	static const enum fake_failure failures[]={FAKE_UPGRADE,FAKE_ROLLBACK,FAKE_USAGE,
		FAKE_UNKNOWN_TA,FAKE_RPMB_WRITE,FAKE_WRONG_FORM,FAKE_SHORT};
	static const int expected[]={EKEYREJECTED,EPERM,EPERM,ENOENT,EROFS,EPROTO,EPROTO};
	for(unsigned i=0;i<ARRAY_SIZE(failures);i++){
		keymint=(fake_keymint){.form=USERDATA_KEY_WRAPPED,.failure=failures[i]};
		check(!userdata_key_source_init(&source,&fake_ops,&keymint),
			"initialize a fail-closed source");
		check(userdata_key_source_acquire(&source,USERDATA_KEY_METADATA,
			USERDATA_KEY_WRAPPED,&material)==expected[i]&&!material&&source.poisoned,
			"stop and poison on upgrade, rollback, usage, unknown TA, write or bad output");
		check(userdata_key_source_acquire(&source,USERDATA_KEY_METADATA,
			USERDATA_KEY_WRAPPED,&material)==EROFS&&
			keymint.acquires==1,"a poisoned source never retries KeyMint or RPMB");
		userdata_key_source_destroy(&source);
	}

	keymint=(fake_keymint){.form=USERDATA_KEY_WRAPPED};
	ice=(fake_ice){.program_error=EIO};
	attached=(userdata_key_ice){0};
	check(!profile_init(&profile,&ice),"initialize failing fake ICE");
	check(!userdata_key_source_init(&source,&fake_ops,&keymint),
		"initialize source for ICE failure");
	check(!userdata_key_source_acquire(&source,USERDATA_KEY_USER_CE,
		USERDATA_KEY_WRAPPED,&material),
		"acquire the CE fake blob");
	check(userdata_key_ice_attach(&source,USERDATA_KEY_USER_CE,&profile,&attached)==EIO&&
		!attached.valid&&!attached.slot&&
		zeroed(&attached.key.bytes,sizeof(attached.key.bytes)),
		"ICE programming failure leaves no installed or retained key");
	ice.program_error=0;
	check(!blk_crypto_profile_destroy(&profile),"destroy failed fake ICE profile");
	userdata_key_source_destroy(&source);

	keymint=(fake_keymint){.form=USERDATA_KEY_WRAPPED};
	ice=(fake_ice){.evict_error=EIO};
	attached=(userdata_key_ice){0};
	check(!profile_init(&profile,&ice),"initialize eviction-failing fake ICE");
	check(!userdata_key_source_init(&source,&fake_ops,&keymint),
		"initialize source for eviction failure");
	check(!userdata_key_source_acquire(&source,USERDATA_KEY_METADATA,
		USERDATA_KEY_WRAPPED,&material),
		"acquire a wrapped key before eviction failure");
	check(!userdata_key_ice_attach(&source,USERDATA_KEY_METADATA,&profile,&attached),
		"install a key before eviction failure");
	check(userdata_key_ice_detach(&source,&attached)==EIO&&attached.retained&&source.poisoned&&
		!zeroed(&attached.key.bytes,sizeof(attached.key.bytes)),
		"eviction failure retains the key, poisons the source and permits no blind retry");
	check(userdata_key_ice_detach(&source,&attached)==EBUSY,
		"a retained key cannot be detached twice");
	ice.evict_error=0;
	check(!blk_crypto_profile_destroy(&profile),
		"cleanup retained fake ICE after fault injection");
	memset(&attached,0,sizeof(attached));
	userdata_key_source_destroy(&source);

	log_info("=== userdata key source self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(userdata_key,"userdata-key",
	"Userdata KeyMint and ICE key source lifecycle",userdata_key_selftest,SELFTEST_DEFAULT);
