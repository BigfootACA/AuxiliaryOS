/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/storage/crypto-readonly.h>
#include<kernel/crypt/crypto.h>

static int submit(gendisk*disk,bio*b){
	blk_crypto_readonly*v=disk->private;
	bio child;
	uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]={b->sector/8U};
	int r;
	if(b->op!=BIO_READ||b->crypt_ctx||b->crypt_keyslot||!v->started||b->sector%8U||b->bytes%4096U){
		r=blk_readonly_refuse(v->disk.readonly_policy);
		bio_endio(b,r?:EROFS);
		return 0;
	}
	child=(bio){.disk=v->source,.sector=b->sector,.op=BIO_READ,.vecs=b->vecs,.vec_count=b->vec_count,.bytes=b->bytes};
	r=bio_crypt_set_ctx(&child,&v->key,dun);
	if(!r)r=submit_bio_wait(&child);
	bio_crypt_free_ctx(&child);
	if(r)blk_readonly_refuse(v->disk.readonly_policy);
	bio_endio(b,r);
	return 0;
}

static const block_device_operations ops={.submit=submit};

int blk_crypto_readonly_init(blk_crypto_readonly*v,gendisk*source,const uint8_t*key,size_t size){
	gendisk*d;
	int r;
	if(!v||!source||!source->parent||!source->queue||!source->queue->crypto_profile||
		!source->parent->readonly_policy||!source->parent->readonly_policy->enabled||
		!source->logical_block_size||source->logical_block_size>4096U||4096U%source->logical_block_size||
		source->start_sector%8U||source->capacity<16U||source->capacity>UINT64_MAX/512U||size!=100U)return EINVAL;
	memzero(v,sizeof(*v));
	if((r=blk_crypto_init_key(&v->key,key,size,BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096)))return r;
	if(!blk_crypto_config_supported(source->queue->crypto_profile,&v->key.crypto_cfg)){
		crypto_memzero(&v->key,sizeof(v->key));return ENOTSUP;
	}
	v->source=source;
	blk_queue_init(&v->queue);
	d=&v->disk;
	d->capacity=source->capacity/8U*8U,d->logical_block_size=4096;
	d->read_only=true,d->hardware_read_only=true,d->no_partition_scan=true;
	d->readonly_policy=source->parent->readonly_policy;
	d->queue=&v->queue,d->ops=&ops,d->private=v;
	spinlock_init(&d->lifetime_lock);spinlock_init(&d->claim_lock);
	mutex_init(&d->raw_io_lock,"crypto-readonly");
	completion_init(&d->probe_idle,"crypto-readonly-idle");
	return 0;
}

int blk_crypto_readonly_start(blk_crypto_readonly*v){
	int r;
	if(!v||!v->source||v->attempted)return EINVAL;
	v->attempted=true;
	r=blk_crypto_get_fresh_keyslot(v->source->queue->crypto_profile,&v->key,&v->slot);
	if(!r){v->started=true;v->disk.registered=true;}
	return r;
}

int blk_crypto_readonly_destroy(blk_crypto_readonly*v){
	int r=0;
	if(!v||!v->source)return EINVAL;
	spinlock_lock(&v->disk.lifetime_lock);
	if(v->disk.in_flight||v->disk.openers||v->disk.shared_claim_count)r=EBUSY;
	else v->disk.removing=true,v->disk.registered=false;
	spinlock_unlock(&v->disk.lifetime_lock);
	if(r)return r;
	v->started=false;
	if(v->slot){blk_crypto_put_keyslot(v->slot);v->slot=NULL;}
	if(v->attempted)v->teardown_error=blk_crypto_evict_key(v->source->queue->crypto_profile,&v->key);
	v->attempted=false;
	crypto_memzero(&v->key,sizeof(v->key));
	return v->teardown_error;
}
