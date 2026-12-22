/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Inline encryption profile and keyslot management
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/crypt/crypto.h>
#include<kernel/storage/block.h>
#include<kernel/core/kernel.h>
#include<kernel/crypt/crypto.h>

struct blk_crypto_keyslot{
	blk_crypto_profile*profile;
	const blk_crypto_key*key;
	blk_crypto_key failed_key;
	blk_crypto_key*owned_key;
	unsigned index;
	unsigned refs;
	uint64_t last_used;
	int evict_result;
	bool programmed,poisoned,failed_key_valid,evict_on_idle;
};

#ifdef CONFIG_FULL_SELFTEST
static unsigned crypto_test_zeroized_key_count;
static void(*crypto_test_evict_wait_hook)(void);

void blk_crypto_test_set_evict_wait_hook(void(*hook)(void)){
	crypto_test_evict_wait_hook=hook;
}
#endif

static bool is_power_of_two(unsigned value){
	return value&&!(value&(value-1));
}

static unsigned order_base_2(unsigned value){
	unsigned order=0;
	while(value>1)value>>=1,order++;
	return order;
}

static void clear_keyslot(blk_crypto_keyslot*slot){
	if(!slot)return;
	if(slot->owned_key){
		crypto_memzero(slot->owned_key,sizeof(*slot->owned_key));
		free(slot->owned_key);
		slot->owned_key=NULL;
#ifdef CONFIG_FULL_SELFTEST
		crypto_test_zeroized_key_count++;
#endif
	}
	if(slot->failed_key_valid){
		crypto_memzero(&slot->failed_key,sizeof(slot->failed_key));
#ifdef CONFIG_FULL_SELFTEST
		crypto_test_zeroized_key_count++;
#endif
	}
	slot->failed_key_valid=false,slot->poisoned=false;
	slot->evict_on_idle=false,slot->evict_result=0;
	slot->key=NULL,slot->programmed=false;
}

static bool keyslot_holds_key(const blk_crypto_keyslot*slot,const blk_crypto_key*key){
	if(!slot||!key)return false;
	if(slot->key==key)return true;
	return slot->failed_key_valid&&slot->key==&slot->failed_key&&
		!memcmp(&slot->failed_key,key,sizeof(*key));
}

static void retain_failed_key(blk_crypto_keyslot*slot,const blk_crypto_key*key,bool programmed){
	if(!slot||!key)return;
	if(!slot->failed_key_valid){
		slot->failed_key=*key;
		slot->failed_key_valid=true;
	}
	slot->key=&slot->failed_key;
	slot->programmed=programmed,slot->poisoned=true;
}

static int poison_profile(blk_crypto_profile*profile,int error){
	if(!profile->poisoned){
		profile->poisoned=true;
		profile->poison_error=error?error:EIO;
	}
	complete_all(&profile->idle_slots);
	return profile->poison_error;
}

static int fail_keyslot_program(blk_crypto_profile*profile,const blk_crypto_key*key,
	blk_crypto_keyslot*slot,int error
){
	if(key->crypto_cfg.key_type==BLK_CRYPTO_KEY_TYPE_RAW){
		if(profile->ll_ops.keyslot_evict&&
			!profile->ll_ops.keyslot_evict(profile,key,slot->index))
			clear_keyslot(slot);
		else retain_failed_key(slot,key,false);
		complete(&profile->idle_slots);
		return error;
	}
	retain_failed_key(slot,key,false);
	return poison_profile(profile,error);
}

static bool key_valid(const blk_crypto_key*key){
	const blk_crypto_config*cfg;
	bool invalid;
	if(!key)return false;
	cfg=&key->crypto_cfg;
	invalid=cfg->crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||!cfg->dun_bytes||cfg->dun_bytes>16;
	invalid|=!is_power_of_two(cfg->data_unit_size)||key->data_unit_size_bits!=order_base_2(cfg->data_unit_size);
	if(invalid)return false;
	switch(cfg->key_type){
		case BLK_CRYPTO_KEY_TYPE_RAW:
			return key->size==BLK_CRYPTO_MAX_RAW_KEY_SIZE;
		case BLK_CRYPTO_KEY_TYPE_HW_WRAPPED:
			return key->size>=32&&
				key->size<=BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE;
		default:return false;
	}
}

