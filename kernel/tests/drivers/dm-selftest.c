/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "dm-selftest"
#include<defines.h>
#include<errno.h>
#include<kernel/tests/selftest.h>
#include<kernel/crypt/crypto.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/storage/block-registry.h>
#include<string.h>
#include"../../drivers/storage/block/block-inventory-private.h"
#include"../../drivers/storage/dm/dm-internal.h"
#include"../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/storage/device-mapper.h>
#include"../../drivers/storage/block/block-partition-private.h"

static int dm_test_call(const char*method,ipcbus_writer*writer,uint64_t*reply,size_t capacity,size_t*length){
	const void*request;
	size_t size;
	int status,r=ipcbus_writer_finish(writer,&request,&size);
	if(!r)r=ipcbus_kconn_call(NULL,"/kernel/storage/default-key",method,request,size,
		reply,capacity,length,&status,0);
	return r?:status<0?-status:status;
}

static int dm_test_rebind_ex(uint64_t handle,const char*backing,uint64_t length,
	uint64_t iv_offset,uint64_t dun){
	uint64_t request[64],reply[64];
	size_t reply_length;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"handle");ipcbus_write_int(&writer,handle);
	ipcbus_write_key(&writer,"backing");ipcbus_write_string(&writer,backing);
	ipcbus_write_key(&writer,"start");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"length");ipcbus_write_int(&writer,(int64_t)length);
	ipcbus_write_key(&writer,"offset");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"iv_offset");ipcbus_write_int(&writer,(int64_t)iv_offset);
	ipcbus_write_key(&writer,"dun_start");ipcbus_write_int(&writer,dun);
	ipcbus_write_map_end(&writer);
	return dm_test_call("Rebind",&writer,reply,sizeof(reply),&reply_length);
}

static int dm_test_rebind(uint64_t handle,uint64_t dun){
	return dm_test_rebind_ex(handle,"dm-default-key-test",32,16,dun);
}

typedef struct dm_snapshot_race_state{
	gendisk**mapped;
	dm_default_key_params*params;
	blk_crypto_key*key;
}dm_snapshot_race_state;

static dm_snapshot_race_state*dm_snapshot_race;
static void dm_snapshot_race_replace(void);

static __attribute__((noinline)) void dm_block_rebind_test(gendisk**mapped,dm_default_key_params*params,
	blk_crypto_key*key,unsigned*passed,unsigned*failed){
	uint64_t request[64],*reply,value[64];
	size_t length,count;
	int status,r;
	int64_t instance;
	ipcbus_writer writer;
	dm_default_key_binding binding;
	gendisk*reference;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(!(reply=malloc(8192))){verify(false,"allocate block object test reply");return;}
	block_objects_flush();
	for(unsigned index=0;index<8;index++){
		uint64_t old_id=(*mapped)->registry_id;
		block_objects_test_pause(true);
		binding=(dm_default_key_binding){0};
		r=dm_default_key_detach(*mapped,&binding);
		if(!r){
			*mapped=NULL;
			reference=blk_disk_get_by_name("dm-default-key-test");
			if(!reference)r=ENODEV;
			else{
					r=dm_default_key_rebind(&binding,&reference,0,32,0,params,key,mapped);
					if(r&&reference)blk_disk_put(reference);
			}
		}
		block_objects_test_pause(false);
		block_objects_flush();
		verify(!r&&*mapped&&(*mapped)->registry_id!=old_id,"rapid rebind creates a new disk instance");
		if(r||!*mapped)break;
		r=ipcbus_kproperty_get("/kernel/block/dm-0","Instance",value,sizeof(value),&length,NULL);
		verify(!r&&ipcbus_view_int(ipcbus_view_root(value,length,NULL),&instance)&&
			(uint64_t)instance==(*mapped)->registry_id,"rapid rebind publishes the new block instance");
		ipcbus_writer_init(&writer,request,sizeof(request));
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"prefix");ipcbus_write_string(&writer,"/kernel/block/dm-0");
		ipcbus_write_map_end(&writer);
		const void*data;
		r=ipcbus_writer_finish(&writer,&data,&length);
		if(!r)r=ipcbus_kconn_call(NULL,"/bus","List",data,length,reply,8192,&length,&status,0);
		if(!r&&status<0)r=-status;
		count=0;
		if(!r){
			ipcbus_view rows=ipcbus_view_root(reply,length,NULL);
			for(size_t row=0;row<ipcbus_view_count(rows);row++){
				ipcbus_view entry=ipcbus_view_at(rows,row);
				const char*path=ipcbus_view_string(ipcbus_view_get(entry,"path"),NULL);
				const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
				if(path&&name&&!strcmp(path,"/kernel/block/dm-0")&&!strcmp(name,"Instance"))count++;
			}
		}
		ipcbus_writer_fini(&writer);
		verify(!r&&count==1,"rapid rebind leaves one dm-0 object on ipcbus");
	}
	{
		dm_snapshot_race_state race={.mapped=mapped,.params=params,.key=key};
		dm_snapshot_race=&race;
		block_objects_test_snapshot_hook(dm_snapshot_race_replace);
		block_objects_schedule();
		block_objects_flush();
		dm_snapshot_race=NULL;
		verify(*mapped&&(*mapped)->registry_id!=0,
			"reconcile a replacement created during the registry snapshot");
	}
	free(reply);
	#undef verify
}

static void dm_snapshot_race_replace(void){
	dm_default_key_binding binding={0};
	gendisk*reference;
	int r;
	if(!dm_snapshot_race||!*dm_snapshot_race->mapped)return;
	if(dm_default_key_detach(*dm_snapshot_race->mapped,&binding))return;
	*dm_snapshot_race->mapped=NULL;
	reference=blk_disk_get_by_name("dm-default-key-test");
	if(!reference){
		dm_default_key_binding_release(&binding);
		return;
	}
	r=dm_default_key_rebind(&binding,&reference,0,32,0,dm_snapshot_race->params,
		dm_snapshot_race->key,dm_snapshot_race->mapped);
	if(r&&reference)blk_disk_put(reference);
	if(r)dm_default_key_binding_release(&binding);
}

typedef struct dm_fake_ice{
	blk_crypto_profile profile;
	const blk_crypto_key*key;
	unsigned programs,evicts;
	int program_error,evict_error;
	uint64_t expected_dun;
	unsigned expected_unit;
	unsigned bad;
}dm_fake_ice;

static int dm_fake_ice_program(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	dm_fake_ice*fake=profile->private;
	fake->programs++;
	if(slot||!key||key->crypto_cfg.data_unit_size!=fake->expected_unit||
		key->size!=fake->key->size||memcmp(key->bytes,fake->key->bytes,key->size))fake->bad++;
	return fake->program_error;
}

static int dm_fake_ice_evict(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	dm_fake_ice*fake=profile->private;
	volatile uint8_t first=key?key->bytes[0]:0;
	fake->evicts++;
	if(slot||!key||key->size!=fake->key->size||memcmp(key->bytes,fake->key->bytes,key->size))fake->bad++;
	(void)first;
	return fake->evict_error;
}

static int dm_fake_ice_submit(gendisk*disk,bio*b){
	dm_fake_ice*fake=disk->private;
	if(!b->crypt_ctx||!b->crypt_keyslot||blk_crypto_keyslot_index(b->crypt_keyslot)||
		b->crypt_ctx->bc_key!=fake->key||b->crypt_ctx->bc_dun[0]!=fake->expected_dun||
		b->crypt_ctx->bc_key->crypto_cfg.data_unit_size!=fake->expected_unit)fake->bad++;
	bio_endio(b,0);
	return 0;
}

static const block_device_operations dm_fake_ice_ops={.submit=dm_fake_ice_submit};

