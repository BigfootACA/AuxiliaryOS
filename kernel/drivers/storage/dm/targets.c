/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Device mapper targets: linear (a run of another block device), zero
 * (reads zeroes, discards writes), and default-key metadata encryption.
 */

#include<errno.h>
#include<defines.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/crypt/crypto.h>
#include<kernel/storage/block.h>
#include<kernel/storage/device-mapper.h>
#include"dm-internal.h"

#ifdef CONFIG_FULL_SELFTEST
static unsigned dm_test_keys_created,dm_test_keys_freed,dm_test_keys_zeroed;

void dm_default_key_test_key_created(void){
	dm_test_keys_created++;
}

void dm_default_key_test_key_stats(unsigned*created,unsigned*freed,unsigned*zeroed){
	if(created)*created=dm_test_keys_created;
	if(freed)*freed=dm_test_keys_freed;
	if(zeroed)*zeroed=dm_test_keys_zeroed;
}

void dm_default_key_test_key_stats_reset(void){
	dm_test_keys_created=dm_test_keys_freed=dm_test_keys_zeroed=0;
}
#endif

void dm_default_key_key_free(blk_crypto_key**key){
	if(!key||!*key)return;
	crypto_memzero(*key,sizeof(**key));
	free(*key);
	*key=NULL;
#ifdef CONFIG_FULL_SELFTEST
	dm_test_keys_freed++;
	dm_test_keys_zeroed++;
#endif
}

static int dm_skip_software_io(dm_target*target,bio*parent,sector_t sector,
	void*data,size_t bytes,size_t bio_offset,uint32_t flags,void*owner);
static int dm_submit_child(
	dm_target*target,bio*parent,bio_op op,sector_t sector,void*data,size_t bytes,
	const bio_crypt_ctx*source,size_t advance,uint32_t crypt_flags,void*owner
);
static int dm_default_key_dun(const dm_target*target,sector_t sector,uint64_t*dun);

static int dm_default_key_hardware_io(
	dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes
){
	bio_crypt_ctx context={.bc_key=target->crypto_key};
	int r;
	if(unlikely(!target->crypto_profile||!target->crypto_key))return ENODEV;
	if(!target->default_key.wrapped_key&&
		unlikely(!blk_crypto_keyslot_matches(target->crypto_keyslot,target->crypto_profile,
			target->crypto_key)))return ENODEV;
	if((r=dm_default_key_dun(target,sector,&context.bc_dun[0]))!=0)return r;
	return dm_submit_child(target,parent,parent->op,sector,data,bytes,&context,0,0,NULL);
}

static int dm_submit_child(
	dm_target*target,bio*parent,bio_op op,sector_t sector,void*data,size_t bytes,
	const bio_crypt_ctx*source,size_t advance,uint32_t crypt_flags,void*owner
){
	bio_vec vec={.data=data,.len=bytes};
	bio_crypt_ctx context;
	bio child={
		.disk=target?target->device:NULL,
		.sector=0,
		.op=op,
		.vecs=&vec,
		.vec_count=1,
		.bytes=bytes,
		.crypt_flags=crypt_flags,
		.holder=parent?parent->holder:NULL,
		.raw_write_unprotected=parent&&parent->raw_write_unprotected,
		.crypt_default_key_owner=owner,
	};
	sector_t physical;
	int r;
	if(unlikely(!target||!parent||!target->device||!data||!bytes))RET(EINVAL);
	if(unlikely(target->offset>UINT64_MAX-sector))return EOVERFLOW;
	physical=target->offset+sector;
	if(source){
		context=*source;
		if(unlikely((r=bio_crypt_ctx_advance(&context,advance))!=0))return r;
		child.crypt_ctx=&context;
	}
	child.sector=physical;
	return submit_bio_wait(&child);
}

static int linear_io(dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes,size_t bio_offset){
	if(unlikely(!parent||(parent->op!=BIO_READ&&parent->op!=BIO_WRITE)))return EINVAL;
	if(parent->crypt_ctx&&(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED)&&
		!target->device->queue->crypto_passthrough&&!target->device->queue->crypto_profile)
		return dm_skip_software_io(target,parent,sector,data,bytes,bio_offset,
			parent->crypt_flags,parent->crypt_default_key_owner);
	return dm_submit_child(target,parent,parent->op,sector,data,bytes,parent->crypt_ctx,
		bio_offset,parent->crypt_flags,parent->crypt_default_key_owner);
}