static bool dun_fits(const blk_crypto_config*cfg,const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]){
	unsigned limbs,rem;
	if(!cfg||!dun||!cfg->dun_bytes||cfg->dun_bytes>BLK_CRYPTO_MAX_IV_SIZE)return false;
	limbs=(cfg->dun_bytes+sizeof(uint64_t)-1)/sizeof(uint64_t);
	rem=cfg->dun_bytes%sizeof(uint64_t);
	if(rem&&dun[limbs-1]>>(rem*8))return false;
	for(unsigned i=limbs;i<BLK_CRYPTO_DUN_ARRAY_SIZE;i++)
		if(dun[i])return false;
	return true;
}

static bool dun_add(uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE],uint64_t add){
	for(unsigned i=0;add&&i<BLK_CRYPTO_DUN_ARRAY_SIZE;i++){
		uint64_t old=dun[i];
		dun[i]+=add;
		add=dun[i]<old;
	}
	return add==0;
}

void blk_crypto_dun_increment(uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE],uint64_t increment){
	if(dun)(void)dun_add(dun,increment);
}

int blk_crypto_init_key(
	blk_crypto_key*key,const uint8_t*bytes,size_t size,blk_crypto_key_type type,
	blk_crypto_mode_num mode,unsigned dun_bytes,unsigned data_unit_size
){
	unsigned bits;
	if(unlikely(!key))RET(EINVAL);
	memzero(key,sizeof(*key));
	if(unlikely(!bytes||mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||!dun_bytes||dun_bytes>16||!is_power_of_two(data_unit_size)))RET(EINVAL);
	switch(type){
		case BLK_CRYPTO_KEY_TYPE_RAW:
			if(unlikely(size!=BLK_CRYPTO_MAX_RAW_KEY_SIZE))RET(EINVAL);
			break;
		case BLK_CRYPTO_KEY_TYPE_HW_WRAPPED:
			if(unlikely(size<32||size>BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE))
				RET(EINVAL);
			break;
		default:RET(EINVAL);
	}
	bits=order_base_2(data_unit_size);
	key->crypto_cfg=(blk_crypto_config){
		.crypto_mode=mode,
		.data_unit_size=data_unit_size,
		.dun_bytes=dun_bytes,
		.key_type=type,
	};
	key->data_unit_size_bits=bits,key->size=(unsigned)size;
	memcpy(key->bytes,bytes,size);
	return 0;
}

int bio_crypt_set_ctx(bio*b,const blk_crypto_key*key,const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]){
	bio_crypt_ctx*ctx;
	if(unlikely(!b||!key_valid(key)||!dun))RET(EINVAL);
	if(unlikely(b->crypt_ctx))RET(EEXIST);
	if(unlikely(!dun_fits(&key->crypto_cfg,dun)))RET(EOVERFLOW);
	if(unlikely(!(ctx=malloc(sizeof(*ctx)))))RET(ENOMEM);
	memzero(ctx,sizeof(*ctx));
	ctx->bc_key=key;
	ctx->software=false;
	memcpy(ctx->bc_dun,dun,sizeof(ctx->bc_dun));
	b->crypt_ctx=ctx;
	return 0;
}

int fscrypt_bio_set_ctx(bio*b,const void*inode,const blk_crypto_key*key,
	const uint64_t dun[BLK_CRYPTO_DUN_ARRAY_SIZE]){
	int r;
	if(unlikely(!inode))RET(EINVAL);
	if(unlikely((r=bio_crypt_set_ctx(b,key,dun))!=0))return r;
	b->crypt_ctx->fscrypt_inode=inode;
	b->crypt_flags|=BIO_CRYPT_SKIP_DEFAULT_KEY;
	return 0;
}

const void*bio_crypt_fscrypt_inode(const bio*b){
	if(unlikely(!b||!b->crypt_ctx))return NULL;
	return b->crypt_ctx->fscrypt_inode;
}

void bio_crypt_free_ctx(bio*b){
	if(unlikely(!b))return;
	if(b->crypt_ctx){
		memzero(b->crypt_ctx,sizeof(*b->crypt_ctx));
		free(b->crypt_ctx),b->crypt_ctx=NULL;
	}
	b->crypt_flags=0,b->crypt_default_key_owner=NULL;
}