static __attribute__((noinline)) void dm_fake_ice_test(gendisk*source,const dm_default_key_params*params,
	const blk_crypto_key*key,unsigned*passed,unsigned*failed){
	dm_fake_ice fake={.key=key,
	.expected_dun=params->dun_start+params->iv_offset/(params->sector_size/BLOCK_SECTOR_SIZE),
	.expected_unit=params->sector_size};
	const block_device_operations*old_ops=source->ops;
	void*old_private=source->private;
	dm_default_key_params wrong_params=*params;
	dm_target target;
	gendisk*reference=NULL,*mapped=NULL;
	dm_default_key_binding binding={0};
	blk_crypto_key wrong_key;
	uint8_t wrong_bytes[64]={0},*buffer;
	blk_crypto_key*owned=NULL;
	uint64_t*create_request=NULL,*create_reply=NULL;
	size_t create_length;
	unsigned before_zeroized;
	unsigned before_openers;
	int init_r,target_r;
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	buffer=malloc(4096);
	if(!buffer){verify(false,"allocate fake ICE buffer");goto out;}
	create_request=malloc(64*sizeof(*create_request));
	create_reply=malloc(64*sizeof(*create_reply));
	if(!create_request||!create_reply){verify(false,"allocate ICE failure IPC fixture");goto out;}
	if((r=blk_crypto_profile_init(&fake.profile,1))!=0){verify(false,"initialize fake ICE profile");goto out;}
	fake.profile.private=&fake;
	fake.profile.ll_ops=(blk_crypto_ll_ops){
		.keyslot_program=dm_fake_ice_program,.keyslot_evict=dm_fake_ice_evict,
	};
	fake.profile.max_dun_bytes_supported=8;
	fake.profile.key_types_supported=BLK_CRYPTO_KEY_TYPE_RAW;
	fake.profile.modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=params->sector_size;
	source->queue->crypto_profile=&fake.profile;
	source->ops=&dm_fake_ice_ops;source->private=&fake;
	reference=blk_disk_get_by_name("dm-default-key-test");
	if(!reference){verify(false,"reference fake ICE source");goto out;}
	r=dm_target_default_key(&target,0,32,reference,0,params,key);
	verify(!r&&fake.programs==1,"program the default-key slot with owner geometry");
	if(r){blk_disk_put(reference);reference=NULL;goto out;}
	if(!dm_create(NULL,&target,1,false,&mapped)){
		reference=NULL;
		r = blk_read(mapped, 0, buffer, 4096);
		verify(!r, "submit default-key I/O with the programmed slot and DUN");
		verify(!fake.bad, "fake ICE receives the programmed slot and DUN");
		verify(blk_crypto_evict_key(&fake.profile,key)==EBUSY,
			"keep the default-key slot busy while mapped");
		verify(!dm_remove(mapped),"release the default-key slot with the mapping");
		mapped=NULL;
		verify(fake.evicts==1,"normal mapping removal evicts the ICE slot");
	}else{
		verify(false,"create fake ICE default-key mapping");
		dm_target_destroy(&target);reference=NULL;
	}
	if((reference=blk_disk_get_by_name("dm-default-key-test"))!=NULL){
		if(!dm_target_default_key(&target,0,32,reference,0,params,key)){
			if(!dm_create(NULL,&target,1,false,&mapped)){
				reference=NULL;
				verify(!dm_default_key_detach(mapped,&binding),
					"detach a mapping before injecting rebind failure");
				mapped=NULL;
			}else{
				verify(false,"create the rebind-failure mapping");
				dm_target_destroy(&target);reference=NULL;
			}
		}else{
			verify(false,"construct the rebind-failure mapping");
			blk_disk_put(reference);reference=NULL;
		}
	}
	if(binding.valid){
		source->read_only=true;
		reference=blk_disk_get_by_name("dm-default-key-test");
		if(reference){
				r=dm_default_key_rebind(&binding,&reference,0,32,0,params,key,&mapped);
			verify(r==EROFS,"reject a rebind when the backing disk becomes read-only");
		}else verify(false,"reference the rebind-failure backing disk");
		source->read_only=false;
		verify(!blk_crypto_evict_key(&fake.profile,key),
			"release the keyslot after dm_create fails during rebind");
	}
	fake.evict_error=EIO;
	if((reference=blk_disk_get_by_name("dm-default-key-test"))!=NULL){
		if(!dm_target_default_key(&target,0,32,reference,0,params,key)){
			if(!dm_create(NULL,&target,1,false,&mapped)){
				reference=NULL;
				verify(!dm_remove(mapped),"remove a mapping with an injected eviction failure");
				mapped=NULL;
			}else{
				verify(false,"create the eviction-failure mapping");
				dm_target_destroy(&target);reference=NULL;
			}
		}else{
			verify(false,"construct the eviction-failure mapping");
			blk_disk_put(reference);reference=NULL;
		}
	}else verify(false,"reference the eviction-failure backing disk");
	verify(fake.evicts>=2,"normal removal calls ICE eviction");
	verify(blk_crypto_evict_key(&fake.profile,key)==EIO,
		"retain failed ICE eviction state for explicit cleanup");
	if((reference=blk_disk_get_by_name("dm-default-key-test"))!=NULL){
		r=dm_target_default_key(&target,0,32,reference,0,params,key);
		verify(r==EIO,"reject a new mapping while the ICE owner is poisoned");
		if(!r)dm_target_destroy(&target);
		blk_disk_put(reference);reference=NULL;
	}
	fake.evict_error=0;
	verify(!blk_crypto_evict_key(&fake.profile,key),
		"clear failed ICE eviction state after retry");
	blk_crypto_test_reset_zeroized();
	owned=malloc(sizeof(*owned));
	reference=blk_disk_get_by_name("dm-default-key-test");
	before_openers=source->openers;
	init_r=owned&&reference?(*owned=*key,0):EINVAL;
	target_r=!init_r?dm_target_default_key(&target,0,32,reference,0,params,owned):init_r;
	if(owned&&reference&&!target_r){
		target.owned_crypto_key=owned;
		owned=NULL;
		blk_disk_test_fail_add_disk(EIO);
		r=dm_create(NULL,&target,1,false,&mapped);
		verify(r==EIO&&before_openers&&source->openers==before_openers-1&&
			!blk_crypto_test_slot_key(&fake.profile,0)&&
			!blk_crypto_test_slot_key_owned(&fake.profile,0),
			"release backing pin, keyslot and owned key on add_disk failure");
		reference=NULL;
	}else{
		verify(false,"construct the add_disk failure ownership fixture");
		if(reference)blk_disk_put(reference);
		if(owned)crypto_memzero(owned,sizeof(*owned)),free(owned);
	}
	fake.evict_error=EIO;
	before_zeroized=blk_crypto_test_zeroized_keys();
	owned=malloc(sizeof(*owned));
	reference=blk_disk_get_by_name("dm-default-key-test");
	init_r=owned&&reference?(*owned=*key,0):EINVAL;
	target_r=!init_r?dm_target_default_key(&target,0,32,reference,0,params,owned):init_r;
	if(owned&&reference&&!target_r){
		target.owned_crypto_key=owned;
		if(!dm_create(NULL,&target,1,false,&mapped)){
			reference=NULL;
			verify(!dm_remove(mapped),"remove a mapping with an injected eviction failure");
			mapped=NULL;
			verify(blk_crypto_test_owned_key(&fake.profile,0)!=NULL,
				"retain Create-owned key after ICE eviction failure");
			fake.evict_error=0;
			verify(!blk_crypto_evict_key(&fake.profile,owned),
				"retry the retained Create-owned key eviction");
			verify(!blk_crypto_test_owned_key(&fake.profile,0)&&
				blk_crypto_test_zeroized_keys()>before_zeroized,
				"zero and free the retained Create-owned key");
			owned=NULL;
			}else{
				verify(false,"create the owned-key eviction fixture");
			}
	}else{
		verify(false,"construct the owned-key eviction fixture");
		if(reference)blk_disk_put(reference);
		if(owned)crypto_memzero(owned,sizeof(*owned)),free(owned);
	}
	fake.program_error=EIO;
	{
		static const char create_key_hex[]=
			"000102030405060708090a0b0c0d0e0f"
			"101112131415161718191a1b1c1d1e1f"
			"202122232425262728292a2b2c2d2e2f"
			"303132333435363738393a3b3c3d3e3f";
		ipcbus_writer create_writer;
		ipcbus_writer_init(&create_writer,create_request,64*sizeof(*create_request));
		ipcbus_write_map_begin(&create_writer);
		ipcbus_write_key(&create_writer,"cipher");ipcbus_write_string(&create_writer,"aes-xts-plain64");
		ipcbus_write_key(&create_writer,"key");ipcbus_write_string(&create_writer,create_key_hex);
		ipcbus_write_key(&create_writer,"iv_offset");ipcbus_write_int(&create_writer,16);
		ipcbus_write_key(&create_writer,"backing");ipcbus_write_string(&create_writer,"dm-default-key-test");
		ipcbus_write_key(&create_writer,"start");ipcbus_write_int(&create_writer,0);
		ipcbus_write_key(&create_writer,"sector_size");ipcbus_write_int(&create_writer,4096);
		ipcbus_write_key(&create_writer,"iv_large_sectors");ipcbus_write_bool(&create_writer,true);
		ipcbus_write_key(&create_writer,"allow_discards");ipcbus_write_bool(&create_writer,true);
		ipcbus_write_map_end(&create_writer);
		r=dm_test_call("Create",&create_writer,create_reply,64*sizeof(*create_reply),&create_length);
		verify(r==EIO,"fail Create when ICE programming fails");
		verify(!blk_crypto_test_slot_key(&fake.profile,0)&&
			!blk_crypto_test_slot_key_owned(&fake.profile,0),
			"do not retain the freed Create key in a failed ICE slot");
	}
	fake.program_error=0;
	fake.evict_error=0;
	{
		static const char create_key_hex[]=
			"000102030405060708090a0b0c0d0e0f"
			"101112131415161718191a1b1c1d1e1f"
			"202122232425262728292a2b2c2d2e2f"
			"303132333435363738393a3b3c3d3e3f";
		gendisk*created=NULL;
		char created_name[FILE_NAME_MAX]={0};
		int64_t handle;
		unsigned before_create_zeroized=blk_crypto_test_zeroized_keys();
		ipcbus_view result;
		ipcbus_writer create_writer;
		ipcbus_writer_init(&create_writer,create_request,64*sizeof(*create_request));
		ipcbus_write_map_begin(&create_writer);
		ipcbus_write_key(&create_writer,"cipher");ipcbus_write_string(&create_writer,"aes-xts-plain64");
		ipcbus_write_key(&create_writer,"key");ipcbus_write_string(&create_writer,create_key_hex);
		ipcbus_write_key(&create_writer,"iv_offset");ipcbus_write_int(&create_writer,16);
		ipcbus_write_key(&create_writer,"backing");ipcbus_write_string(&create_writer,"dm-default-key-test");
		ipcbus_write_key(&create_writer,"start");ipcbus_write_int(&create_writer,0);
		ipcbus_write_key(&create_writer,"sector_size");ipcbus_write_int(&create_writer,4096);
		ipcbus_write_key(&create_writer,"iv_large_sectors");ipcbus_write_bool(&create_writer,true);
		ipcbus_write_key(&create_writer,"allow_discards");ipcbus_write_bool(&create_writer,true);
		ipcbus_write_map_end(&create_writer);
		r=dm_test_call("Create",&create_writer,create_reply,64*sizeof(*create_reply),&create_length);
		result=ipcbus_view_root(create_reply,create_length,NULL);
		if(!r){
			const char*name=ipcbus_view_string(ipcbus_view_get(result,"name"),NULL);
			if(name)strlcpy(created_name,name,sizeof(created_name));
			created=created_name[0]?blk_disk_get_by_name(created_name):NULL;
		}
		verify(!r&&created,"create an ICE-backed mapping for ownership adoption");
		if(created){
			blk_disk_put(created);created=NULL;
			ipcbus_writer_init(&create_writer,create_request,64*sizeof(*create_request));
			ipcbus_write_map_begin(&create_writer);
			ipcbus_write_key(&create_writer,"name");ipcbus_write_string(&create_writer,created_name);
			ipcbus_write_map_end(&create_writer);
			r=dm_test_call("Detach",&create_writer,create_reply,64*sizeof(*create_reply),&create_length);
			result=ipcbus_view_root(create_reply,create_length,NULL);
			verify(!r&&ipcbus_view_int(ipcbus_view_get(result,"handle"),&handle),
				"detach the ICE-backed mapping into a key lease");
			if(!r){
				r=dm_test_rebind_ex((uint64_t)handle,"dm-default-key-test",64,16,0);
				verify(!r,"rebind the ICE-backed key lease");
				verify(!blk_crypto_test_slot_key_owned(&fake.profile,0),
					"keep the ICE slot as a borrower after Rebind adoption");
				created=blk_disk_get_by_name(created_name);
				verify(created!=NULL,"republish the ICE-backed mapping after Rebind");
				if(created){
					blk_disk_put(created);
					r=dm_remove(created);
					verify(!r,"remove the ICE-backed mapping after Rebind");
					created=NULL;
				}
				verify(blk_crypto_test_zeroized_keys()==before_create_zeroized+1&&
					!blk_crypto_test_slot_key(&fake.profile,0),
					"zero and free the ICE-owned key exactly once");
			}
		}
		if(created)dm_remove(created);
	}
	wrong_params.sector_size=512;
	if((reference=blk_disk_get_by_name("dm-default-key-test"))!=NULL){
		verify(!blk_crypto_init_key(&wrong_key,wrong_bytes,sizeof(wrong_bytes),BLK_CRYPTO_KEY_TYPE_RAW,
			BLK_ENCRYPTION_MODE_AES_256_XTS,8,512),"initialize the incompatible ICE key");
		verify(dm_target_default_key(&target,0,32,reference,0,&wrong_params,&wrong_key)==ENOTSUP,
			"reject a key geometry absent from the ICE profile");
		blk_disk_put(reference);reference=NULL;
	}
	fake.program_error=EIO;
	if((reference=blk_disk_get_by_name("dm-default-key-test"))!=NULL){
		verify(dm_target_default_key(&target,0,32,reference,0,params,key)==EIO,
			"fail closed when ICE key programming fails");
		blk_disk_put(reference);reference=NULL;
	}
	verify(!fake.bad, "fake ICE observes stable ownership");
	verify(fake.evicts >= 2, "fake ICE observes keyslot cleanup and retry");
out:
	if(mapped)dm_remove(mapped);
	if(reference)blk_disk_put(reference);
	free(create_request);free(create_reply);
	free(buffer);
	source->queue->crypto_profile=NULL;source->ops=old_ops;source->private=old_private;
	if(fake.profile.initialized)verify(!blk_crypto_profile_destroy(&fake.profile),"destroy the idle fake ICE profile");
	#undef verify
}

