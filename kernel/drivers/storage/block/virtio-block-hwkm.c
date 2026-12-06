/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Test-only software HWKM for virtio-blk. The wrapped-key format is a
 * fixed test KEK, not a hardware KeyMint derivation.
 */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/crypt/crypto.h>
#include<kernel/storage/block.h>
#include"virtio-block-private.h"

#define VBLK_HWKM_SLOTS 2U
#define VBLK_HWKM_WRAPPED_SIZE 100U
#define VBLK_HWKM_RAW_SIZE 64U
#define VBLK_HWKM_IV_SIZE 12U
#define VBLK_HWKM_TAG_SIZE 16U
#define VBLK_HWKM_AAD_SIZE 8U

typedef struct vblk_hwkm{
	blk_crypto_profile profile;
	uint8_t slot_keys[VBLK_HWKM_SLOTS][VBLK_HWKM_RAW_SIZE];
	bool slot_valid[VBLK_HWKM_SLOTS];
	unsigned programs,duplicates,evicts;
	int evict_error;
}vblk_hwkm;

static const uint8_t vblk_hwkm_magic[VBLK_HWKM_AAD_SIZE]={
	'A','U','X','H','W','K','M','1'
};
static const uint8_t vblk_hwkm_kek[32]={
	0x17,0xe5,0xfe,0xab,0x89,0x49,0xbf,0x16,0xa0,0xee,0x46,0x20,0x3c,0x3a,0x10,0x8f,
	0x4a,0x98,0x44,0x32,0xd0,0xe9,0xac,0x63,0x58,0x01,0x1b,0x3e,0x71,0xa1,0x20,0xb9
};

static int vblk_hwkm_program(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot);

static vblk_hwkm*vblk_hwkm_of(request_queue*queue){
	blk_crypto_profile*profile=queue?queue->crypto_profile:NULL;
	if(!profile||profile->ll_ops.keyslot_program!=vblk_hwkm_program)return NULL;
	return profile->private;
}

static int vblk_hwkm_program(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	vblk_hwkm*hwkm=profile?profile->private:NULL;
	crypto_request request;
	int r;
	if(!hwkm||slot>=VBLK_HWKM_SLOTS)return EINVAL;
	hwkm->programs++;
	if(!key||key->size!=VBLK_HWKM_WRAPPED_SIZE||
		key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED||
		key->crypto_cfg.crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||
		key->crypto_cfg.data_unit_size!=4096||key->crypto_cfg.dun_bytes!=8)return EINVAL;
	if(hwkm->slot_valid[slot]){
		hwkm->duplicates++;
		return EBUSY;
	}
	if(memcmp(key->bytes,vblk_hwkm_magic,sizeof(vblk_hwkm_magic)))return EKEYREJECTED;
	request=(crypto_request){
		.algorithm=CRYPTO_ALGORITHM_AES_GCM,
		.encrypt=false,
		.key=vblk_hwkm_kek,
		.key_length=sizeof(vblk_hwkm_kek),
		.iv=(uint8_t*)key->bytes+VBLK_HWKM_AAD_SIZE,
		.iv_length=VBLK_HWKM_IV_SIZE,
		.src=key->bytes+VBLK_HWKM_AAD_SIZE+VBLK_HWKM_IV_SIZE,
		.dst=hwkm->slot_keys[slot],
		.length=VBLK_HWKM_RAW_SIZE,
		.associated_data=vblk_hwkm_magic,
		.associated_data_length=sizeof(vblk_hwkm_magic),
		.tag=(uint8_t*)key->bytes+VBLK_HWKM_WRAPPED_SIZE-VBLK_HWKM_TAG_SIZE,
		.tag_length=VBLK_HWKM_TAG_SIZE,
	};
	r=crypto_submit_provider("software-aes",&request);
	if(r){
		crypto_memzero(hwkm->slot_keys[slot],sizeof(hwkm->slot_keys[slot]));
		return EKEYREJECTED;
	}
	hwkm->slot_valid[slot]=true;
	return 0;
}

static int vblk_hwkm_evict(blk_crypto_profile*profile,const blk_crypto_key*key,unsigned slot){
	vblk_hwkm*hwkm=profile?profile->private:NULL;
	(void)key;
	if(!hwkm||slot>=VBLK_HWKM_SLOTS)return EINVAL;
	hwkm->evicts++;
	if(hwkm->evict_error)return hwkm->evict_error;
	crypto_memzero(hwkm->slot_keys[slot],sizeof(hwkm->slot_keys[slot]));
	hwkm->slot_valid[slot]=false;
	return 0;
}