int bio_crypt_clone_ctx(bio*dst,const bio*src){
	bio_crypt_ctx*ctx;
	if(unlikely(!dst||!src||dst->crypt_ctx))RET(EINVAL);
	if(src->crypt_ctx){
		if(unlikely(!(ctx=malloc(sizeof(*ctx)))))RET(ENOMEM);
		*ctx=*src->crypt_ctx,dst->crypt_ctx=ctx;
	}
	dst->crypt_flags=src->crypt_flags&~BIO_CRYPT_DEFAULT_KEY_CONSUMED;
	dst->crypt_default_key_owner=NULL;
	return 0;
}

int bio_crypt_ctx_advance(bio_crypt_ctx*ctx,size_t bytes){
	uint64_t units;
	unsigned size;
	if(unlikely(!ctx||!key_valid(ctx->bc_key)))RET(EINVAL);
	size=ctx->bc_key->crypto_cfg.data_unit_size;
	if(unlikely(bytes%size))RET(EINVAL);
	units=bytes/size;
	if(unlikely(!dun_add(ctx->bc_dun,units)||!dun_fits(&ctx->bc_key->crypto_cfg,ctx->bc_dun)))RET(EOVERFLOW);
	return 0;
}

bool bio_crypt_dun_is_contiguous(const bio_crypt_ctx*ctx,size_t bytes,const uint64_t next[BLK_CRYPTO_DUN_ARRAY_SIZE]){
	bio_crypt_ctx advanced;
	if(unlikely(!ctx||!next))return false;
	advanced=*ctx;
	return bio_crypt_ctx_advance(&advanced,bytes)==0&&
		!memcmp(advanced.bc_dun,next,sizeof(advanced.bc_dun));
}

bool blk_crypto_config_supported(const blk_crypto_profile*profile,const blk_crypto_config*cfg){
	if(unlikely(!profile||!profile->initialized||profile->destroying||!cfg))return false;
	if(unlikely(cfg->crypto_mode<=BLK_ENCRYPTION_MODE_INVALID||cfg->crypto_mode>=BLK_ENCRYPTION_MODE_MAX))return false;
	if(unlikely(!is_power_of_two(cfg->data_unit_size)||!cfg->dun_bytes))return false;
	return !!(profile->modes_supported[cfg->crypto_mode]&cfg->data_unit_size)&&
		profile->max_dun_bytes_supported>=cfg->dun_bytes&&
		!!(profile->key_types_supported&cfg->key_type);
}

void blk_crypto_intersect_capabilities(blk_crypto_profile*parent,const blk_crypto_profile*child){
	if(unlikely(!parent))return;
	if(!child){
		parent->max_dun_bytes_supported=0;
		parent->key_types_supported=0;
		memzero(parent->modes_supported,sizeof(parent->modes_supported));
		return;
	}
	parent->max_dun_bytes_supported=MIN(parent->max_dun_bytes_supported,child->max_dun_bytes_supported);
	parent->key_types_supported&=child->key_types_supported;
	for(unsigned i=0;i<BLK_ENCRYPTION_MODE_MAX;i++)
		parent->modes_supported[i]&=child->modes_supported[i];
}

bool blk_crypto_has_capabilities(const blk_crypto_profile*target,const blk_crypto_profile*reference){
	if(unlikely(!target||!reference))return false;
	if(unlikely(target->max_dun_bytes_supported<reference->max_dun_bytes_supported))return false;
	if(unlikely(reference->key_types_supported&~target->key_types_supported))return false;
	for(unsigned i=0;i<BLK_ENCRYPTION_MODE_MAX;i++)
		if(reference->modes_supported[i]&~target->modes_supported[i])return false;
	return true;
}

void blk_crypto_update_capabilities(blk_crypto_profile*dst,const blk_crypto_profile*src){
	if(unlikely(!dst||!src))return;
	dst->max_dun_bytes_supported=src->max_dun_bytes_supported;
	dst->key_types_supported=src->key_types_supported;
	memcpy(dst->modes_supported,src->modes_supported,sizeof(dst->modes_supported));
}

int blk_crypto_profile_init(blk_crypto_profile*profile,unsigned num_slots){
	blk_crypto_keyslot*slots=NULL;
	size_t slot_count;
	if(unlikely(!profile))RET(EINVAL);
	memzero(profile,sizeof(*profile));
	mutex_init(&profile->lock,"blk-crypto-profile");
	completion_init(&profile->idle_slots,"blk-crypto-idle-slot");
	if(num_slots){
		slot_count=(size_t)num_slots;
		if(unlikely(slot_count>SIZE_MAX/sizeof(*slots)))RET(EOVERFLOW);
		if(unlikely(!(slots=zalloc(slot_count*sizeof(*slots)))))RET(ENOMEM);
		for(unsigned i=0;i<num_slots;i++)
			slots[i].profile=profile,slots[i].index=i;
	}
	profile->slots=slots,profile->num_slots=num_slots;
	profile->initialized=true;
	return 0;
}

