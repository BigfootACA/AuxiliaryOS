/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "keymint-oracle-test"
#include"../../drivers/soc/firmware/qcom-qtee/keymint.h"
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<kernel/crypt/hash.h>
#include<kernel/fs/block-volume.h>
#include<kernel/fs/f2fs.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/storage/userdata-keymint-runtime.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define ORACLE_BLOCK 4096U

typedef struct oracle{
	uint8_t digest[32],plain[QCOM_KEYMINT_PLAIN_SIZE],wrapped[QCOM_KEYMINT_EPHEMERAL_SIZE],kek[32];
	uint8_t raw[64];
	uint32_t commands[6];
	unsigned count;
	gendisk*view;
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

static int oracle_io(dm_target*target,bio*b,sector_t sector,void*data,size_t bytes,size_t offset){
	int r=0;
	(void)offset;
	if(b->op!=BIO_READ)return EROFS;
	uint8_t*block=malloc(ORACLE_BLOCK);
	if(!block)return ENOMEM;
	for(size_t offset=0;offset<bytes;){
		uint64_t dun=sector/8U;
		size_t skip=(sector%8U)*BLOCK_SECTOR_SIZE,copy=MIN(bytes-offset,ORACLE_BLOCK-skip);
		uint8_t iv[16]={0};
		if((r=blk_read(target->device,dun*8U,block,ORACLE_BLOCK)))break;
		for(unsigned i=0;i<8;i++)iv[i]=dun>>(8*i);
		crypto_request xts={
			.algorithm=CRYPTO_ALGORITHM_AES_XTS,.key=fixture.raw,.key_length=sizeof(fixture.raw),
			.iv=iv,.iv_length=sizeof(iv),.src=block,.dst=block,.length=ORACLE_BLOCK,
		};
		if((r=crypto_submit_provider("software-aes",&xts)))break;
		memcpy((uint8_t*)data+offset,block+skip,copy);
		offset+=copy;sector+=copy/BLOCK_SECTOR_SIZE;
	}
	crypto_memzero(block,ORACLE_BLOCK);
	free(block);
	return r;
}

static int oracle_release(dm_target*target){
	blk_disk_put(target->device);
	return 0;
}

static const dm_target_type oracle_target={.name="oracle-xts",.io=oracle_io,.release=oracle_release};

static int fake_remove(void*data){
	oracle*o=data;
	int r=dm_remove(o->view);
	if(!r){
		o->view=NULL;
		crypto_memzero(o->raw,sizeof(o->raw));
	}
	return r;
}

static int fake_install(void*data,const userdata_metadata_request*request,
	const uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE],char*name,size_t name_size){
	static const char magic[]="AUXHWKM1";
	oracle*o=data;
	uint8_t w[USERDATA_METADATA_WRAPPED_SIZE];
	gendisk*disk;
	int r;
	(void)request;
	/* WP2's test HWKM wire format. Only the oracle sidecar supplies W. */
	memcpy(w,wrapped,sizeof(w));
	if(memcmp(w,magic,sizeof(magic)-1U)){
		crypto_memzero(w,sizeof(w));return EPROTO;
	}
	crypto_request gcm={
		.algorithm=CRYPTO_ALGORITHM_AES_GCM,.key=o->kek,.key_length=sizeof(o->kek),
		.iv=w+8,.iv_length=12,.src=w+20,.dst=o->raw,.length=sizeof(o->raw),
		.associated_data=magic,.associated_data_length=sizeof(magic)-1U,.tag=w+84,.tag_length=16,
	};
	r=crypto_submit_provider("software-aes",&gcm);
	crypto_memzero(w,sizeof(w));
	if(r)goto out;
	disk=fixture_disk(false);
	if(!disk){r=ENODEV;goto out;}
	dm_target target={.length=disk->capacity,.type=&oracle_target,.device=disk};
	r=dm_create("oracle-userdata",NULL,&target,1,true,&o->view);
	if(r){blk_disk_put(disk);goto out;}
	r=f2fs_readonly_probe(o->view);
	if(r){
		int cleanup=fake_remove(o);
		return cleanup?:r;
	}
	strlcpy(name,o->view->name,name_size);
	return 0;
out:
	crypto_memzero(o->raw,sizeof(o->raw));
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
		.os_version=170000,.os_patch_level=202608,.vendor_patch_level=20260801,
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
	if(!r)log_info("WP1_ORACLE_PASS: vold GCM, one conversion, strict F2FS probe, close, EALREADY");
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