static __attribute__((noinline)) void dm_split_skip_test(
	const dm_default_key_params*params,const blk_crypto_key*key,
	const blk_crypto_key*file_key,unsigned*passed,unsigned*failed
){
	static int inode;
	uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]={123};
	gendisk*disk=NULL,*first=NULL,*second=NULL;
	dm_target targets[2];
	uint8_t*data=zalloc(12288);
	bio_vec vec={.data=data,.len=8192};
	bio request={.op=BIO_WRITE,.vecs=&vec,.vec_count=1};
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	first=blk_disk_get_by_name("dm-default-key-test");
	second=blk_disk_get_by_name("dm-default-key-test");
	if(!data||!first||!second){verify(false,"allocate split skip fixture");goto out;}
	if(dm_target_default_key(&targets[0],0,8,first,32,params,key)||
		dm_target_default_key(&targets[1],8,8,second,40,params,key)){
		verify(false,"construct split skip targets");goto out;
	}
	if(dm_create(NULL,targets,2,false,&disk)){
		verify(false,"create split skip mapping");goto out;
	}
	first=NULL;second=NULL;
	request.disk=disk;
	verify(!fscrypt_bio_set_ctx(&request,&inode,file_key,dun),"authorize fscrypt file context");
	r=submit_bio(&request);
	verify(r==EEXIST&&!request.crypt_flags&&!request.crypt_default_key_owner,
		"reject a different default-key target after consuming the parent marker");
	bio_crypt_free_ctx(&request);
out:
	if(disk)dm_remove(disk);
	if(first)blk_disk_put(first);
	if(second)blk_disk_put(second);
	free(data);
	#undef verify
}

static __attribute__((noinline)) void dm_multiunit_skip_test(gendisk*disk,
	const blk_crypto_key*file_key,unsigned*passed,unsigned*failed){
	static int inode;
	uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]={123};
	uint8_t*data=zalloc(12288),*output=zalloc(12288);
	bio_vec vec;
	bio request;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(!data||!output){verify(false,"allocate multi-unit skip fixture");goto out;}
	for(size_t length=8192;length<=12288;length+=4096){
		for(size_t index=0;index<length;index++)data[index]=(uint8_t)(index*17U+length/4096U);
		vec=(bio_vec){.data=data,.len=length};
		request=(bio){.disk=disk,.op=BIO_WRITE,.vecs=&vec,.vec_count=1};
		verify(!fscrypt_bio_set_ctx(&request,&inode,file_key,dun),
			"authorize a multi-unit fscrypt write");
		verify(!submit_bio(&request),length==8192?
			"write two data units through one default-key target":
			"write three data units through one default-key target");
		bio_crypt_free_ctx(&request);
		vec.data=output;
		request=(bio){.disk=disk,.op=BIO_READ,.vecs=&vec,.vec_count=1};
		verify(!fscrypt_bio_set_ctx(&request,&inode,file_key,dun),
			"authorize a multi-unit fscrypt read");
		verify(!submit_bio(&request)&&!memcmp(data,output,length),length==8192?
			"read two data units through one default-key target":
			"read three data units through one default-key target");
		bio_crypt_free_ctx(&request);
	}
out:
	free(data);free(output);
	#undef verify
}

static int dm_default_key_resize_wait(gendisk*disk,sector_t length,unsigned*waits){
	for(unsigned attempt=0;attempt<1000;attempt++){
		int r=dm_default_key_resize(disk,length);
		if(r!=EBUSY)return r;
		if(waits)(*waits)++;
		task_msleep(1);
	}
	return EBUSY;
}