static int linear_flush(dm_target*target){
	return blk_flush(target->device);
}

static bool linear_flush_supported(dm_target*target){
	return target->device&&blk_flush_supported(target->device);
}

static int linear_release(dm_target*target){
	if(target->device)blk_disk_put(target->device);
	target->device=NULL;
	return 0;
}

const dm_target_type dm_linear_target={
	.name="linear",
	.io=linear_io,
	.flush=linear_flush,
	.flush_supported=linear_flush_supported,
	.release=linear_release,
};

static int zero_io(dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes,size_t bio_offset){
	(void)target,(void)sector,(void)bio_offset;
	if(parent&&(parent->crypt_ctx||parent->crypt_flags))return ENOTSUP;
	if(unlikely(!parent))return EINVAL;
	if(parent->op==BIO_READ)memset(data,0,bytes);
	return parent->op==BIO_READ||parent->op==BIO_WRITE?0:EINVAL;
}

static bool zero_flush_supported(dm_target*target){
	(void)target;
	return true;
}

const dm_target_type dm_zero_target={
	.name="zero",
	.io=zero_io,
	.flush_supported=zero_flush_supported,
};

static bool dm_power_of_two(unsigned value){
	return value&&!(value&(value-1U));
}

static bool dm_default_key_sector_size(unsigned value){
	return value==512U||value==1024U||value==2048U||value==4096U;
}

static bool dm_default_key_type_valid(const dm_default_key_params*params,const blk_crypto_key*key){
	const blk_crypto_config*config;
	if(!params||!key)return false;
	if(!dm_default_key_sector_size(params->sector_size))return false;
	config=&key->crypto_cfg;
	if(config->crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||
		config->data_unit_size!=params->sector_size||!config->dun_bytes||config->dun_bytes>16||
		!dm_power_of_two(config->data_unit_size))return false;
	if(params->wrapped_key){
		return config->key_type==BLK_CRYPTO_KEY_TYPE_HW_WRAPPED&&
			key->size>=32&&key->size<=BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE;
	}
	return config->key_type==BLK_CRYPTO_KEY_TYPE_RAW&&key->size==BLK_CRYPTO_MAX_RAW_KEY_SIZE;
}

static int dm_default_key_dun(const dm_target*target,sector_t sector,uint64_t*dun){
	const dm_default_key_params*params;
	uint64_t sectors,unit;
	if(unlikely(!target||!dun))RET(EINVAL);
	params=&target->default_key;
	if(unlikely(!params->sector_size||params->sector_size%BLOCK_SECTOR_SIZE))return EINVAL;
	if(unlikely(sector>UINT64_MAX-params->iv_offset))return ERANGE;
	sectors=params->iv_offset+sector;
	unit=params->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(sectors%unit))return EINVAL;
	sectors/=unit;
	if(unlikely(params->dun_start>UINT64_MAX-sectors))return ERANGE;
	*dun=params->dun_start+sectors;
	if(target->crypto_key->crypto_cfg.dun_bytes<sizeof(uint64_t)&&
		(*dun>>(target->crypto_key->crypto_cfg.dun_bytes*8U)))return ERANGE;
	return 0;
}

static void dm_default_key_iv(uint8_t iv[BLK_CRYPTO_MAX_IV_SIZE],uint64_t dun){
	memzero(iv,BLK_CRYPTO_MAX_IV_SIZE);
	for(unsigned index=0;index<sizeof(dun);index++)iv[index]=(uint8_t)(dun>>(index*8U));
}

