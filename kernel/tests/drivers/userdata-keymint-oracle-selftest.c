/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "keymint-oracle-test"
#include"../../drivers/soc/firmware/qcom-qtee/keymint.h"
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/hash.h>
#include<kernel/fs/block-volume.h>
#include<kernel/fs/f2fs.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/storage/userdata-keymint-runtime.h>
#include<kernel/storage/virtio-block-test.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define ORACLE_BLOCK 4096U

typedef struct oracle{
	uint8_t digest[32],plain[QCOM_KEYMINT_PLAIN_SIZE],wrapped[QCOM_KEYMINT_EPHEMERAL_SIZE],kek[32];
	uint32_t commands[6];
	unsigned count;
	gendisk*view;
	gendisk*disk;
	uint64_t writes_before;
	uint64_t bytes_before;
}oracle;

static oracle fixture;

static gendisk*fixture_disk(bool metadata){
	static const char*const names[]={"vda","vdb"};
	gendisk*match=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		gendisk*disk=blk_disk_get_by_name(names[i]);
		if(!disk)goto fail;
		int r=f2fs_probe_superblock_magic(disk);
		if(r&&r!=EBADMSG){blk_disk_put(disk);goto fail;}
		if((r==0)!=metadata){blk_disk_put(disk);continue;}
		if(match){blk_disk_put(disk);goto fail;}
		match=disk;
	}
	return match;
fail:
	if(match)blk_disk_put(match);
	return NULL;
}

static int read_fixture(const char*path,void*data,size_t capacity,size_t*size){
	file*f=NULL;
	size_t done;
	int r=file_open(NULL,&f,path,FILE_READ|FILE_NOFOLLOW);
	if(r)return r;
	r=file_get_size(f,size);
	if(!r&&(!*size||*size>capacity))r=EPROTO;
	if(!r){
		r=file_read(f,data,*size,&done);
		if(!r&&done!=*size)r=EIO;
	}
	file_close(f);
	return r;
}

static bool take(const char**at,const char*end,char c){
	while(*at<end&&strchr(" \t\r\n",**at)&&**at)(*at)++;
	if(*at==end||**at!=c)return false;
	(*at)++;
	return true;
}

static int nibble(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	return -1;
}

static bool hex_string(const char**at,const char*end,uint8_t*out,size_t size){
	if(!take(at,end,'"')||(size_t)(end-*at)<2U*size+1U)return false;
	for(size_t i=0;i<size;i++){
		int hi=nibble(*(*at)++),lo=nibble(*(*at)++);
		if(hi<0||lo<0)return false;
		out[i]=(hi<<4)|lo;
	}
	return *(*at)++=='"';
}

static bool fixture_value(const char**at,const char*end,oracle*o,unsigned*seen){
	unsigned bit;
	char name;
	if(!take(at,end,'"')||end-*at<2)return false;
	name=*(*at)++;
	if(*(*at)++!='"'||!take(at,end,':'))return false;
	if(name=='P')bit=1;
	else if(name=='W')bit=2;
	else return false;
	if(*seen&bit)return false;
	*seen|=bit;
	return bit==1?hex_string(at,end,o->plain,sizeof(o->plain)):hex_string(at,end,o->wrapped,sizeof(o->wrapped));
}

static int load_fixture(oracle*o){
	char json[1024];
	size_t size;
	unsigned seen=0;
	int r=read_fixture("/kifs/keymint/keymint-fixture.json",json,sizeof(json),&size);
	if(r)return r;
	const char*at=json,*end=json+size;
	if(!take(&at,end,'{')||!hex_string(&at,end,o->digest,sizeof(o->digest))||
		!take(&at,end,':')||!take(&at,end,'{')||!fixture_value(&at,end,o,&seen)||
		!take(&at,end,',')||!fixture_value(&at,end,o,&seen)||!take(&at,end,'}')||!take(&at,end,'}'))return EPROTO;
	while(at<end&&strchr(" \t\r\n",*at)&&*at)at++;
	if(at!=end)return EPROTO;
	r=read_fixture("/kifs/keymint/kek",o->kek,sizeof(o->kek),&size);
	return r?:size!=sizeof(o->kek)?EPROTO:0;
}