static __attribute__((noinline)) void dm_ipcbus_test(gendisk**mapped,unsigned*passed,unsigned*failed){
	static const char*const methods[]={"Inspect","Create","Detach","Rebind","Resize"};
	static const char key_hex[]=
		"000102030405060708090a0b0c0d0e0f"
		"101112131415161718191a1b1c1d1e1f"
		"202122232425262728292a2b2c2d2e2f"
		"303132333435363738393a3b3c3d3e3f";
	uint64_t request[64],*reply;
	dm_default_key_state*states;
	gendisk*created=NULL;
	gendisk*backing=NULL;
	char created_name[FILE_NAME_MAX]={0};
	uint8_t*probe=NULL;
	ipcbus_method*method=NULL;
	ipcbus_property*property=NULL;
	ipcbus_kconn*connection=NULL;
	ipcbus_ksub*subscription=NULL;
	ipcbus_kconn*monitor_connection=NULL;
	ipcbus_ksub*monitor_subscription=NULL;
	perm_cred stranger={.uid=1000,.gid=1000};
	perm_cred root={.uid=0};
	size_t length,count;
	int64_t handle;
	ipcbus_writer writer;
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(!(reply=malloc(8192))){verify(false,"allocate ipcbus reply");return;}
	for(size_t index=0;index<ARRAY_SIZE(methods);index++){
		r=ipcbus_call_lookup("/kernel/storage/default-key",methods[index],&stranger,&method);
		verify(r==EACCES&&!method,"deny non-root default-key method");
		if(method)ipcbus_method_put(method),method=NULL;
	}
	r=ipcbus_property_lookup("/kernel/storage/default-key","State",&stranger,PERM_READ,&property,NULL);
	verify(r==EACCES&&!property,"deny non-root default-key state");
	if(property)ipcbus_property_put(property);
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	r=dm_test_call("Inspect",&writer,reply,8192,&length);
	verify(!r&&ipcbus_view_type(ipcbus_view_root(reply,length,NULL))==IPCBUS_TYPE_ARRAY,
		"inspect mappings over ipcbus");
	probe=malloc(4096);
	backing=blk_disk_get_by_name("dm-default-key-test");
	verify(probe&&backing&&!blk_read(backing,0,probe,4096)&&probe[0]==0x61&&probe[1]==0xfa,
		"preserve the metadata ciphertext before ACK Create");
	if(backing)blk_disk_put(backing),backing=NULL;
	free(probe);probe=NULL;
	r=ipcbus_kconn_create(0,&monitor_connection);
	if(!r)r=ipcbus_kconn_subscribe_ex(monitor_connection,
		"/kernel/storage/default-key",NULL,IPCBUS_REG_MONITOR,0,&monitor_subscription);
	verify(!r&&monitor_subscription,"subscribe a monitor for secret Create coverage");
	r=ipcbus_call_lookup("/kernel/storage/default-key","Create",&root,&method);
	verify(!r&&method&&(method->flags&IPCBUS_REG_SECRET),
		"register Create as a secret IPCBUS method");
	if(method)ipcbus_method_put(method),method=NULL;
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"cipher");ipcbus_write_string(&writer,"aes-xts-plain64");
	ipcbus_write_key(&writer,"key");ipcbus_write_string(&writer,key_hex);
	ipcbus_write_key(&writer,"iv_offset");ipcbus_write_int(&writer,72);
	ipcbus_write_key(&writer,"backing");ipcbus_write_string(&writer,"dm-default-key-test");
	ipcbus_write_key(&writer,"start");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"sector_size");ipcbus_write_int(&writer,4096);
	ipcbus_write_key(&writer,"iv_large_sectors");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"allow_discards");ipcbus_write_bool(&writer,true);
	ipcbus_write_map_end(&writer);
	r=dm_test_call("Create",&writer,reply,8192,&length);
	verify(!r,"create an ACK default-key mapping over ipcbus");
		if(monitor_subscription){
			struct ipcbus_recv_ent event;
			bool saw_secret_traffic=false;
			for(unsigned index=0;index<8;index++){
				size_t got=0;
				if(ipcbus_kconn_recv(monitor_connection,NULL,0,&event,1,0,&got)||!got)break;
				if(event.type==IPCBUS_MSG_CALL||event.type==IPCBUS_MSG_REPLY){
					saw_secret_traffic=true;
				}
				if(event.off!=IPCBUS_OFF_NONE)
					(void)ipcbus_kconn_recv(monitor_connection,&event.handle,1,NULL,0,0,&got);
			}
			verify(!saw_secret_traffic,"keep raw Create key out of IPCBUS monitors");
		}
	if(!r){
		ipcbus_view result=ipcbus_view_root(reply,length,NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(result,"name"),NULL);
		int64_t capacity=0;
		verify(name&&ipcbus_view_int(ipcbus_view_get(result,"length"),&capacity)&&capacity==64,
			"return the rounded default-key mapping length");
		if(name)strlcpy(created_name,name,sizeof(created_name)),created=blk_disk_get_by_name(name);
		verify(created!=NULL,"publish the created default-key mapping");
		{
			bool geometry=false;
			ipcbus_writer_init(&writer,request,sizeof(request));
			ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
			r=dm_test_call("Inspect",&writer,reply,8192,&length);
			if(!r){
				ipcbus_view rows=ipcbus_view_root(reply,length,NULL);
				for(size_t index=0;index<ipcbus_view_count(rows);index++){
					ipcbus_view row=ipcbus_view_at(rows,index);
					const char*state_backing=ipcbus_view_string(ipcbus_view_get(row,"backing"),NULL);
					int64_t iv=0,dun=0;
					if(state_backing&&!strcmp(state_backing,"dm-default-key-test")&&
						ipcbus_view_int(ipcbus_view_get(row,"iv_offset"),&iv)&&
						ipcbus_view_int(ipcbus_view_get(row,"dun_start"),&dun)&&
						iv==72&&!dun)geometry=true;
				}
			}
			verify(geometry,"publish the ACK default-key DUN geometry");
		}
		if(created){
			uint8_t*data=malloc(4096);
			int read_r=data?blk_read(created,0,data,4096):ENOMEM;
			verify(!read_r,"read through the created default-key mapping");
			verify(!read_r&&data[0]==0x07&&data[1]==0x14,
				"decrypt the created default-key mapping");
			free(data);
		}
	}
	if(created&&created_name[0]){
		int64_t created_handle;
		blk_disk_put(created);
		created=NULL;
		ipcbus_writer_init(&writer,request,sizeof(request));
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,created_name);
		ipcbus_write_map_end(&writer);
		r=dm_test_call("Detach",&writer,reply,8192,&length);
		if(r||!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,length,NULL),"handle"),
			(int64_t*)&created_handle)){
			verify(false,"detach Create-owned mapping for lease rebind");
		}else{
			verify(true,"detach Create-owned mapping for lease rebind");
			r=dm_test_rebind_ex((uint64_t)created_handle,"dm-default-key-test",64,72,0);
			verify(!r,"rebind a Create-owned key after detach");
			if(!r)created=blk_disk_get_by_name(created_name);
			verify(!r&&created,"republish the Create-owned mapping after rebind");
		}
	}
	if(created){
		blk_disk_put(created);
		verify(!dm_remove(created),"remove the created default-key mapping");
		created=NULL;
	}
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"cipher");ipcbus_write_string(&writer,"aes-128-xts");
	ipcbus_write_key(&writer,"key");ipcbus_write_string(&writer,key_hex);
	ipcbus_write_key(&writer,"iv_offset");ipcbus_write_int(&writer,72);
	ipcbus_write_key(&writer,"backing");ipcbus_write_string(&writer,"dm-default-key-test");
	ipcbus_write_key(&writer,"start");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"sector_size");ipcbus_write_int(&writer,4096);
	ipcbus_write_key(&writer,"iv_large_sectors");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"allow_discards");ipcbus_write_bool(&writer,true);
	ipcbus_write_map_end(&writer);
	verify(dm_test_call("Create",&writer,reply,8192,&length)==ENOTSUP,
		"reject an unsupported ACK default-key cipher");
	r=ipcbus_kconn_create(0,&connection);
	if(!r)r=ipcbus_kconn_subscribe(connection,"/kernel/storage/default-key","Changed",0,&subscription);
	verify(!r,"subscribe to default-key changes");
	ipcbus_writer_init(&writer,request,sizeof(request));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,(*mapped)->name);
	ipcbus_write_map_end(&writer);
	r=dm_test_call("Detach",&writer,reply,8192,&length);
	if(r||!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,length,NULL),"handle"),&handle)||handle<=0){
		verify(false,"detach over ipcbus and obtain lease");goto out;
	}
	verify(true,"detach over ipcbus and obtain lease");
	*mapped=NULL;
	backing=blk_disk_get_by_name("dm-default-key-test");
	if(backing){
		backing->read_only=true;
		r=dm_test_rebind((uint64_t)handle,7);
		backing->read_only=false;
		verify(r==EROFS&&backing->openers==1,
			"release exactly one backing pin after late rebind failure");
		blk_disk_put(backing),backing=NULL;
	}else verify(false,"hold a backing pin for late rebind failure");
	if(subscription){
		struct ipcbus_recv_ent event;
		bool received=false;
		for(unsigned index=0;index<8&&!received;index++){
			size_t got=0;
			if(ipcbus_kconn_recv(connection,NULL,0,&event,1,3000,&got)||!got)break;
			if(event.type==IPCBUS_MSG_EVENT){
				const char*name=ipcbus_view_string(ipcbus_kconn_value(connection,&event),NULL);
				received=name&&!strcmp(name,"State");
			}
			if(event.off!=IPCBUS_OFF_NONE)
				(void)ipcbus_kconn_recv(connection,&event.handle,1,NULL,0,0,&got);
		}
		verify(received,"receive default-key state change");
	}
	verify(dm_test_rebind((uint64_t)handle+1,7)==ESTALE,"reject incorrect ipcbus lease");
	verify(dm_test_rebind((uint64_t)handle,8)==EINVAL,"reject changed ipcbus DUN");
	r=dm_test_rebind((uint64_t)handle,7);
	verify(!r,"rebind with original ipcbus lease");
	if(r)goto out;
	states=calloc(DM_DEVICES_MAX,sizeof(*states));
	if(!states){verify(false,"allocate ipcbus state fixture");goto out;}
	count=dm_default_key_states(states,DM_DEVICES_MAX);
	for(size_t index=0;index<count&&index<DM_DEVICES_MAX;index++){
		if(strcmp(states[index].backing,"dm-default-key-test"))continue;
		*mapped=blk_disk_get_by_name(states[index].name);
		if(*mapped){blk_disk_put(*mapped);break;}
	}
	verify(*mapped!=NULL,"inspect rebound mapping");
	free(states);
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(connection)ipcbus_kconn_destroy(connection);
	if(monitor_subscription)ipcbus_ksub_destroy(monitor_subscription);
	if(monitor_connection)ipcbus_kconn_destroy(monitor_connection);
	if(backing)blk_disk_put(backing);
	free(reply);
	#undef verify
}

