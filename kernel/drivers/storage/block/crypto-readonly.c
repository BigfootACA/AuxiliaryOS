/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"block-partition-private.h"
#include"block-registry-private.h"
#include<kernel/storage/crypto-readonly.h>
#include<kernel/crypt/crypto.h>
#include<kernel/core/log.h>
#include<kernel/fs/buffer.h>
#include<kernel/task/workqueue.h>
#include<stdlib.h>
#include<string.h>

static const blk_crypto_key*find_fbe_key(const blk_crypto_readonly*v,const blk_crypto_key*key){
	if(!v||!key)return NULL;
	for(unsigned i=0;i<v->fbe_count;i++)
		if(v->fbe_slots[i]&&&v->fbe_keys[i]==key)return &v->fbe_keys[i];
	return NULL;
}

/* A per-file FBE read is IV_INO_LBLK_64: the DUN carries the inode in its high
 * word and must leave every word above the first pair zero. */
static bool valid_fbe_dun(const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]){
	if(!(dun[0]>>32))return false;
	for(unsigned i=1;i<BLK_CRYPTO_DUN_ARRAY_SIZE;i++)if(dun[i])return false;
	return true;
}

/* Refusals go to the UFS firewall of the source LUN: the published disk has no policy of its own. */
static int forward_locked(blk_crypto_readonly*v,bio*b){
	bio child;
	const blk_crypto_key*key=&v->key;
	uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]={b->sector/8U};
	int r;
	if(b->op!=BIO_READ||b->crypt_keyslot||!v->started){
		log_warn("crypto view refused op=%d sector=%llu bytes=%zu",(int)b->op,(unsigned long long)b->sector,
			(size_t)b->bytes);
		r=blk_readonly_reject(v->source->parent->readonly_policy);
		return r?:EROFS;
	}
	/* A read tagged with an FBE content key goes through that key, not the
	 * metadata key; this is the inline-crypto passthrough dm-default-key does. */
	if(b->crypt_ctx){
		key=find_fbe_key(v,b->crypt_ctx->bc_key);
		if(!key||!valid_fbe_dun(b->crypt_ctx->bc_dun)){
			r=blk_readonly_refuse(v->source->parent->readonly_policy);
			return r?:EROFS;
		}
		memcpy(dun,b->crypt_ctx->bc_dun,sizeof(dun));
	}
	child=(bio){.disk=v->source,.sector=b->sector,.op=BIO_READ,.vecs=b->vecs,.vec_count=b->vec_count,.bytes=b->bytes};
	r=bio_crypt_set_ctx(&child,key,dun);
	if(!r)r=submit_bio_wait(&child);
	bio_crypt_free_ctx(&child);
	if(r)blk_readonly_refuse(v->source->parent->readonly_policy);
	return r;
}

static int submit(gendisk*disk,bio*b){
	blk_crypto_readonly*v=disk->private;
	int r;
	/* A flush has nothing to write back here, and a read that is not whole 4 KiB data units (a file system
	 * probe of a newly published view reads 512-byte sectors) cannot be decrypted: neither may stop the
	 * shared read-only firewall, which would end all UFS I/O. Any other non-read is a write: refused alone. */
	if(b->op==BIO_FLUSH&&!b->bytes){
		bio_endio(b,0);
		return 0;
	}
	if(b->op==BIO_READ&&!b->crypt_keyslot&&(!b->bytes||b->sector%8U||b->bytes%4096U)){
		bio_endio(b,EINVAL);
		return 0;
	}
	(void)mutex_lock_uninterruptible(&v->io_lock);
	/* Whoever kept the view open past its end did nothing wrong: the source and its firewall stay out of it. */
	r=v->revoked?ENODEV:forward_locked(v,b);
	mutex_unlock(&v->io_lock);
	bio_endio(b,r);
	return 0;
}

static void put_holder(blk_crypto_readonly*v){
	if(!__atomic_sub_fetch(&v->holders,1,__ATOMIC_ACQ_REL))(void)queue_work(system_wq,&v->free_work);
}