static int fake_acquire(void*data,const userdata_metadata_request*request,
	uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE],bool*converted){
	oracle*o=data;
	qcom_keymint_input input={0};
	uint8_t digest[32],plain[QCOM_KEYMINT_PLAIN_SIZE];
	gendisk*disk=fixture_disk(true);
	fs_driver*driver=fs_driver_lookup("f2fs");
	crypto_hash*hash=NULL;
	file*root=NULL;
	int r=ENODEV;
	if(!disk||!driver)goto out;
	r=file_open_block_volume(driver,disk->registry_id,true,&root);
	if(!r)r=qcom_keymint_read_vold_key(&input,root);
	if(r)goto out;
	o->commands[o->count++]=QCOM_KEYMINT_CONFIGURE;
	if(!request->os_version||!request->os_patch_level||!request->vendor_patch_level){r=EINVAL;goto out;}
	o->commands[o->count++]=QCOM_KEYMINT_CHARACTERISTICS;
	hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	if(!hash){r=errno?:ENOMEM;goto out;}
	r=crypto_hash_update(hash,input.blob,input.blob_size);
	if(!r)r=crypto_hash_final(hash,digest,sizeof(digest));
	if(r)goto out;
	if(memcmp(digest,o->digest,sizeof(digest))){r=EKEYREJECTED;goto out;}
	o->commands[o->count++]=QCOM_KEYMINT_BEGIN;
	o->commands[o->count++]=QCOM_KEYMINT_UPDATE;
	o->commands[o->count++]=QCOM_KEYMINT_FINISH;
	crypto_request gcm={
		.algorithm=CRYPTO_ALGORITHM_AES_GCM,.key=o->kek,.key_length=sizeof(o->kek),
		.iv=input.encrypted,.iv_length=12,.src=input.encrypted+12,.dst=plain,.length=sizeof(plain),
		.tag=input.encrypted+12+sizeof(plain),.tag_length=16,
	};
	r=crypto_submit_provider("software-aes",&gcm);
	if(r)goto out;
	o->commands[o->count++]=QCOM_KEYMINT_CONVERT;
	*converted=true;
	if(memcmp(plain,o->plain,sizeof(plain))){r=EPROTO;goto out;}
	memcpy(wrapped,o->wrapped,sizeof(o->wrapped));
out:
	if(hash)crypto_hash_free(hash);
	crypto_memzero(plain,sizeof(plain));
	crypto_memzero(&input,sizeof(input));
	if(root)file_close(root);
	if(disk)blk_disk_put(disk);
	return r;
}

static int fake_remove(void*data){
	oracle*o=data;
	unsigned programs=0,duplicates=0,evicts=0;
	int r=dm_remove(o->view);
	if(r)return r;
	o->view=NULL;
	if(!o->disk||!virtio_blk_test_hwkm_stats(o->disk,&programs,&duplicates,&evicts)||
		programs!=1||duplicates||evicts!=1||o->disk->write_ops!=o->writes_before||
		o->disk->write_bytes!=o->bytes_before)
		r=EPROTO;
	if(virtio_blk_test_hwkm_disable(o->disk)&&!r)r=EIO;
	blk_disk_put(o->disk);
	o->disk=NULL;
	return r;
}

static int fake_install(void*data,const userdata_metadata_request*request,
	const uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE],char*name,size_t name_size){
	static const char magic[]="AUXHWKM1";
	oracle*o=data;
	dm_default_key_params params={.sector_size=ORACLE_BLOCK,.wrapped_key=true,.skip=true};
	blk_crypto_key key={0};
	dm_target target={0};
	gendisk*disk=NULL;
	unsigned programs=0,duplicates=0,evicts=0;
	int r;
	(void)request;
	if(memcmp(wrapped,magic,sizeof(magic)-1U))return EPROTO;
	disk=fixture_disk(false);
	if(!disk){r=ENODEV;goto out;}
	o->disk=disk;
	disk=blk_disk_get_by_id(o->disk->registry_id);
	if(!disk){r=ENODEV;goto out;}
	o->writes_before=o->disk->write_ops;
	o->bytes_before=o->disk->write_bytes;
	if((r=virtio_blk_test_hwkm_enable(o->disk)))goto out;
	if((r=blk_crypto_init_key(&key,wrapped,USERDATA_METADATA_WRAPPED_SIZE,
		BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,BLK_ENCRYPTION_MODE_AES_256_XTS,8,ORACLE_BLOCK)))goto out;
	if((r=dm_target_default_key(&target,0,disk->capacity,disk,0,&params,&key)))goto out;
	disk=NULL;
	if((r=dm_create("h1-userdata",NULL,&target,1,true,&o->view))){dm_target_destroy(&target);goto out;}
	r=f2fs_readonly_probe(o->view);
	if(!virtio_blk_test_hwkm_stats(o->disk,&programs,&duplicates,&evicts))programs=~0U;
	log_debug("H1_FAKE_HWKM_PROBE: r=%d program=%u duplicate=%u evict=%u write_ops=%llu/%llu write_bytes=%llu/%llu",
		r,programs,duplicates,evicts,(unsigned long long)o->disk->write_ops,
		(unsigned long long)o->writes_before,(unsigned long long)o->disk->write_bytes,
		(unsigned long long)o->bytes_before);
	if(!r&&(!virtio_blk_test_hwkm_stats(o->disk,&programs,&duplicates,&evicts)||
		programs!=1||duplicates||evicts||o->disk->write_ops!=o->writes_before||
		o->disk->write_bytes!=o->bytes_before))r=EPROTO;
	if(r){
		int cleanup=fake_remove(o);
		return cleanup?:r;
	}
	strlcpy(name,o->view->name,name_size);
	log_debug("H1_FAKE_HWKM: program=%u evict_pending read_ops=%llu write_ops=%llu write_bytes=%llu",
		programs,(unsigned long long)o->disk->read_ops,(unsigned long long)o->disk->write_ops,
		(unsigned long long)o->disk->write_bytes);
	crypto_memzero(&key,sizeof(key));
	return 0;
out:
	crypto_memzero(&key,sizeof(key));
	if(disk)blk_disk_put(disk);
	if(o->view){dm_remove(o->view);o->view=NULL;}
	if(o->disk){
		virtio_blk_test_hwkm_disable(o->disk);
		blk_disk_put(o->disk);
		o->disk=NULL;
	}
	return r;
}