static __attribute__((noinline)) bool dm_test_clone_file_context(bio*request,const void*inode){
	bio clone={0};
	bool same=!bio_crypt_clone_ctx(&clone,request)&&clone.crypt_flags==request->crypt_flags&&
		clone.crypt_ctx&&clone.crypt_ctx!=request->crypt_ctx&&
		clone.crypt_ctx->fscrypt_inode==inode&&
		!memcmp(clone.crypt_ctx,request->crypt_ctx,sizeof(*clone.crypt_ctx));
	bio_crypt_free_ctx(&clone);
	return same;
}

static __attribute__((noinline)) void dm_default_key_test(unsigned*passed,unsigned*failed){
	static const uint8_t expected[]={
		0x61,0xfa,0xc5,0x13,0xde,0xcb,0x07,0xc7,0x9e,0xb7,0x49,0xac,0x73,0xcc,0x23,0x41,
		0x3c,0x27,0x8c,0xd6,0x8c,0x50,0x5a,0xe6,0x79,0x99,0x71,0x44,0xe1,0x50,0x86,0x49,
	};
	static const uint8_t file_expected[]={
		0x2c,0x8d,0x5e,0x99,0xba,0x4e,0xe8,0x4a,0x21,0x7e,0x98,0x2d,0xa7,0xe8,0xeb,0x5e,
		0xcb,0x3d,0x2d,0x7e,0x79,0x4b,0x10,0x36,0x4b,0xc8,0x6e,0x5b,0x62,0x78,0x0c,0x85,
	};
	dm_default_key_params params={.sector_size=4096,.iv_offset=16,.dun_start=7,.skip=true};
	dm_default_key_binding binding={0};
	blk_crypto_key key,file_key;
	uint8_t key_bytes[64],*data,*raw,*output;
	uint64_t file_dun[BLK_CRYPTO_DUN_ARRAY_SIZE]={123};
	static int inode;
	gendisk*source=NULL,*reference=NULL,*mapped=NULL,*moved=NULL,*outer=NULL,*nestedref=NULL;
	dm_target target,nested;
	bio_vec vec;
	bio request;
	unsigned resize_waits=0;
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	data=malloc(4096);raw=malloc(4096);output=malloc(4096);
	if(!data||!raw||!output){verify(false,"allocate default-key fixture");goto out;}
	for(size_t index=0;index<sizeof(key_bytes);index++)key_bytes[index]=(uint8_t)index;
	verify(!blk_crypto_init_key(&key,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_RAW,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096),"initialize default key");
	for(size_t index=0;index<sizeof(key_bytes);index++)key_bytes[index]=(uint8_t)(index+1);
	verify(!blk_crypto_init_key(&file_key,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_RAW,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096),"initialize file key");
	for(size_t index=0;index<4096;index++)data[index]=(uint8_t)(index*13U+7U);
	if((r=ramdisk_create("dm-default-key-test",makedev(243,232),32768,&source))!=0){
		verify(false,"create default-key source");goto out;
	}
	reference=blk_disk_get_by_name("dm-default-key-test");
	if(!reference){verify(false,"reference default-key source");goto out;}
	verify(dm_target_default_key(&target,0,72,reference,0,&params,&key)==ERANGE,"reject mapping beyond source");
	params.sector_size=512;
	verify(dm_target_default_key(&target,0,32,reference,0,&params,&key)==EINVAL,"reject mismatched data unit");
	params.sector_size=4096;
	moved=zalloc(sizeof(*moved));
	if(moved){
		moved->queue=reference->queue;moved->capacity=reference->capacity;moved->logical_block_size=8192;
		verify(dm_target_default_key(&target,0,32,moved,0,&params,&key)==ENOTSUP,
			"reject data units smaller than backing blocks");
		moved->logical_block_size=1536;
		verify(dm_target_default_key(&target,0,32,moved,0,&params,&key)==ENOTSUP,
			"reject incompatible backing block geometry");
		free(moved);moved=NULL;
	}else verify(false,"allocate incompatible backing fixture");
	params.dun_start=UINT64_MAX;
	verify(dm_target_default_key(&target,0,32,reference,0,&params,&key)==ERANGE,"reject DUN overflow");
	params.dun_start=7;
	if((r=dm_target_default_key(&target,0,32,reference,0,&params,&key))!=0){
		verify(false,"construct default-key target");goto out;
	}
	if((r=dm_create(NULL,&target,1,false,&mapped))!=0){
		verify(false,"create default-key mapping");dm_target_destroy(&target);reference=NULL;goto out;
	}
	reference=NULL;
	blk_disk_probe_stop(mapped);
	dm_multiunit_skip_test(mapped,&file_key,passed,failed);
	verify(!blk_write(mapped,0,data,4096),"write encrypted metadata");
	verify(!blk_read(source,0,raw,4096)&&!memcmp(raw,expected,sizeof(expected)),"match host AES-XTS vector");
	verify(!blk_read(mapped,0,output,4096)&&!memcmp(data,output,4096),"read metadata plaintext");
	verify(!blk_claim_range(mapped,&target,0,32),"claim mapped default-key range");
	vec=(bio_vec){.data=raw,.len=4096};
	request=(bio){.disk=mapped,.sector=0,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,
		.holder=&target,.crypt_flags=BIO_CRYPT_RAW_VIEW};
	verify(!submit_bio(&request)&&!blk_read(source,0,output,4096)&&
		!memcmp(raw,output,4096),"write raw view through default-key mapping");
	request=(bio){.disk=mapped,.sector=0,.op=BIO_READ,.vecs=&vec,.vec_count=1,
		.holder=&target,.crypt_flags=BIO_CRYPT_RAW_VIEW};
	verify(!submit_bio(&request)&&!memcmp(raw,output,4096),"read raw view through default-key mapping");
	blk_release_range(mapped,&target,0,32);
	verify(!blk_claim_range(mapped,&target,0,32),"claim mapped default-key range again");
	blk_release_range(mapped,&target,0,32);
	key.bytes[0]^=1;
	verify(!blk_read(mapped,0,output,4096)&&memcmp(data,output,4096),"wrong metadata key produces different plaintext");
	key.bytes[0]^=1;
	nestedref=blk_disk_get_by_name("dm-default-key-test");
	params.dun_start++;
	if(nestedref&&!dm_target_default_key(&nested,0,32,nestedref,0,&params,&key)){
		if(!dm_create(NULL,&nested,1,false,&outer)){
			nestedref=NULL;
			verify(!blk_read(outer,0,output,4096)&&memcmp(data,output,4096),
				"wrong metadata DUN produces different plaintext");
			verify(!dm_remove(outer),"remove wrong-DUN mapping");outer=NULL;
		}else{
			verify(false,"create wrong-DUN mapping");dm_target_destroy(&nested);nestedref=NULL;
		}
	}else verify(false,"construct wrong-DUN mapping");
	if(nestedref){blk_disk_put(nestedref);nestedref=NULL;}
	params.dun_start--;
	verify(blk_read(mapped,32,output,4096)==EIO,"reject mapping overrun");
	spinlock_lock(&mapped->lifetime_lock);
	mapped->in_flight++;
	spinlock_unlock(&mapped->lifetime_lock);
	r=dm_default_key_resize(mapped,48);
	spinlock_lock(&mapped->lifetime_lock);
	mapped->in_flight--;
	spinlock_unlock(&mapped->lifetime_lock);
	verify(r==EBUSY,"reject resize while I/O is in flight");
	verify(!dm_default_key_resize_wait(mapped,48,&resize_waits)&&mapped->capacity==48,
		"grow only mapping tail after I/O drains");
	verify(dm_default_key_resize(mapped,72)==ERANGE&&mapped->capacity==48,"reject resize beyond source");
	verify(dm_default_key_resize(mapped,17)==EINVAL&&mapped->capacity==48,"reject unaligned resize");
	verify(!dm_default_key_resize_wait(mapped,32,&resize_waits)&&mapped->capacity==32,
		"shrink only mapping tail after I/O drains");
	if(resize_waits)log_info("dm resize retried EBUSY %u times",resize_waits);
	vec=(bio_vec){.data=data,.len=4096};
	request=(bio){.disk=mapped,.sector=8,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,
		.crypt_flags=BIO_CRYPT_SKIP_DEFAULT_KEY};
	verify(submit_bio(&request)==EINVAL,"reject skip without file context");
	verify(!bio_crypt_set_ctx(&request,&file_key,file_dun),"attach file crypt context");
	verify(submit_bio(&request)==EINVAL,"reject a generic context claiming the skip marker");
	bio_crypt_free_ctx(&request);
	request.crypt_flags=0;
	verify(!fscrypt_bio_set_ctx(&request,&inode,&file_key,file_dun),
		"attach an fscrypt-owned file context");
	verify(dm_test_clone_file_context(&request,&inode),"clone file context and skip flag");
	request.crypt_flags=0;
	verify(submit_bio(&request)==EEXIST,"reject file context without skip flag");
	request.crypt_flags=BIO_CRYPT_SKIP_DEFAULT_KEY;
	verify(!submit_bio(&request),"write file data with metadata encryption skipped");
	verify(!blk_read(source,8,raw,4096)&&!memcmp(raw,file_expected,sizeof(file_expected)),"match host file-key AES-XTS vector");
	request.op=BIO_READ;vec.data=output;
	request.crypt_flags=BIO_CRYPT_SKIP_DEFAULT_KEY;
	verify(!submit_bio(&request)&&!memcmp(data,output,4096),"read file data with file key and DUN");
	request.crypt_ctx->bc_dun[0]++;
	request.crypt_flags=BIO_CRYPT_SKIP_DEFAULT_KEY;
	verify(!submit_bio(&request)&&memcmp(data,output,4096),"wrong file DUN produces different plaintext");
	bio_crypt_free_ctx(&request);
	dm_split_skip_test(&params,&key,&file_key,passed,failed);
	nestedref=blk_disk_get_by_name(mapped->name);
	if(nestedref&&!dm_target_default_key(&nested,0,32,nestedref,0,&params,&key)){
		if(!dm_create(NULL,&nested,1,false,&outer)){
			nestedref=NULL;
			verify(blk_read(outer,0,output,4096)==EEXIST,"reject nested default-key mapping");
			verify(!dm_remove(outer),"remove nested mapping");outer=NULL;
		}else{
			verify(false,"create nested mapping");dm_target_destroy(&nested);nestedref=NULL;
		}
	}else verify(false,"construct nested mapping");
	blk_disk_probe_stop(source);
	dm_fake_ice_test(source,&params,&key,passed,failed);
	{
		gendisk*busy=blk_disk_get_by_name(mapped->name);
		verify(busy&&dm_default_key_detach(mapped,&binding)==EBUSY&&!binding.valid,
			"busy detach returns EBUSY without recursive media locking");
		if(busy)blk_disk_put(busy);
	}
	if((r=dm_default_key_detach(mapped,&binding))!=0){verify(false,"detach mapping");goto out;}
	verify(binding.key==&key,"detach preserves caller key");
	verify(blk_read(mapped,0,output,4096)==ENODEV,"reject I/O while detached");
	mapped=NULL;
	reference=blk_disk_get_by_name("dm-default-key-test");
	if(!reference){verify(false,"reference source for rebind");goto out;}
		verify(dm_default_key_rebind(&binding,&reference,8,32,0,&params,&key,&mapped)==EINVAL,
		"reject changed target start");
		verify(dm_default_key_rebind(&binding,&reference,0,32,8,&params,&key,&mapped)==EINVAL,
		"reject changed backing offset");
	moved=zalloc(sizeof(*moved));
	if(moved){
		spinlock_init(&moved->lifetime_lock);
		moved->start_sector=reference->start_sector+8;
		moved->diskseq=reference->diskseq;
		moved->media_generation=blk_disk_media_generation(reference);
			verify(dm_default_key_rebind(&binding,&moved,0,32,0,&params,&key,&mapped)==EINVAL,
			"reject changed backing partition start");
		moved->start_sector=reference->start_sector;
		moved->partition=reference->partition;
		moved->partition.scheme=BLK_PARTITION_GPT;
		moved->partition.unique_guid[0]=1;
			verify(dm_default_key_rebind(&binding,&moved,0,32,0,&params,&key,&mapped)==EINVAL,
			"reject a same-start partition with a different identity");
		free(moved);moved=NULL;
	}else verify(false,"allocate changed backing fixture");
	params.dun_start++;
		verify(dm_default_key_rebind(&binding,&reference,0,32,0,&params,&key,&mapped)==EINVAL,
		"reject changed DUN base");
	params.dun_start--;
	params.iv_offset+=8;
		verify(dm_default_key_rebind(&binding,&reference,0,32,0,&params,&key,&mapped)==EINVAL,
		"reject changed IV offset");
	params.iv_offset-=8;
		if((r=dm_default_key_rebind(&binding,&reference,0,32,0,&params,&key,&mapped))!=0){
		verify(false,"rebind mapping");goto out;
	}
	reference=NULL;
	verify(!binding.valid&&!blk_read(mapped,0,output,4096)&&!memcmp(data,output,4096),
		"rebound mapping retains metadata plaintext");
	dm_block_rebind_test(&mapped,&params,&key,passed,failed);
	if(!mapped)goto out;
	dm_ipcbus_test(&mapped,passed,failed);
	if(!mapped)goto out;
	{
		dm_default_key_binding media_binding={0};
		reference=blk_disk_get_by_name("dm-default-key-test");
		if(!reference||dm_default_key_detach(mapped,&media_binding)!=0)
			verify(false,"detach mapping for media-generation check");
		else{
			mapped=NULL;
			blk_disk_notify_change(reference);
			verify(dm_default_key_rebind(&media_binding,&reference,0,32,0,&params,&key,&mapped)==EINVAL,
				"reject a media-generation change during rebind");
		}
		if(reference){blk_disk_put(reference);reference=NULL;}
	}
out:
	if(outer)dm_remove(outer);
	if(nestedref)blk_disk_put(nestedref);
	if(reference)blk_disk_put(reference);
	if(mapped)dm_remove(mapped);
	if(source)del_disk(source);
	explicit_bzero(&key,sizeof(key));explicit_bzero(&file_key,sizeof(file_key));
	explicit_bzero(key_bytes,sizeof(key_bytes));
	free(data);free(raw);free(output);
	#undef verify
}

