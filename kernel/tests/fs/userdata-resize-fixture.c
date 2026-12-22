/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/optical/optical.h"
#include<kernel/storage/block-registry.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/storage/userdata-key.h>
#include<kernel/tests/selftest.h>

/* The matching host fixture uses public, synthetic XTS and fscrypt keys. */
static int fixture_acquire(void*data,userdata_key_role role,userdata_key_form form,
	userdata_key_material*material){
	uint8_t seed=*(const uint8_t*)data;
	if(form!=USERDATA_KEY_RAW||
		(role!=USERDATA_KEY_SYSTEM_DE&&role!=USERDATA_KEY_USER_CE))return EINVAL;
	material->form=form;
	material->size=USERDATA_KEY_RAW_SIZE;
	for(unsigned i=0;i<material->size;i++)
		material->bytes[i]=(uint8_t)(seed+i+(role==USERDATA_KEY_SYSTEM_DE));
	return 0;
}

static int fixture_map(void){
	static const userdata_key_ops ops={.acquire=fixture_acquire};
	static blk_crypto_key metadata_key;
	static userdata_key_source source;
	static uint8_t seed;
	static const char label[]="aux-userdata-resize-test";
	uint8_t raw[USERDATA_KEY_RAW_SIZE];
	dm_default_key_params params={.iv_offset=16,.dun_start=7,.sector_size=4096,.skip=true};
	gendisk*backing=blk_disk_get_by_partlabel("aux-f2fs-resize-fixture");
	if(!backing)return ENODEV;
	userdata_keys_volume_id identity={
		.gpt=true,.backing_start=backing->start_sector,.iv_offset=params.iv_offset,
		.dun_start=params.dun_start,.sector_size=params.sector_size,
	};
	strlcpy(identity.label,label,sizeof(identity.label));
	strlcpy(identity.backing,backing->name,sizeof(identity.backing));
	memcpy(identity.unique_guid,backing->partition.unique_guid,sizeof(identity.unique_guid));
	for(unsigned i=0;i<sizeof(raw);i++)raw[i]=(uint8_t)(i+2);
	int error=blk_crypto_init_key(&metadata_key,raw,sizeof(raw),BLK_CRYPTO_KEY_TYPE_RAW,
		BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096);
	explicit_bzero(raw,sizeof(raw));
	if(!error)error=userdata_key_source_init(&source,&ops,&seed);
	dm_target target;
	if(!error)error=dm_target_default_key(&target,0,backing->capacity,backing,0,&params,&metadata_key);
	if(error){blk_disk_put(backing);return error;}
	gendisk*mapped;
	if((error=dm_create(label,NULL,&target,1,false,&mapped))){
		dm_target_destroy(&target);
		return error;
	}
	optical_super super={.disk=mapped};
	error=userdata_keys_bind_volume(&super,&identity,&source);
	if(error)dm_remove(mapped);
	return error;
}

REGISTER_DRIVER_SELFTEST(userdata_resize_fixture,"userdata-resize-fixture",
	"Synthetic userdata default-key and fscrypt setup",fixture_map,SELFTEST_EXPLICIT);