static const blk_crypto_ll_ops vblk_hwkm_ops={
	.keyslot_program=vblk_hwkm_program,
	.keyslot_evict=vblk_hwkm_evict,
};

int virtio_blk_hwkm_enable(request_queue*queue){
	vblk_hwkm*hwkm;
	int r;
	if(unlikely(!queue||queue->crypto_profile))RET(EINVAL);
	if(!(hwkm=zalloc(sizeof(*hwkm))))RET(ENOMEM);
	if((r=blk_crypto_profile_init(&hwkm->profile,VBLK_HWKM_SLOTS))!=0){
		free(hwkm);
		return r;
	}
	hwkm->profile.private=hwkm;
	hwkm->profile.ll_ops=vblk_hwkm_ops;
	hwkm->profile.max_dun_bytes_supported=8;
	hwkm->profile.key_types_supported=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED;
	hwkm->profile.modes_supported[BLK_ENCRYPTION_MODE_AES_256_XTS]=4096;
	queue->crypto_profile=&hwkm->profile;
	return 0;
}

int virtio_blk_hwkm_disable(request_queue*queue){
	vblk_hwkm*hwkm=vblk_hwkm_of(queue);
	int r;
	if(!hwkm)return ENODEV;
	if((r=blk_crypto_profile_destroy(&hwkm->profile))!=0)return r;
	queue->crypto_profile=NULL;
	crypto_memzero(hwkm,sizeof(*hwkm));
	free(hwkm);
	return 0;
}

int virtio_blk_hwkm_fail_evict(request_queue*queue,int error){
	vblk_hwkm*hwkm=vblk_hwkm_of(queue);
	if(!hwkm)return ENODEV;
	hwkm->evict_error=error;
	return 0;
}

bool virtio_blk_hwkm_stats(request_queue*queue,unsigned*programs,
	unsigned*duplicates,unsigned*evicts
){
	vblk_hwkm*hwkm=vblk_hwkm_of(queue);
	if(!hwkm)return false;
	if(programs)*programs=hwkm->programs;
	if(duplicates)*duplicates=hwkm->duplicates;
	if(evicts)*evicts=hwkm->evicts;
	return true;
}

int virtio_blk_hwkm_transform(request_queue*queue,const bio*b,void*bounce,size_t bytes,bool encrypt){
	vblk_hwkm*hwkm=vblk_hwkm_of(queue);
	bio_crypt_ctx context;
	const blk_crypto_key*key;
	unsigned slot,unit;
	int r=0;
	if(!hwkm||!b||!b->crypt_ctx||!b->crypt_keyslot||!bounce||!bytes)return EINVAL;
	key=b->crypt_ctx->bc_key;
	slot=blk_crypto_keyslot_index(b->crypt_keyslot);
	unit=key?key->crypto_cfg.data_unit_size:0;
	if(slot>=VBLK_HWKM_SLOTS||!hwkm->slot_valid[slot]||!unit||bytes%unit)return EIO;
	if(key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_HW_WRAPPED||
		key->crypto_cfg.data_unit_size!=4096||key->crypto_cfg.dun_bytes>8)return ENOTSUP;
	context=*b->crypt_ctx;
	for(size_t offset=0;!r&&offset<bytes;offset+=unit){
		uint8_t iv[CRYPTO_AES_BLOCK_SIZE]={0};
		for(unsigned index=0;index<sizeof(context.bc_dun[0]);index++)
			iv[index]=(uint8_t)(context.bc_dun[0]>>(index*8U));
		crypto_request request={
			.algorithm=CRYPTO_ALGORITHM_AES_XTS,
			.encrypt=encrypt,
			.key=hwkm->slot_keys[slot],
			.key_length=sizeof(hwkm->slot_keys[slot]),
			.iv=iv,
			.iv_length=CRYPTO_AES_BLOCK_SIZE,
			.src=(uint8_t*)bounce+offset,
			.dst=(uint8_t*)bounce+offset,
			.length=unit,
		};
		r=crypto_submit_provider("software-aes",&request);
		crypto_memzero(iv,sizeof(iv));
		if(!r&&offset+unit<bytes)r=bio_crypt_ctx_advance(&context,unit);
	}
	crypto_memzero(&context,sizeof(context));
	return r;
}