static void dm_default_key_claim_test(unsigned*passed,unsigned*failed){
	dm_default_key_params params={.sector_size=4096,.iv_offset=16,.dun_start=7,.skip=true};
	blk_crypto_key key;
	uint8_t key_bytes[64],*data=NULL,*raw=NULL;
	gendisk*source=NULL,*partition=NULL,*mapped=NULL;
	dm_target target;
	bio_vec vec;
	bio request;
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	data=malloc(4096);raw=malloc(4096);
	if(!data||!raw){verify(false,"allocate translated-claim buffers");goto out;}
	for(size_t i=0;i<sizeof(key_bytes);i++)key_bytes[i]=(uint8_t)i;
	for(size_t i=0;i<4096;i++)data[i]=(uint8_t)(i*19U+3U),raw[i]=(uint8_t)(i*23U+5U);
	verify(!blk_crypto_init_key(&key,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_RAW,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096),"initialize translated-claim key");
	if(ramdisk_create("dm-default-key-claim",makedev(243,233),64U*BLOCK_SECTOR_SIZE,&source)){
		verify(false,"create translated-claim source");goto out;
	}
	verify(!blk_partition_add(source,0,8,56,NULL,NULL),"create nonzero backing partition");
	partition=blk_disk_get_by_name("dm-default-key-claim1");
	if(!partition){verify(false,"reference nonzero backing partition");goto out;}
	r=dm_target_default_key(&target,0,48,partition,8,&params,&key);
	verify(!r,"construct nonzero-offset default-key target");
	if(r)goto out;
	if(dm_create(NULL,&target,1,false,&mapped)){
		verify(false,"create translated-claim mapping");
		dm_target_destroy(&target);
		goto out;
	}
	partition=NULL;
	log_info("dm translated claim dm_start=%llu backing_start=%llu offset=%llu length=%llu",
		(unsigned long long)mapped->start_sector,
		(unsigned long long)source->partitions[0]->start_sector,
		(unsigned long long)target.offset,(unsigned long long)target.length);
	vec=(bio_vec){.data=data,.len=4096};
	request=(bio){.disk=mapped,.sector=0,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,
		.bytes=4096};
	r=submit_bio(&request);
	if(r)log_error("dm translated metadata before claim errno=%d",r);
	verify(!r,"write metadata before translated claim");
	verify(!blk_claim_range(mapped,&target,0,48),"claim translated dm range");
	request=(bio){.disk=mapped,.sector=40,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,
		.bytes=4096,.holder=&target};
	r=submit_bio(&request);
	if(r)log_error("dm translated metadata under claim errno=%d",r);
	verify(!r,"write metadata at mapped tail under claim");
	vec.data=raw;
	request=(bio){.disk=mapped,.sector=40,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,
		.bytes=4096,.holder=&target,.crypt_flags=BIO_CRYPT_RAW_VIEW};
	r=submit_bio(&request);
	if(r)log_error("dm translated raw under claim errno=%d",r);
	verify(!r,"write raw view at mapped tail under claim");
	r=blk_write_owner(source,56,data,4096,&key);
	if(r!=EBUSY)log_error("dm translated backing metadata errno=%d",r);
	verify(r==EBUSY,
		"claim protects backing tail beyond dm-relative range");
	r=blk_write_raw(source,56,raw,4096,&key);
	if(r!=EBUSY)log_error("dm translated backing raw errno=%d",r);
	verify(r==EBUSY,
		"raw claim protects backing tail beyond dm-relative range");
	blk_release_range(mapped,&target,0,48);
	out:
	if(mapped)dm_remove(mapped);
	if(partition)blk_disk_put(partition);
	if(source)del_disk(source);
	explicit_bzero(&key,sizeof(key));
	explicit_bzero(key_bytes,sizeof(key_bytes));
	free(data);free(raw);
	#undef verify
}

