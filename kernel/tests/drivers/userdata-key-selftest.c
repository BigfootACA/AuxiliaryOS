// SPDX-License-Identifier: GPL-2.0-only
#define TAG "userdata-key-test"
#include<errno.h>
#include<string.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task-api.h>
#include<kernel/storage/userdata-key.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/storage/device-mapper.h>
#include"../../drivers/storage/userdata-key-private.h"
#include"../../fs/optical/optical.h"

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

typedef struct fake_f2fs{
	unsigned attempts,adds,removes,fail_add;
	optical_super*seen[16];
	uint8_t keys[16][USERDATA_KEY_RAW_SIZE];
	uint8_t removed[FSCRYPT_KEY_IDENTIFIER_SIZE];
	bool bad;
}fake_f2fs;

static fake_f2fs provision_f2fs;
static optical_super provision_super1,provision_super2;
static userdata_keys_volume_id provision_identity;
static userdata_keys_dm_state live_states[2];
static gendisk live_backing;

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
	for(size_t i=0;i<material->size;i++)
		material->bytes[i]=(uint8_t)(0x30U+(unsigned)role+i);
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

static int fake_f2fs_add(struct optical_super*super,const void*raw,size_t size,
	const uint8_t expected[FSCRYPT_KEY_IDENTIFIER_SIZE],
	uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]){
	unsigned call=provision_f2fs.attempts++;
	if(!super||expected||size!=USERDATA_KEY_RAW_SIZE||
		call>=ARRAY_SIZE(provision_f2fs.keys)){
		provision_f2fs.bad=true;
		return EINVAL;
	}
	if(provision_f2fs.fail_add==call+1)return EIO;
	identifier[0]=((const uint8_t*)raw)[0];
	for(unsigned index=0;index<provision_f2fs.adds;index++)
		if(provision_f2fs.seen[index]==super&&
			provision_f2fs.keys[index][0]==identifier[0])return EEXIST;
	if(provision_f2fs.adds>=ARRAY_SIZE(provision_f2fs.keys)){
		provision_f2fs.bad=true;
		return ENOSPC;
	}
	provision_f2fs.seen[provision_f2fs.adds]=super;
	memcpy(provision_f2fs.keys[provision_f2fs.adds++],raw,size);
	return 0;
}

static int fake_f2fs_remove(struct optical_super*super,
	const uint8_t identifier[FSCRYPT_KEY_IDENTIFIER_SIZE]){
	if(!super||!identifier)return EINVAL;
	provision_f2fs.removes++;
	provision_f2fs.removed[0]=identifier[0];
	return 0;
}

static size_t fake_states(userdata_keys_dm_state*states,size_t count){
	size_t copied=MIN(count,ARRAY_SIZE(live_states));
	if(copied)memcpy(states,live_states,copied*sizeof(*states));
	return copied;
}

static gendisk*fake_get_backing(const char*name){
	return name&&!strcmp(name,provision_identity.backing)?&live_backing:NULL;
}

static void fake_put_backing(gendisk*disk){
	(void)disk;
}

static const userdata_keys_f2fs_ops fake_f2fs_ops={
	.add=fake_f2fs_add,
	.remove=fake_f2fs_remove,
	.states=fake_states,
	.get_backing=fake_get_backing,
	.put_backing=fake_put_backing,
};