static int dm_default_key_software_crypt(
	const dm_target*target,void*data,size_t bytes,sector_t sector,bool encrypt
){
	const blk_crypto_key*key=target->crypto_key;
	unsigned unit=target->default_key.sector_size;
	uint64_t dun;
	int r;
	if(unlikely((r=dm_default_key_dun(target,sector,&dun))!=0))return r;
	for(size_t offset=0;offset<bytes;offset+=unit){
		uint8_t iv[BLK_CRYPTO_MAX_IV_SIZE];
		crypto_request request={
			.algorithm=CRYPTO_ALGORITHM_AES_XTS,
			.encrypt=encrypt,
			.key=key->bytes,
			.key_length=key->size,
			.iv=iv,
			.iv_length=CRYPTO_AES_BLOCK_SIZE,
			.src=(uint8_t*)data+offset,
			.dst=(uint8_t*)data+offset,
			.length=unit,
		};
		if(unlikely(offset/unit>UINT64_MAX-dun))return ERANGE;
		dm_default_key_iv(iv,dun+offset/unit);
		r=crypto_submit_provider("software-aes",&request);
		crypto_memzero(iv,sizeof(iv));
		if(r)return r;
	}
	return 0;
}

static int dm_default_key_software_io(
	dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes
){
	uint8_t*buffer;
	int r;
	if(unlikely(!parent||!data||!bytes))RET(EINVAL);
	if(unlikely(sector%(target->default_key.sector_size/BLOCK_SECTOR_SIZE)||
		bytes%target->default_key.sector_size))return EINVAL;
	if(unlikely(sector>target->length||bytes/BLOCK_SECTOR_SIZE>target->length-sector))return EIO;
	if(unlikely(target->offset>UINT64_MAX-sector))return EOVERFLOW;
	if(unlikely(!(buffer=malloc(bytes))))return ENOMEM;
	if(parent->op==BIO_WRITE)memcpy(buffer,data,bytes),r=0;
	else if(parent->op==BIO_READ)r=dm_submit_child(target,parent,BIO_READ,sector,buffer,bytes,NULL,0,
		BIO_CRYPT_DEFAULT_KEY_CONSUMED,target);
	else r=EINVAL;
	if(!r)r=dm_default_key_software_crypt(target,buffer,bytes,sector,parent->op==BIO_WRITE);
	if(!r&&parent->op==BIO_READ)memcpy(data,buffer,bytes);
	else if(!r&&parent->op==BIO_WRITE)r=dm_submit_child(target,parent,BIO_WRITE,sector,buffer,bytes,NULL,0,
		BIO_CRYPT_DEFAULT_KEY_CONSUMED,target);
	crypto_memzero(buffer,bytes);
	free(buffer);
	return r;
}

static int dm_skip_software_io(dm_target*target,bio*parent,sector_t sector,
	void*data,size_t bytes,size_t bio_offset,uint32_t flags,void*owner){
	bio_crypt_ctx context=*parent->crypt_ctx;
	const blk_crypto_key*key=context.bc_key;
	unsigned unit=key->crypto_cfg.data_unit_size;
	uint8_t*buffer;
	int r;
	if(key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_RAW||key->size!=BLK_CRYPTO_MAX_RAW_KEY_SIZE||
		key->crypto_cfg.crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||!unit||bytes%unit)return ENOTSUP;
	if((r=bio_crypt_ctx_advance(&context,bio_offset))!=0)return r;
	if(!(buffer=malloc(bytes)))return ENOMEM;
	if(parent->op==BIO_WRITE)memcpy(buffer,data,bytes),r=0;
	else r=dm_submit_child(target,parent,BIO_READ,sector,buffer,bytes,NULL,0,flags,owner);
	for(size_t offset=0;!r&&offset<bytes;offset+=unit){
		uint8_t iv[CRYPTO_AES_BLOCK_SIZE];
		crypto_request request={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=parent->op==BIO_WRITE,
			.key=key->bytes,.key_length=key->size,.iv=iv,.iv_length=sizeof(iv),
			.src=buffer+offset,.dst=buffer+offset,.length=unit};
		for(unsigned index=0;index<sizeof(iv);index++)
			iv[index]=(uint8_t)(context.bc_dun[index/8]>>((index%8)*8));
		r=crypto_submit_provider("software-aes",&request);
		crypto_memzero(iv,sizeof(iv));
		if(!r&&offset+unit<bytes)r=bio_crypt_ctx_advance(&context,unit);
	}
	if(!r&&parent->op==BIO_READ)memcpy(data,buffer,bytes);
	else if(!r)r=dm_submit_child(target,parent,BIO_WRITE,sector,buffer,bytes,NULL,0,flags,owner);
	crypto_memzero(buffer,bytes);
	free(buffer);
	return r;
}