typedef struct dm_wrapped_event{
	const blk_crypto_key*key;
	uint64_t dun;
	unsigned slot;
	bool ctx;
}dm_wrapped_event;

#define DM_WRAPPED_EVENTS 32U

typedef struct dm_wrapped_fake{
	blk_crypto_profile profile;
	const blk_crypto_key*slot_keys[2];
	unsigned programs,evicts,submits,duplicates,bad;
	dm_wrapped_event events[DM_WRAPPED_EVENTS];
	int program_error,evict_error;
}dm_wrapped_fake;

static int dm_wrapped_program(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	dm_wrapped_fake*fake=profile->private;
	fake->programs++;
	if(slot>=ARRAY_SIZE(fake->slot_keys)||!key||key->size!=100||
		key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED)fake->bad++;
	else{
		if(fake->slot_keys[slot])fake->duplicates++;
		fake->slot_keys[slot]=key;
	}
	return fake->program_error;
}

static int dm_wrapped_evict(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	dm_wrapped_fake*fake=profile->private;
	fake->evicts++;
	if(slot>=ARRAY_SIZE(fake->slot_keys)||!key||key->size!=100)fake->bad++;
	if(fake->evict_error)return fake->evict_error;
	if(slot<ARRAY_SIZE(fake->slot_keys))fake->slot_keys[slot]=NULL;
	return 0;
}

static int dm_wrapped_submit(gendisk*disk,bio*b){
	dm_wrapped_fake*fake=disk->private;
	dm_wrapped_event*event=&fake->events[fake->submits%DM_WRAPPED_EVENTS];
	fake->submits++;
	*event=(dm_wrapped_event){.ctx=b->crypt_ctx!=NULL};
	if(b->crypt_ctx){
		event->key=b->crypt_ctx->bc_key;
		event->dun=b->crypt_ctx->bc_dun[0];
		event->slot=b->crypt_keyslot?blk_crypto_keyslot_index(b->crypt_keyslot):UINT_MAX;
	}
	bio_endio(b,0);
	return 0;
}

static bool dm_wrapped_saw(const dm_wrapped_fake*fake,unsigned first,
	const blk_crypto_key*key,uint64_t dun,unsigned slot,bool ctx
){
	unsigned end=fake->submits;
	unsigned begin=end>DM_WRAPPED_EVENTS?end-DM_WRAPPED_EVENTS:0;
	if(first>begin)begin=first;
	for(unsigned index=begin;index<end;index++){
		const dm_wrapped_event*event=&fake->events[index%DM_WRAPPED_EVENTS];
		if(event->ctx==ctx&&(!ctx||(event->key==key&&event->dun==dun&&event->slot==slot)))return true;
	}
	return false;
}

static int dm_wrapped_remove_wait(gendisk**mapped){
	for(unsigned attempt=0;attempt<1000;attempt++){
		int r=dm_remove(*mapped);
		if(r!=EBUSY){
			if(!r)*mapped=NULL;
			return r;
		}
		task_msleep(1);
	}
	return EBUSY;
}

static int dm_wrapped_evict_wait(blk_crypto_profile*profile,const blk_crypto_key*key){
	for(unsigned attempt=0;attempt<1000;attempt++){
		int r=blk_crypto_evict_key(profile,key);
		if(r!=EBUSY)return r;
		task_msleep(1);
	}
	return EBUSY;
}

static const block_device_operations dm_wrapped_ops={.submit=dm_wrapped_submit};