static int userdata_key_selftest(void){
	static fake_keymint keymint;
	static fake_ice ice;
	static userdata_key_source source;
	static userdata_key_source provision_source;
	static userdata_key_ice attached;
	static blk_crypto_profile profile,program_failed,clear_failed;
	static gendisk mapped1,mapped2;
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
	check(userdata_key_source_acquire(&source,USERDATA_KEY_METADATA,
		USERDATA_KEY_WRAPPED,&material)==EEXIST&&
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
	check(!profile_init(&program_failed,&ice),"initialize failing fake ICE");
	check(!userdata_key_source_init(&source,&fake_ops,&keymint),
		"initialize source for ICE failure");
	check(!userdata_key_source_acquire(&source,USERDATA_KEY_USER_CE,
		USERDATA_KEY_WRAPPED,&material),
		"acquire the CE fake blob");
	check(userdata_key_ice_attach(&source,USERDATA_KEY_USER_CE,&program_failed,&attached)==EIO&&
		!attached.valid&&!attached.slot&&
		zeroed(&attached.key.bytes,sizeof(attached.key.bytes)),
		"ICE programming failure leaves no installed or retained key");
	ice.program_error=0;
	check(blk_crypto_profile_destroy(&program_failed)==EIO&&!ice.evicts,
		"failed ICE programming prevents cleanup I/O");
	userdata_key_source_destroy(&source);

	keymint=(fake_keymint){.form=USERDATA_KEY_WRAPPED};
	ice=(fake_ice){.evict_error=EIO};
	attached=(userdata_key_ice){0};
	check(!profile_init(&clear_failed,&ice),"initialize eviction-failing fake ICE");
	check(!userdata_key_source_init(&source,&fake_ops,&keymint),
		"initialize source for eviction failure");
	check(!userdata_key_source_acquire(&source,USERDATA_KEY_METADATA,
		USERDATA_KEY_WRAPPED,&material),
		"acquire a wrapped key before eviction failure");
	check(!userdata_key_ice_attach(&source,USERDATA_KEY_METADATA,&clear_failed,&attached),
		"install a key before eviction failure");
	check(userdata_key_ice_detach(&source,&attached)==EIO&&attached.retained&&source.poisoned&&
		!zeroed(&attached.key.bytes,sizeof(attached.key.bytes)),
		"eviction failure retains the key, poisons the source and permits no blind retry");
	check(userdata_key_ice_detach(&source,&attached)==EBUSY,
		"a retained key cannot be detached twice");
	ice.evict_error=0;
	check(blk_crypto_profile_destroy(&clear_failed)==EIO&&ice.evicts==1,
		"failed ICE clear prevents cleanup retries");
	memset(&attached,0,sizeof(attached));
	userdata_key_source_destroy(&source);

	mapped1=(gendisk){.diskseq=0x5678,.start_sector=0};
	mapped1.dev=makedev(DM_MAJOR,1);
	memcpy(mapped1.name,"dm-1",sizeof("dm-1"));
	memcpy(mapped1.part_label,"userdata",sizeof("userdata"));
	mapped2=(gendisk){.diskseq=0x9abc,.start_sector=0};
	mapped2.dev=makedev(DM_MAJOR,2);
	memcpy(mapped2.name,"dm-2",sizeof("dm-2"));
	memcpy(mapped2.part_label,"userdata",sizeof("userdata"));
	provision_super1=(optical_super){.disk=&mapped1};
	provision_super2=(optical_super){.disk=&mapped2};
	provision_identity=(userdata_keys_volume_id){
		.backing_start=4096,.start=0,.sector_size=4096,.gpt=true};
	memcpy(provision_identity.label,"userdata",sizeof("userdata"));
	memcpy(provision_identity.backing,"sda16",sizeof("sda16"));
	for(unsigned index=0;index<sizeof(provision_identity.unique_guid);index++)
		provision_identity.unique_guid[index]=(uint8_t)(0x80U+index);
	live_backing=(gendisk){.start_sector=4096,.capacity=65536};
	live_backing.partition.scheme=BLK_PARTITION_GPT;
	memcpy(live_backing.partition.unique_guid,provision_identity.unique_guid,
		sizeof(live_backing.partition.unique_guid));
	live_states[0]=(userdata_keys_dm_state){
		.backing_start=4096,.start=0,.length=8192,
		.params={.sector_size=4096}};
	memcpy(live_states[0].name,"dm-1",sizeof("dm-1"));
	memcpy(live_states[0].backing,"sda16",sizeof("sda16"));
	live_states[1]=live_states[0];
	memcpy(live_states[1].name,"dm-2",sizeof("dm-2"));
	keymint=(fake_keymint){.form=USERDATA_KEY_RAW};
	provision_f2fs=(fake_f2fs){0};
	check(!userdata_key_source_init(&provision_source,&fake_ops,&keymint),
		"initialize a fake DE/CE key source");
	userdata_keys_volume_id invalid=provision_identity;
	invalid.gpt=false;
	check(userdata_keys_bind_volume(&provision_super1,&invalid,&provision_source)==EINVAL,
		"userdata binding requires a GPT partition");
	invalid.gpt=true;
	memset(invalid.unique_guid,0,sizeof(invalid.unique_guid));
	check(userdata_keys_bind_volume(&provision_super1,&invalid,&provision_source)==EINVAL,
		"userdata binding requires a nonzero unique partition GUID");
	check(!userdata_keys_bind_volume(&provision_super1,&provision_identity,&provision_source),
		"bind the source to the mapped userdata backing identity");
	check(!userdata_keys_provision_super_with_ops(&provision_super1,&fake_f2fs_ops)&&
		provision_f2fs.adds==2&&provision_f2fs.removes==0&&!provision_f2fs.bad&&
		provision_f2fs.seen[0]==&provision_super1&&
		provision_f2fs.keys[0][0]==0x31&&provision_f2fs.keys[1][0]==0x33,
		"provision raw DE and CE keys through the F2FS keyring helper");
	check(!(provision_source.loaded&(BIT(USERDATA_KEY_SYSTEM_DE)|BIT(USERDATA_KEY_USER_CE)))&&
		zeroed(&provision_source.material[USERDATA_KEY_SYSTEM_DE],
			sizeof(provision_source.material[USERDATA_KEY_SYSTEM_DE]))&&
		zeroed(&provision_source.material[USERDATA_KEY_USER_CE],
			sizeof(provision_source.material[USERDATA_KEY_USER_CE])),
		"provision wipes raw keys after installing them in the filesystem keyring");
	check(!userdata_keys_provision_super_with_ops(&provision_super1,&fake_f2fs_ops)&&
		provision_f2fs.attempts==4&&provision_f2fs.adds==2,
		"re-provisioning an already loaded superblock reports keyring EEXIST");
	check(!userdata_keys_provision_super_with_ops(&provision_super2,&fake_f2fs_ops)&&
		provision_f2fs.adds==4&&provision_f2fs.seen[2]==&provision_super2&&
		provision_f2fs.keys[2][0]==0x31&&provision_f2fs.keys[3][0]==0x33,
		"a new superblock after detach/rebind receives both keys again");
	live_states[0].length=16384;
	live_states[1].length=16384;
	check(!userdata_keys_bind_volume(&provision_super2,&provision_identity,
		&provision_source)&&
		!userdata_keys_provision_super_with_ops(&provision_super2,&fake_f2fs_ops)&&
		provision_f2fs.adds==4,"grow keeps the identity valid and can rebind by length");
	live_states[0].length=4096;
	live_states[1].length=4096;
	check(!userdata_keys_provision_super_with_ops(&provision_super2,&fake_f2fs_ops)&&
		provision_f2fs.adds==4,"shrink keeps the provisioned identity valid");
	live_states[0].length=65537;
	live_states[1].length=65537;
	check(userdata_keys_provision_super_with_ops(&provision_super2,&fake_f2fs_ops)==ENOENT&&
		provision_f2fs.adds==4,"a dm length beyond the backing partition is rejected");
	live_states[0].length=8192;
	live_states[1].length=8192;
	live_backing.partition.unique_guid[0]^=0xff;
	check(userdata_keys_provision_super_with_ops(&provision_super2,&fake_f2fs_ops)==ENOENT&&
		provision_f2fs.adds==4,"a same-label volume with a different GPT GUID is rejected");
	live_backing.partition.unique_guid[0]^=0xff;
	live_states[0].start=1;
	live_states[1].start=1;
	check(userdata_keys_provision_super_with_ops(&provision_super2,&fake_f2fs_ops)==ENOENT&&
		provision_f2fs.adds==4,"a same-label volume with a different start is rejected");
	live_states[0].start=0;
	live_states[1].start=0;
	unsigned acquired=keymint.acquires;
	for(unsigned field=0;field<3;field++){
		userdata_keys_dm_state saved=live_states[1];
		userdata_keys_volume_id changed=provision_identity;
		if(field==0)changed.offset=live_states[1].offset=8;
		if(field==1)changed.wrapped_key=live_states[1].params.wrapped_key=true;
		if(field==2)changed.skip=live_states[1].params.skip=true;
		check(userdata_keys_provision_super_with_ops(&provision_super2,&fake_f2fs_ops)==ENOENT&&
			keymint.acquires==acquired,"changed offset, wrapped or skip cannot select keys");
		check(userdata_keys_bind_volume(&provision_super2,&changed,&provision_source)==EEXIST,
			"rebind cannot replace the fixed mapping parameters");
		live_states[1]=saved;
	}
	userdata_keys_unbind_volume(&provision_super2);
	check(userdata_keys_provision_super_with_ops(&provision_super1,&fake_f2fs_ops)==ENOENT,
		"an unbound volume cannot be provisioned");
	userdata_key_source_destroy(&provision_source);

	keymint=(fake_keymint){.form=USERDATA_KEY_RAW};
	provision_f2fs=(fake_f2fs){.fail_add=2};
	check(!userdata_key_source_init(&provision_source,&fake_ops,&keymint),
		"initialize rollback test source");
	check(!userdata_keys_bind_volume(&provision_super1,&provision_identity,&provision_source),
		"bind rollback test volume");
	check(userdata_keys_provision_super_with_ops(&provision_super1,&fake_f2fs_ops)==EIO&&
		provision_f2fs.attempts==2&&provision_f2fs.adds==1&&
		provision_f2fs.removes==1&&provision_f2fs.removed[0]==0x31,
		"CE installation failure rolls back the DE key and never exposes either key");
	userdata_keys_unbind_volume(&provision_super1);
	userdata_key_source_destroy(&provision_source);

	ipcbus_method*provision=NULL;
	check(!ipcbus_call_lookup("/kernel/userdata","Provision",NULL,&provision)&&provision&&provision->fn,
		"the Provision handler is registered");
	if(provision&&provision->fn){
		task*self=task_current();
		ipcbus_kcall call={.who={.pid=self?self->pid:0}};
		uint64_t saved=self?self->cap_effective:0;
		check(self&&call.who.pid&&task_capable(self,NS_CAP_SYS_ADMIN)&&
			-provision->fn(&call,NULL)==EINVAL,
			"a SYS_ADMIN root caller reaches the request check");
		if(self){
			self->cap_effective=0;
			check(!task_capable(self,NS_CAP_SYS_ADMIN)&&-provision->fn(&call,NULL)==EPERM,
				"a root caller without SYS_ADMIN cannot Provision");
			self->cap_effective=saved;
		}
		call.who.pid=0x3fffffff;
		check(-provision->fn(&call,NULL)==ESRCH,"a vanished sender cannot Provision");
	}
	if(provision)ipcbus_method_put(provision);

	log_info("=== userdata key source self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(userdata_key,"userdata-key",
	"Userdata KeyMint and ICE key source lifecycle",userdata_key_selftest,SELFTEST_DEFAULT);