unsigned blk_crypto_keyslot_index(const blk_crypto_keyslot*slot){
	if(slot)return slot->index;
	return UINT_MAX;
}

bool blk_crypto_keyslot_matches(const blk_crypto_keyslot*slot,const blk_crypto_profile*p,const blk_crypto_key*key){
	uintptr_t address=(uintptr_t)slot,base=p?(uintptr_t)p->slots:0;
	if(!p||!p->initialized||!slot||address<base||
		(address-base)/sizeof(*slot)>=p->num_slots||(address-base)%sizeof(*slot))return false;
	return slot->profile==p&&slot->key==key&&slot->programmed&&!slot->poisoned&&slot->refs;
}

int blk_crypto_get_fresh_keyslot(blk_crypto_profile*p,const blk_crypto_key*key,blk_crypto_keyslot**out){
	int r;
	if(!p||!out||!key_valid(key))return EINVAL;
	*out=NULL;
	if((r=mutex_lock(&p->lock)))return r;
	if(unlikely(p->poisoned)){r=p->poison_error;goto done;}
	if(!p->initialized||p->destroying||!p->num_slots||p->active_users||!p->ll_ops.keyslot_program||
		!blk_crypto_config_supported(p,&key->crypto_cfg)){r=ENOTSUP;goto done;}
	for(unsigned i=0;i<p->num_slots;i++){
		if(p->slots[i].poisoned||p->slots[i].failed_key_valid){
			r=poison_profile(p,EIO);
			goto done;
		}
		if(p->slots[i].key||p->slots[i].refs||p->slots[i].programmed){r=EBUSY;goto done;}
	}
	r=p->ll_ops.keyslot_program(p,key,0);
	if(r)r=fail_keyslot_program(p,key,&p->slots[0],r);
	else{
		clear_keyslot(&p->slots[0]);
		p->slots[0].key=key,p->slots[0].programmed=true;
		p->slots[0].refs=1,p->slots[0].last_used=++p->use_sequence,*out=&p->slots[0];
	}
done:
	mutex_unlock(&p->lock);
	return r;
}

static void clear_stale_idle_events(blk_crypto_profile*profile){
	for(unsigned i=0;i<profile->num_slots;i++)
		if(!profile->slots[i].refs)return;
	completion_reinit(&profile->idle_slots);
}