/* Follows the last close of either disk; only once the disk was revoked does it end that disk's hold on the view. */
static void release(gendisk*disk){
	bool gone;
	uintn_t flags=spinlock_lock_irqsave(&disk->lifetime_lock);
	gone=disk->retry_active;
	/* A request that outlives its opener brings the release again when it ends. */
	if(gone&&disk->in_flight)gone=disk->retry_active=false;
	spinlock_unlock_irqrestore(&disk->lifetime_lock,flags);
	if(gone)put_holder(disk->private);
}

static int lower_disk(gendisk*disk,unsigned index,gendisk**lower){
	blk_crypto_readonly*v=disk->private;
	if(index)return ENOENT;
	return (*lower=blk_disk_get(v->source))?0:ENODEV;
}

static const block_device_operations ops={.submit=submit,.release=release,.lower=lower_disk};

/* The keyless rest of a view nobody has open any more. */
static void free_workfn(work_struct*work){
	blk_crypto_readonly*v=container_of_work(work,blk_crypto_readonly,free_work);
	int r=0;
	if(v->published.registry_registered){
		/* An open that is being refused can still hold the device node for a moment. */
		for(unsigned i=0;i<50U;i++){
			if((r=del_disk(&v->published))!=EBUSY)break;
			task_msleep(20);
		}
		if(r){
			log_error("revoked view %s stays registered without its keys: %s",v->published.name,strerror(r));
			return;
		}
	}
	(void)flush_work(&v->published.deferred_release);
	(void)flush_work(&v->disk.deferred_release);
	(void)flush_work(&v->queue.work);
	(void)flush_work(&v->queue.progress_work);
	(void)flush_work(&v->queue.complete_work);
	(void)blk_crypto_profile_destroy(&v->passthrough_profile);
	crypto_memzero(v,sizeof(*v));
	free(v);
}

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
	/* The view's own queue exposes the source's inline-crypto capabilities so
	 * f2fs can set FBE content contexts on reads routed through it. */
	if((r=blk_crypto_profile_init(&v->passthrough_profile,0))){
		crypto_memzero(&v->key,sizeof(v->key));return r;
	}
	blk_crypto_update_capabilities(&v->passthrough_profile,source->queue->crypto_profile);
	v->source=source;
	mutex_init(&v->io_lock,"crypto-readonly");
	v->holders=1;
	INIT_WORK(&v->free_work,free_workfn);
	blk_queue_init(&v->queue);
	v->queue.crypto_profile=&v->passthrough_profile;
	d=&v->disk;
	strlcpy(d->name,"crypto-readonly",sizeof(d->name));
	d->capacity=source->capacity/8U*8U,d->logical_block_size=4096;
	d->read_only=true,d->hardware_read_only=true,d->no_partition_scan=true;
	d->readonly_policy=source->parent->readonly_policy;
	d->queue=&v->queue,d->ops=&ops,d->private=v,d->release_last=true;
	if((r=blk_prepare_disk(d))){
		(void)blk_crypto_profile_destroy(&v->passthrough_profile);
		crypto_memzero(v,sizeof(*v));
	}
	return r;
}

int blk_crypto_readonly_start(blk_crypto_readonly*v){
	int r;
	if(!v||!v->source||v->attempted)return EINVAL;
	v->attempted=true;
	r=blk_crypto_get_fresh_keyslot(v->source->queue->crypto_profile,&v->key,&v->slot);
	if(!r){v->started=true;v->disk.registered=true;}
	return r;
}

int blk_crypto_readonly_init_fbe_key(blk_crypto_readonly*v,const uint8_t*key,size_t size,
	unsigned*index_out,const blk_crypto_key**key_out){
	unsigned idx;
	int r;
	if(!v||!v->started||!v->source||!key||!index_out||!key_out||size!=100U)return EINVAL;
	if(v->fbe_count>=BLK_CRYPTO_READONLY_MAX_FBE_KEYS)return ENOSPC;
	idx=v->fbe_count;
	r=blk_crypto_init_key(&v->fbe_keys[idx],key,size,BLK_CRYPTO_KEY_TYPE_HW_WRAPPED,BLK_ENCRYPTION_MODE_AES_256_XTS,8,4096);
	if(r)return r;
	if(!blk_crypto_config_supported(v->source->queue->crypto_profile,&v->fbe_keys[idx].crypto_cfg)){
		crypto_memzero(&v->fbe_keys[idx],sizeof(v->fbe_keys[idx]));
		return ENOTSUP;
	}
	v->fbe_count++;
	*index_out=idx;
	*key_out=&v->fbe_keys[idx];
	return 0;
}