static int oracle_test(bool upgraded){
	static const uint32_t sequence[]={QCOM_KEYMINT_CONFIGURE,QCOM_KEYMINT_CHARACTERISTICS,
		QCOM_KEYMINT_BEGIN,QCOM_KEYMINT_UPDATE,QCOM_KEYMINT_FINISH,QCOM_KEYMINT_CONVERT};
	userdata_metadata_provider provider={.acquire=fake_acquire,.install=fake_install,.remove=fake_remove,.data=&fixture};
	userdata_metadata_runtime runtime;
	userdata_metadata_result result;
	userdata_metadata_state state;
	userdata_metadata_request request={
		.os_version=170000,.os_patch_level=202608,.vendor_patch_level=20260201,
		.boot_patch_level="2026-08",.boot_patch_level_size=7,
		.android_patch_level="2026-08-05",.android_patch_level_size=10,
		.userdata_partuuid="11111111-1111-1111-1111-111111111111",
		.metadata_partuuid="22222222-2222-2222-2222-222222222222",
		.dm_params="cipher=aes-256-xts,iv_offset=0,sector_size=4096,dun_start=0,wrappedkey=1,skip=1",
	};
	request.dm_params_size=strlen(request.dm_params);
	int r=load_fixture(&fixture);
	if(r)goto out;
	r=userdata_metadata_runtime_init(&runtime,&provider,true);
	if(r)goto out;
	r=userdata_metadata_runtime_open(&runtime,&request,&result,true,true);
	if(upgraded){
		if(r==EBUSY&&!fixture.count&&!userdata_metadata_runtime_state(&runtime,&state)&&
			state.poisoned&&!state.conversions&&!strcmp(state.reason,"userdata.shrink.metadata_state")){
			log_info("WP1_ORACLE_UPGRADED: EBUSY, zero KeyMint commands, poisoned");
			r=0;
		}else r=EPROTO;
		goto out;
	}
	if(r)goto out;
	if(!result.lease||!result.disk[0]||fixture.count!=ARRAY_SIZE(sequence)||
		memcmp(fixture.commands,sequence,sizeof(sequence))||userdata_metadata_runtime_state(&runtime,&state)||
		state.conversions!=1||userdata_metadata_runtime_open(&runtime,&request,&result,true,true)!=EALREADY)
		r=EPROTO;
	int close=userdata_metadata_runtime_close(&runtime,result.lease,true,true);
	if(!r)r=close;
	if(!r&&userdata_metadata_runtime_open(&runtime,&request,&result,true,true)!=EALREADY)r=EPROTO;
	if(!r&&fixture.count!=ARRAY_SIZE(sequence))r=EPROTO;
	if(!r)log_info("H1_FAKE_HWKM_PASS: KeyMint sequence, wrapped mapping, two F2FS superblocks, checkpoint, clear, zero writes");
out:
	if(r)log_error("WP1 oracle failed: %d",r);
	if(!fixture.view)crypto_memzero(&fixture,sizeof(fixture));
	return r;
}

static int oracle_valid(void){return oracle_test(false);}
static int oracle_upgraded(void){return oracle_test(true);}

REGISTER_DRIVER_SELFTEST(userdata_keymint_oracle,"userdata-keymint-oracle",
	"runtime metadata lease against the ACK oracle",oracle_valid,SELFTEST_EXPLICIT);
REGISTER_DRIVER_SELFTEST(userdata_keymint_upgraded,"userdata-keymint-upgraded",
	"reject the upgraded metadata marker",oracle_upgraded,SELFTEST_EXPLICIT);