int blk_crypto_get_keyslot(blk_crypto_profile*profile,const blk_crypto_key*key,blk_crypto_keyslot**result){
	blk_crypto_keyslot*slot,*idle;
	bool poisoned;
	int r;
	if(unlikely(!profile||!result||!key_valid(key)))RET(EINVAL);
	*result=NULL;
	if(unlikely((r=mutex_lock(&profile->lock))!=0))return r;
	if(unlikely(!profile->initialized||profile->destroying)){
		mutex_unlock(&profile->lock);
		RET(ENODEV);
	}
	if(unlikely(profile->poisoned)){
		r=profile->poison_error;
		mutex_unlock(&profile->lock);
		return r;
	}
	if(unlikely(profile->active_users==UINT_MAX)){
		mutex_unlock(&profile->lock);
		RET(EOVERFLOW);
	}
	profile->active_users++;
	for(;;){
		if(unlikely(!profile->initialized||profile->destroying)){
			r=ENODEV;
			goto done;
		}
		if(unlikely(profile->poisoned)){
			r=profile->poison_error;
			goto done;
		}
		if(unlikely(!blk_crypto_config_supported(profile,&key->crypto_cfg))){
			r=ENOTSUP;
			goto done;
		}
		if(!profile->num_slots){
			r=0;
			goto done;
		}
		for(unsigned i=0;i<profile->num_slots;i++){
			slot=&profile->slots[i];
			if(keyslot_holds_key(slot,key)){
				if(slot->poisoned||slot->failed_key_valid){
					r=key->crypto_cfg.key_type==BLK_CRYPTO_KEY_TYPE_HW_WRAPPED?
						poison_profile(profile,EIO):EIO;
					goto done;
				}
				if(!slot->programmed)continue;
				if(unlikely(slot->refs==UINT_MAX)){
					r=EOVERFLOW;
					goto done;
				}
				slot->refs++,*result=slot;
				clear_stale_idle_events(profile);
				r=0;
				goto done;
			}
		}
		idle=NULL,poisoned=false;
		for(unsigned i=0;i<profile->num_slots;i++){
			slot=&profile->slots[i];
			if(slot->refs)continue;
			if(slot->poisoned||slot->failed_key_valid){poisoned=true;continue;}
			if(slot->key==key){
				idle=slot;
				break;
			}
			if(!idle||slot->last_used<idle->last_used)idle=slot;
		}
		if(!idle){
			if(poisoned){
				r=EIO;
				goto done;
			}
			mutex_unlock(&profile->lock);
			r=wait_for_completion(&profile->idle_slots);
			(void)mutex_lock_uninterruptible(&profile->lock);
			if(unlikely(r))goto done;
			continue;
		}
		if(unlikely(!profile->ll_ops.keyslot_program)){
			r=ENOTSUP;
			goto done;
		}
		r=profile->ll_ops.keyslot_program(profile,key,idle->index);
		if(unlikely(r)){
			r=fail_keyslot_program(profile,key,idle,r);
			goto done;
		}
		clear_keyslot(idle);
		idle->key=key,idle->programmed=true,idle->refs=1;
		idle->last_used=++profile->use_sequence,*result=idle;
		clear_stale_idle_events(profile);
		r=0;
		goto done;
	}
done:
	profile->active_users--;
	mutex_unlock(&profile->lock);
	return r;
}

void blk_crypto_put_keyslot(blk_crypto_keyslot*slot){
	blk_crypto_profile*profile;
	bool idle;
	if(unlikely(!slot||!(profile=slot->profile)))return;
	if(unlikely(mutex_lock_uninterruptible(&profile->lock)!=0))return;
	if(WARN_ON(!slot->refs)){
		mutex_unlock(&profile->lock);
		return;
	}
	slot->refs--;
	idle=!slot->refs;
	if(idle){
		slot->last_used=++profile->use_sequence;
		if(slot->evict_on_idle){
			int r;
			if(profile->poisoned){
				retain_failed_key(slot,slot->key,slot->programmed);
				r=profile->poison_error;
			}else if(!profile->ll_ops.keyslot_evict){
				retain_failed_key(slot,slot->key,slot->programmed);
				r=poison_profile(profile,ENOTSUP);
			}else if((r=profile->ll_ops.keyslot_evict(profile,slot->key,slot->index))!=0){
				if(slot->key->crypto_cfg.key_type==BLK_CRYPTO_KEY_TYPE_HW_WRAPPED){
					retain_failed_key(slot,slot->key,slot->programmed);
					r=poison_profile(profile,r);
				}else slot->poisoned=true;
			}else{
				clear_keyslot(slot);
				r=0;
			}
			slot->evict_result=r;
		}
	}
	if(idle)complete(&profile->idle_slots);
	mutex_unlock(&profile->lock);
}

int blk_crypto_evict_key(blk_crypto_profile*profile,const blk_crypto_key*key){
	int r=0;
	if(unlikely(!profile||!key)){
		crypto_software_aes_xts_cache_flush();
		RET(EINVAL);
	}
	/* A signal to the task that ends a view must not leave its key in the slot. */
	(void)mutex_lock_uninterruptible(&profile->lock);
	if(unlikely(!profile->initialized||profile->destroying)){
		r=ENODEV;
		goto out;
	}
	if(unlikely(profile->poisoned)){
		r=profile->poison_error;
		goto out;
	}
	if(!profile->num_slots){
		if(profile->ll_ops.keyslot_evict)
			r=profile->ll_ops.keyslot_evict(profile,key,UINT_MAX);
		goto out;
	}
	for(unsigned i=0;i<profile->num_slots;i++){
		blk_crypto_keyslot*slot=&profile->slots[i];
		if(!keyslot_holds_key(slot,key))continue;
		if(slot->refs){
			slot->evict_on_idle=true;
			slot->evict_result=EBUSY;
			r=EBUSY;
			break;
		}
		if(!profile->ll_ops.keyslot_evict){
			retain_failed_key(slot,key,slot->programmed);
			r=poison_profile(profile,ENOTSUP);
			break;
		}
		if((r=profile->ll_ops.keyslot_evict(profile,slot->key,slot->index))!=0){
			if(key->crypto_cfg.key_type==BLK_CRYPTO_KEY_TYPE_HW_WRAPPED){
				retain_failed_key(slot,key,slot->programmed);
				r=poison_profile(profile,r);
			}else slot->poisoned=true;
			break;
		}
		clear_keyslot(slot);
		break;
	}
out:
	mutex_unlock(&profile->lock);
	crypto_software_aes_xts_cache_flush();
	return r;
}