int dm_default_key_check_length(const dm_target*target,sector_t length){
	uint64_t dun,ratio;
	if(!target||!target->device||!target->crypto_key||!length)return EINVAL;
	ratio=target->default_key.sector_size/BLOCK_SECTOR_SIZE;
	if(!ratio||length%ratio)return EINVAL;
	if(target->offset>target->device->capacity||length>target->device->capacity-target->offset)return ERANGE;
	return dm_default_key_dun(target,length-ratio,&dun);
}

static int dm_default_key_skip_io(
	dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes,size_t bio_offset
){
	bio_crypt_ctx context;
	uint32_t flags;
	int r;
	if(unlikely(!target->default_key.skip))return EEXIST;
	if(unlikely(!parent->crypt_ctx))return EINVAL;
	if(unlikely(!bio_crypt_fscrypt_inode(parent)))return EINVAL;
	if(unlikely(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED&&
		parent->crypt_default_key_owner!=target))return EEXIST;
	if(unlikely(!(parent->crypt_flags&BIO_CRYPT_SKIP_DEFAULT_KEY)&&
		!(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED)))return EEXIST;
	if(unlikely(bio_crypt_ctx_advance(parent->crypt_ctx,0)!=0))return EINVAL;
	if(!target->device->queue->crypto_passthrough&&!target->device->queue->crypto_profile)
		r=dm_skip_software_io(target,parent,sector,data,bytes,bio_offset,
			BIO_CRYPT_DEFAULT_KEY_CONSUMED,target);
	else{
		context=*parent->crypt_ctx;
		flags=(parent->crypt_flags|BIO_CRYPT_DEFAULT_KEY_CONSUMED)&~BIO_CRYPT_SKIP_DEFAULT_KEY;
		r=dm_submit_child(target,parent,parent->op,sector,data,bytes,&context,bio_offset,flags,target);
	}
	if(!r){
		parent->crypt_flags=(parent->crypt_flags|BIO_CRYPT_DEFAULT_KEY_CONSUMED)&
			~BIO_CRYPT_SKIP_DEFAULT_KEY;
		parent->crypt_default_key_owner=target;
	}
	return r;
}

static int default_key_io(dm_target*target,bio*parent,sector_t sector,void*data,size_t bytes,size_t bio_offset){
	if(unlikely(!target||!parent||!data||!bytes))return EINVAL;
	if(unlikely(parent->op!=BIO_READ&&parent->op!=BIO_WRITE))return EINVAL;
	if(unlikely(sector%(target->block_size/BLOCK_SECTOR_SIZE)||bytes%target->block_size))return EINVAL;
	if(unlikely(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED&&
		parent->crypt_default_key_owner!=target))return EEXIST;
	if(parent->crypt_ctx){
		if(!(parent->crypt_flags&BIO_CRYPT_SKIP_DEFAULT_KEY)&&
			(!(parent->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED)||
				parent->crypt_default_key_owner!=target))return EEXIST;
		return dm_default_key_skip_io(target,parent,sector,data,bytes,bio_offset);
	}
	if(unlikely(parent->crypt_flags&BIO_CRYPT_RAW_VIEW))
		return dm_submit_child(target,parent,parent->op,sector,data,bytes,NULL,0,
			BIO_CRYPT_RAW_VIEW,NULL);
	if(unlikely(parent->crypt_flags&BIO_CRYPT_SKIP_DEFAULT_KEY))return EINVAL;
	if(target->crypto_profile)return dm_default_key_hardware_io(target,parent,sector,data,bytes);
	return dm_default_key_software_io(target,parent,sector,data,bytes);
}

static int default_key_flush(dm_target*target){
	return blk_flush(target->device);
}

static bool default_key_flush_supported(dm_target*target){
	return target->device&&blk_flush_supported(target->device);
}

static int default_key_evict(dm_target*target){
	if(!target->crypto_profile||!target->crypto_key||!target->default_key.wrapped_key)return 0;
	return blk_crypto_evict_key_sync(target->crypto_profile,target->crypto_key);
}

static int default_key_prepare_release(dm_target*target){
	return default_key_evict(target);
}