int blk_crypto_readonly_start_fbe_key(blk_crypto_readonly*v,unsigned index){
	if(!v||!v->started||!v->source||index>=v->fbe_count||v->fbe_attempted[index])return EINVAL;
	v->fbe_attempted[index]=true;
	return blk_crypto_get_keyslot(v->source->queue->crypto_profile,&v->fbe_keys[index],&v->fbe_slots[index]);
}

/*
 * The filesystem already holds v->disk, and add_disk() starts a disk's use
 * counts over, so a disk of its own is registered. It carries no policy: the
 * block core would refuse even the flush a new disk gets, and submit() decides
 * for every request.
 */
int blk_crypto_readonly_publish(blk_crypto_readonly*v,const char*name){
	gendisk*d;
	if(!v||!v->started||!name)return EINVAL;
	d=&v->published;
	if(d->registry_registered)return EALREADY;
	memzero(d,sizeof(*d));
	strlcpy(d->name,name,sizeof(d->name));
	d->dev=blk_alloc_extended_dev();
	d->capacity=v->disk.capacity,d->logical_block_size=v->disk.logical_block_size;
	d->read_only=true,d->hardware_read_only=true,d->no_partition_scan=true;
	d->queue=&v->queue,d->ops=&ops,d->private=v,d->release_last=true;
	return add_disk(d);
}

/* No new user from here on, and no cached block for the old ones. Whether there are any. */
static bool close_disk(blk_crypto_readonly*v,gendisk*d){
	bool busy;
	uintn_t flags=spinlock_lock_irqsave(&d->lifetime_lock);
	busy=d->openers||d->in_flight;
	d->removing=d->removal_pending=true;
	/* The release that ends this hold comes once; a disk nobody has gets none. */
	if(busy)__atomic_add_fetch(&v->holders,1,__ATOMIC_ACQ_REL);
	else d->retry_active=true;
	spinlock_unlock_irqrestore(&d->lifetime_lock,flags);
	return busy;
}

int blk_crypto_readonly_destroy(blk_crypto_readonly*v){
	bool first,held=false;
	if(!v||!v->source)return EINVAL;
	(void)mutex_lock_uninterruptible(&v->io_lock);
	first=!v->revoked;
	v->revoked=true,v->started=false;
	mutex_unlock(&v->io_lock);
	if(first){
		(void)close_disk(v,&v->disk);
		if(v->published.registry_registered)held=close_disk(v,&v->published);
	}
	/* Drop every FBE slot and key first, then the metadata key. A failed
	 * eviction is reported through teardown_error; the key bytes go anyway. */
	for(unsigned rev=v->fbe_count;rev>0;rev--){
		unsigned idx=rev-1U;
		if(v->fbe_slots[idx]){blk_crypto_put_keyslot(v->fbe_slots[idx]);v->fbe_slots[idx]=NULL;}
		if(v->fbe_attempted[idx]){
			int ev=blk_crypto_evict_key(v->source->queue->crypto_profile,&v->fbe_keys[idx]);
			if(ev&&!v->teardown_error)v->teardown_error=ev;
			v->fbe_attempted[idx]=false;
		}
		crypto_memzero(&v->fbe_keys[idx],sizeof(v->fbe_keys[idx]));
	}
	v->fbe_count=0;
	if(v->slot){blk_crypto_put_keyslot(v->slot);v->slot=NULL;}
	if(v->attempted){
		int ev=blk_crypto_evict_key(v->source->queue->crypto_profile,&v->key);
		if(ev&&!v->teardown_error)v->teardown_error=ev;
	}
	v->attempted=false;
	crypto_memzero(&v->key,sizeof(v->key));
	if(held){
		/* What was read before is out of reach already; it need not stay in memory either. */
		int r=buffer_discard_disk(&v->published);
		if(r)log_debug("revoked view keeps unreachable cached blocks until it is closed: %s",strerror(r));
		blk_registry_removing(&v->published);
	}
	return v->teardown_error;
}

void blk_crypto_readonly_free(blk_crypto_readonly*v){
	if(v)put_holder(v);
}