int blk_crypto_keyslot_take_ownership(blk_crypto_keyslot*slot,blk_crypto_key*key){
	blk_crypto_profile*profile;
	int r=0;
	if(!slot||!key||!(profile=slot->profile))return EINVAL;
	if((r=mutex_lock(&profile->lock))!=0)return r;
	if(slot->owned_key==key)r=0;
	else if(slot->key!=key||slot->failed_key_valid||slot->owned_key||slot->refs)r=EINVAL;
	else slot->owned_key=key;
	mutex_unlock(&profile->lock);
	return r;
}

int blk_crypto_evict_key_sync(blk_crypto_profile*profile,const blk_crypto_key*key){
	int r=0;
	if(unlikely(!profile||!key))RET(EINVAL);
	for(;;){
		bool wait=false,found=false;
		if(unlikely((r=mutex_lock(&profile->lock))!=0))return r;
		if(unlikely(!profile->initialized||profile->destroying)){
			r=ENODEV;
			goto out;
		}
		if(unlikely(profile->poisoned)){
			r=profile->poison_error;
			goto out;
		}
		if(!profile->num_slots){
			if(profile->ll_ops.keyslot_evict)
				r=profile->ll_ops.keyslot_evict(profile,key,UINT_MAX);
			goto out;
		}
		for(unsigned i=0;i<profile->num_slots;i++){
			blk_crypto_keyslot*slot=&profile->slots[i];
			if(!keyslot_holds_key(slot,key))continue;
			found=true;
			if(slot->refs){
				slot->evict_on_idle=true;
				wait=true;
				break;
			}
			if(!profile->ll_ops.keyslot_evict){
				retain_failed_key(slot,key,slot->programmed);
				r=poison_profile(profile,ENOTSUP);
				goto out;
			}
			if((r=profile->ll_ops.keyslot_evict(profile,slot->key,slot->index))!=0){
				retain_failed_key(slot,key,slot->programmed);
				r=poison_profile(profile,r);
			}else clear_keyslot(slot);
			goto out;
		}
		if(!found)r=0;
		else if(!wait)r=EIO;
	out:
		mutex_unlock(&profile->lock);
		if(!wait)return r;
#ifdef CONFIG_FULL_SELFTEST
		if(crypto_test_evict_wait_hook)crypto_test_evict_wait_hook();
#endif
		if((r=wait_for_completion(&profile->idle_slots))!=0)return r;
	}
}

int blk_crypto_reprogram_all_keys(blk_crypto_profile*profile){
	int first=0,r;
	if(unlikely(!profile))RET(EINVAL);
	if(unlikely((r=mutex_lock(&profile->lock))!=0))return r;
	if(unlikely(!profile->initialized||profile->destroying)){
		first=ENODEV;
		goto out;
	}
	if(unlikely(profile->poisoned)){
		first=profile->poison_error;
		goto out;
	}
	if(profile->num_slots&&!profile->ll_ops.keyslot_program){
		first=ENOTSUP;
		goto out;
	}
	for(unsigned i=0;i<profile->num_slots;i++)if(profile->slots[i].refs){
		first=EBUSY;
		goto out;
	}
	for(unsigned i=0;i<profile->num_slots;i++)
		if(profile->slots[i].key)profile->slots[i].programmed=false;
	for(unsigned i=0;i<profile->num_slots;i++){
		blk_crypto_keyslot*slot=&profile->slots[i];
		if(!slot->key)continue;
		if(slot->poisoned||slot->failed_key_valid){
			if(!first)first=EIO;
			continue;
		}
		r=profile->ll_ops.keyslot_program(profile,slot->key,slot->index);
		if(r){
			retain_failed_key(slot,slot->key,slot->programmed);
			r=poison_profile(profile,r);
			if(!first)first=r;
			break;
		}
		else slot->programmed=true,slot->poisoned=false;
	}
out:
	mutex_unlock(&profile->lock);
	return first;
}