static int default_key_release(dm_target*target){
	blk_crypto_keyslot*slot=target->crypto_keyslot;
	if(slot){
		blk_crypto_put_keyslot(slot);
		if(blk_crypto_evict_key(target->crypto_profile,target->crypto_key)&&
			target->owned_crypto_key&&
			!blk_crypto_keyslot_take_ownership(slot,target->owned_crypto_key))
			target->owned_crypto_key=NULL;
	}
	target->crypto_keyslot=NULL;
	if(target->device)blk_disk_put(target->device);
	target->device=NULL;
#ifdef CONFIG_FULL_SELFTEST
	if(target->owned_crypto_key&&!target->default_key.wrapped_key)
		blk_crypto_test_note_zeroized();
#endif
	dm_default_key_key_free(&target->owned_crypto_key);
	target->crypto_key=NULL;
	target->crypto_profile=NULL;
	return 0;
}

int dm_target_default_key_transfer(dm_target*target,dm_default_key_binding*binding){
	if(!target||!binding)return EINVAL;
	binding->key=target->crypto_key;
	binding->owned_key=target->owned_crypto_key;
	target->owned_crypto_key=NULL;
	target->crypto_key=NULL;
	target->crypto_profile=NULL;
	if(target->device)blk_disk_put(target->device);
	target->device=NULL;
	return 0;
}

const dm_target_type dm_default_key_target={
	.name="default-key",
	.io=default_key_io,
	.flush=default_key_flush,
	.flush_supported=default_key_flush_supported,
	.prepare_release=default_key_prepare_release,
	.release=default_key_release,
};

int dm_target_linear(dm_target*target,sector_t start,sector_t length,gendisk*device,sector_t offset){
	if(!target||!device||!length)return EINVAL;
	if(offset>device->capacity||length>device->capacity-offset)return ERANGE;
	*target=(dm_target){
		.start=start,
		.length=length,
		.type=&dm_linear_target,
		.device=device,
		.offset=offset,
	};
	return 0;
}

void dm_target_zero(dm_target*target,sector_t start,sector_t length){
	if(!target)return;
	*target=(dm_target){
		.start=start,
		.length=length,
		.type=&dm_zero_target,
	};
}

int dm_target_default_key(dm_target*target,sector_t start,sector_t length,
	gendisk*device,sector_t offset,const dm_default_key_params*params,
	const blk_crypto_key*key){
	uint64_t ratio;
	dm_target candidate;
	bio_crypt_ctx context={.bc_key=key};
	int r;
	if(unlikely(!target||!device||!device->queue||!params||!key||!length))return EINVAL;
	if(unlikely(offset>device->capacity||length>device->capacity-offset))return ERANGE;
	if(unlikely(!dm_default_key_type_valid(params,key)))return EINVAL;
	if(unlikely(device->logical_block_size&&
		params->sector_size%device->logical_block_size))return ENOTSUP;
	if(unlikely(bio_crypt_ctx_advance(&context,0)!=0))return EINVAL;
	ratio=params->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(!ratio||params->iv_offset%ratio||start%ratio||length%ratio||offset%ratio))return EINVAL;
	candidate=(dm_target){
		.start=start,
		.length=length,
		.type=&dm_default_key_target,
		.device=device,
		.offset=offset,
		.block_size=params->sector_size,
		.crypto_key=key,
		.default_key=*params,
	};
	if((r=dm_default_key_check_length(&candidate,length))!=0)return r;
	if(params->wrapped_key){
		blk_crypto_key*owned;
		if(dm_disk_is_default_key(device))return EEXIST;
		if(unlikely(!device->queue->crypto_profile))return ENOTSUP;
		if(!blk_crypto_config_supported(device->queue->crypto_profile,&key->crypto_cfg))return ENOTSUP;
		if(unlikely(!(owned=malloc(sizeof(*owned)))))return ENOMEM;
		*owned=*key;
		dm_default_key_test_key_created();
		candidate.crypto_key=owned;
		candidate.owned_crypto_key=owned;
		candidate.crypto_profile=device->queue->crypto_profile;
	}else if(device->queue->crypto_profile){
		candidate.crypto_profile=device->queue->crypto_profile;
		r=blk_crypto_get_keyslot(candidate.crypto_profile,key,&candidate.crypto_keyslot);
		if(r)return r;
		if(!candidate.crypto_keyslot)return ENOTSUP;
	}
	*target=candidate;
	return 0;
}