static void dm_default_key_wrapped_test(unsigned*passed,unsigned*failed){
	dm_default_key_params params={.sector_size=4096,.iv_offset=16,.dun_start=7,.wrapped_key=true,.skip=true};
	dm_wrapped_fake fake={0};
	blk_crypto_key key_a,key_b,key_c,file_key;
	uint64_t file_dun[BLK_CRYPTO_DUN_ARRAY_SIZE]={123};
	uint8_t key_bytes[100],*buffer;
	gendisk*source=NULL,*reference=NULL,*mapped=NULL,*nestedref=NULL,*outer=NULL;
	dm_target target,nested;
	blk_crypto_keyslot*extra=NULL;
	bio_vec vec;
	bio request={0};
	int r;
	#define verify(c,w) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",w);}}while(0)
	if(!(buffer=calloc(1,4096))){verify(false,"allocate wrapped test buffer");goto out;}
	vec=(bio_vec){.data=buffer,.len=4096};
	request=(bio){.op=BIO_WRITE,.vecs=&vec,.vec_count=1,.bytes=4096};
	for(size_t index=0;index<sizeof(key_bytes);index++)key_bytes[index]=(uint8_t)(index+0x40);
	if(blk_crypto_init_key(&key_a,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize wrapped key A");goto out;}
	key_bytes[0]^=0x80;
	if(blk_crypto_init_key(&key_b,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize wrapped key B");goto out;}
	key_bytes[0]^=0x40;
	if(blk_crypto_init_key(&key_c,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize wrapped key C");goto out;}
	key_bytes[0]^=0x20;
	if(blk_crypto_init_key(&file_key,key_bytes,sizeof(key_bytes),BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)){verify(false,"initialize wrapped file key");goto out;}
	if(blk_crypto_profile_init(&fake.profile,2)){verify(false,"initialize wrapped profile");goto out;}
	fake.profile.private=&fake;
	fake.profile.ll_ops=(blk_crypto_ll_ops){.keyslot_program=dm_wrapped_program,.keyslot_evict=dm_wrapped_evict};
	fake.profile.max_dun_bytes_supported=8;
	fake.profile.key_types_supported=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED;
	fake.profile.modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=4096;
	if(ramdisk_create("dm-default-key-wrapped-test",makedev(243,234),32768,&source)){
		verify(false,"create wrapped source");goto out;
	}
	source->queue->crypto_profile=&fake.profile;
	source->ops=&dm_wrapped_ops;
	source->private=&fake;

	reference=blk_disk_get_by_name("dm-default-key-wrapped-test");
	if(!reference){verify(false,"reference wrapped source");goto out;}
	r=dm_target_default_key(&target,0,32,reference,0,&params,&key_a);
	verify(!r&&fake.programs==1,"construct wrapped default-key target");
	if(r){blk_disk_put(reference);reference=NULL;goto out;}
	reference=NULL;
	if(dm_create(NULL,&target,1,false,&mapped)){
		verify(false,"create wrapped default-key mapping");dm_target_destroy(&target);goto out;
	}
	verify(!blk_read(mapped,0,buffer,4096)&&dm_wrapped_saw(&fake,0,&key_a,9,0,true),
		"wrapped I/O carries the programmed slot and DUN");
	verify(!blk_read(mapped,8,buffer,4096)&&fake.programs==1,
		"reuse the mapping keyslot without programming it twice");
	verify(blk_crypto_evict_key(&fake.profile,&key_a)==EBUSY,
		"keep a mapped wrapped key busy until teardown");
	verify(!blk_crypto_get_keyslot(&fake.profile,&key_a,&extra),"take an extra request reference");
	verify(!dm_wrapped_remove_wait(&mapped),"remove the wrapped mapping with a live request reference");
	verify(fake.evicts==0,"defer eviction until the last request reference leaves");
	if(extra){blk_crypto_put_keyslot(extra);extra=NULL;}
	verify(!dm_wrapped_evict_wait(&fake.profile,&key_a)&&fake.evicts==1,
		"evict after the final request reference");

	reference=blk_disk_get_by_name("dm-default-key-wrapped-test");
	if(!reference){verify(false,"reference wrapped skip source");goto out;}
	if(dm_target_default_key(&target,0,32,reference,0,&params,&key_a)){
		verify(false,"construct wrapped skip target");blk_disk_put(reference);reference=NULL;goto out;
	}
	reference=NULL;
	if(dm_create(NULL,&target,1,false,&mapped)){
		verify(false,"create wrapped skip mapping");dm_target_destroy(&target);goto out;
	}
	request.disk=mapped;
	verify(!bio_crypt_set_ctx(&request,&file_key,file_dun),"attach a wrapped file context");
	request.crypt_flags=BIO_CRYPT_SKIP_DEFAULT_KEY;
	unsigned skip_first=fake.submits;
	r=submit_bio(&request);
	if(r||!dm_wrapped_saw(&fake,skip_first,&file_key,123,1,true))log_info(
		"wrapped skip r=%d submits=%u",r,fake.submits);
	verify(!r&&dm_wrapped_saw(&fake,skip_first,&file_key,123,1,true),
		"forward a skipped wrapped file context unchanged");
	request.crypt_flags=0;
	verify(submit_bio(&request)==EEXIST,"reject a file context without the skip marker");
	bio_crypt_free_ctx(&request);
	request.crypt_flags=BIO_CRYPT_RAW_VIEW;
	unsigned raw_first=fake.submits;
	verify(!submit_bio(&request)&&dm_wrapped_saw(&fake,raw_first,NULL,0,0,false),
		"forward a raw view without a key context");
	verify(!dm_wrapped_evict_wait(&fake.profile,&file_key),"evict the idle wrapped file key");

	nestedref=blk_disk_get_by_name(mapped->name);
	if(!nestedref){verify(false,"reference nested wrapped mapping");goto out;}
	verify(dm_target_default_key(&nested,0,32,nestedref,0,&params,&key_a)==EEXIST,
		"reject a second default-key layer over wrapped metadata");
	blk_disk_put(nestedref);nestedref=NULL;
	verify(!dm_wrapped_remove_wait(&mapped),"remove the wrapped skip mapping");

	reference=blk_disk_get_by_name("dm-default-key-wrapped-test");
	if(!reference){verify(false,"reference exhaustion source");goto out;}
	if(dm_target_default_key(&target,0,32,reference,0,&params,&key_a)){
		verify(false,"reserve first wrapped slot");blk_disk_put(reference);reference=NULL;goto out;
	}
	reference=NULL;
	reference=blk_disk_get_by_name("dm-default-key-wrapped-test");
	if(!reference){verify(false,"reference second wrapped slot");dm_target_destroy(&target);goto out;}
	if(dm_target_default_key(&nested,0,32,reference,0,&params,&key_b)){
		verify(false,"reserve second wrapped slot");blk_disk_put(reference);reference=NULL;dm_target_destroy(&target);goto out;
	}
	reference=NULL;
	reference=blk_disk_get_by_name("dm-default-key-wrapped-test");
	if(!reference){verify(false,"reference exhausted wrapped slot");dm_target_destroy(&nested);dm_target_destroy(&target);goto out;}
	verify(dm_target_default_key(&nested,0,32,reference,0,&params,&key_c)==EBUSY,
		"reject a third wrapped key when every slot is busy");
	blk_disk_put(reference);reference=NULL;
	dm_target_destroy(&nested);
	dm_target_destroy(&target);

	fake.evict_error=EIO;
	reference=blk_disk_get_by_name("dm-default-key-wrapped-test");
	if(!reference){verify(false,"reference eviction-failure source");goto out;}
	if(dm_target_default_key(&target,0,32,reference,0,&params,&key_a)){
		verify(false,"construct eviction-failure target");blk_disk_put(reference);reference=NULL;goto out;
	}
	reference=NULL;
	dm_target_destroy(&target);
	verify(fake.evicts>=3,"inject a wrapped slot eviction failure");
	reference=blk_disk_get_by_name("dm-default-key-wrapped-test");
	if(!reference){verify(false,"reference poisoned wrapped source");goto out;}
	verify(dm_target_default_key(&target,0,32,reference,0,&params,&key_b)==EIO,
		"retain a failed wrapped slot and refuse new programming");
	blk_disk_put(reference);reference=NULL;
	fake.evict_error=0;
	verify(!blk_crypto_evict_key(&fake.profile,&key_a),"retry the retained wrapped eviction");
	reference=blk_disk_get_by_name("dm-default-key-wrapped-test");
	if(!reference){verify(false,"reference recovered wrapped source");goto out;}
	verify(!dm_target_default_key(&target,0,32,reference,0,&params,&key_b),
		"program a wrapped slot again after successful eviction");
	reference=NULL;
	dm_target_destroy(&target);
	verify(!fake.bad&&!fake.duplicates,"wrapped slot ownership stays stable");
out:
	if(request.crypt_ctx)bio_crypt_free_ctx(&request);
	if(extra)blk_crypto_put_keyslot(extra);
	if(outer)dm_remove(outer);
	if(mapped)dm_remove(mapped);
	if(nestedref)blk_disk_put(nestedref);
	if(reference)blk_disk_put(reference);
	if(source)del_disk(source);
	if(fake.profile.initialized)verify(!blk_crypto_profile_destroy(&fake.profile),"destroy the wrapped test profile");
	explicit_bzero(&key_a,sizeof(key_a));explicit_bzero(&key_b,sizeof(key_b));
	explicit_bzero(&key_c,sizeof(key_c));explicit_bzero(&file_key,sizeof(file_key));
	explicit_bzero(key_bytes,sizeof(key_bytes));
	if(buffer){explicit_bzero(buffer,4096);free(buffer);}
	#undef verify
}

static int dm_selftest(void){
	sector_t sectors=(sector_t)1U<<55;
	size_t chunk=dm_target_chunk_bytes(sectors,BLOCK_SECTOR_SIZE);
	unsigned passed=0,failed=0;
	static const char valid[]="cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1";
	static const char*const invalid[]={
		"cipher=aes-128-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=2",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=1234,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,skip=1,wrappedkey=1",
		"cipher=aes-256-xts,iv_offset=18446744073709551616,sector_size=4096,dun_start=7,wrappedkey=1,skip=1",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,extra=0",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,secret",
		"cipher=aes-256-xts,iv_offset=0x1000,sector_size=4096,dun_start=7,wrappedkey=1,skip=1,",
		"cipher=aes-256-xts,iv_offset=+1,sector_size=4096,dun_start=7,wrappedkey=1,skip=1"
	};
	dm_default_key_params params={0},before;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	if(chunk!=BLOCK_SECTOR_SIZE)return EIO;
	check(!dm_default_key_parse_params(valid,sizeof(valid),&params),"valid default-key parameters parse");
	check(params.iv_offset==0x1000&&params.sector_size==4096&&params.dun_start==7&&
		params.wrapped_key&&params.skip,"default-key parameters retain DUN and flags");
	for(size_t index=0;index<sizeof(invalid)/sizeof(invalid[0]);index++){
		before=params;
		check(dm_default_key_parse_params(invalid[index],strlen(invalid[index])+1,&params)!=0&&
			!memcmp(&params,&before,sizeof(params)),"malformed default-key parameters are rejected atomically");
	}
	check(dm_default_key_parse_params(NULL,1,&params)==EINVAL,"null default-key text is rejected");
	check(dm_default_key_parse_params(valid,sizeof(valid)-1,&params)==EINVAL,"unterminated default-key text is rejected");
	dm_default_key_test(&passed,&failed);
	dm_default_key_claim_test(&passed,&failed);
	dm_default_key_wrapped_test(&passed,&failed);
	log_info("=== dm self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dm,"dm","Device mapper split length",dm_selftest,SELFTEST_DEFAULT);