int blk_crypto_profile_destroy(blk_crypto_profile*profile){
	int first=0,r;
	if(!profile){
		crypto_software_aes_xts_cache_flush();
		return 0;
	}
	if(unlikely((r=mutex_lock(&profile->lock))!=0)){
		crypto_software_aes_xts_cache_flush();
		return r;
	}
	if(!profile->initialized)goto out;
	if(profile->poisoned){
		first=profile->poison_error;
		goto out;
	}
	profile->destroying=true;
	complete_all(&profile->idle_slots);
	if(profile->active_users){
		first=EBUSY;
		goto out;
	}
	for(unsigned i=0;i<profile->num_slots;i++)if(profile->slots[i].refs){
		first=EBUSY;
		goto out;
	}
	for(unsigned i=0;i<profile->num_slots;i++){
		blk_crypto_keyslot*slot=&profile->slots[i];
		if(!slot->key)continue;
		if(!profile->ll_ops.keyslot_evict)r=ENOTSUP;
		else r=profile->ll_ops.keyslot_evict(profile,slot->key,slot->index);
		if(r){
			retain_failed_key(slot,slot->key,slot->programmed);
			r=poison_profile(profile,r);
			if(!first)first=r;
			break;
		}
		clear_keyslot(slot);
	}
	if(first){
		goto out;
	}
	free(profile->slots),profile->slots=NULL,profile->num_slots=0;
	memzero(&profile->ll_ops,sizeof(profile->ll_ops));
	memzero(profile->modes_supported,sizeof(profile->modes_supported));
	profile->max_dun_bytes_supported=0,profile->key_types_supported=0;
	profile->private=NULL,profile->initialized=false,profile->destroying=false;
out:
	mutex_unlock(&profile->lock);
	crypto_software_aes_xts_cache_flush();
	return first;
}

#ifdef CONFIG_FULL_SELFTEST
const blk_crypto_key*blk_crypto_test_slot_key(const blk_crypto_profile*profile,unsigned index){
	if(!profile||index>=profile->num_slots)return NULL;
	return profile->slots[index].key;
}

bool blk_crypto_test_slot_key_owned(const blk_crypto_profile*profile,unsigned index){
	if(!profile||index>=profile->num_slots)return false;
	return profile->slots[index].owned_key||profile->slots[index].failed_key_valid;
}

const blk_crypto_key*blk_crypto_test_owned_key(const blk_crypto_profile*profile,unsigned index){
	if(!profile||index>=profile->num_slots)return NULL;
	return profile->slots[index].owned_key;
}

unsigned blk_crypto_test_zeroized_keys(void){
	return crypto_test_zeroized_key_count;
}

void blk_crypto_test_reset_zeroized(void){
	crypto_test_zeroized_key_count=0;
}

void blk_crypto_test_note_zeroized(void){
	crypto_test_zeroized_key_count++;
}
#endif

int blk_crypto_derive_sw_secret(
	blk_crypto_profile*profile,const uint8_t*eph_key,size_t eph_key_size,
	uint8_t secret[BLK_CRYPTO_SW_SECRET_SIZE]
){
	int r;
	if (secret)
		crypto_memzero(secret, BLK_CRYPTO_SW_SECRET_SIZE);
	if(unlikely(!profile||!eph_key||!eph_key_size||eph_key_size>BLK_CRYPTO_MAX_HW_WRAPPED_KEY_SIZE||!secret))RET(EINVAL);
	if(unlikely((r=mutex_lock(&profile->lock))!=0))return r;
	if(unlikely(!profile->initialized||profile->destroying))r=ENODEV;
	else if(unlikely(profile->poisoned))r=profile->poison_error;
	else if(!(profile->key_types_supported&BLK_CRYPTO_KEY_TYPE_HW_WRAPPED)||!profile->ll_ops.derive_sw_secret)r=ENOTSUP;
	else r=profile->ll_ops.derive_sw_secret(profile,eph_key,eph_key_size,secret);
	mutex_unlock(&profile->lock);
	if (r)
		crypto_memzero(secret, BLK_CRYPTO_SW_SECRET_SIZE);
	return r;
}
