/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Block request core
 *
 */

#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/core/kernel.h>

struct blk_range_claim{
	blk_range_claim*next;
	void*holder;
	sector_t start,end;
	bool shared;
};

static void blk_wait_for_completion(completion*done){
	while(wait_for_completion(done)!=0)task_yield();
}

static bool write_protected_range_owner(
	gendisk*d,sector_t start,sector_t count,void*owner,bool raw
);

int blk_disk_enter_io(gendisk*d){
	int r=0;
	if(unlikely(!d))RET(EINVAL);
	spinlock_lock(&d->lifetime_lock);
	if(unlikely(!d->registered||d->removing))r=ENODEV;
	else if(unlikely(d->in_flight==UINT_MAX))r=EOVERFLOW;
	else d->in_flight++;
	spinlock_unlock(&d->lifetime_lock);
	return r;
}

void blk_disk_exit_io(gendisk*d){
	if(unlikely(!d))return;
	spinlock_lock(&d->lifetime_lock);
	if(WARN_ON(!d->in_flight)){
		spinlock_unlock(&d->lifetime_lock);
		return;
	}
	d->in_flight--;
	spinlock_unlock(&d->lifetime_lock);
}

void blk_queue_init(request_queue*q){
	if(unlikely(!q))return;
	spinlock_init(&q->lock);
	q->head=q->tail=NULL;
	q->active=false;
	q->crypto_profile=NULL;
}

void bio_endio(bio*b,int status){
	if(unlikely(!b))return;
	b->status=status;
	if(b->end_io)b->end_io(b);
	complete(&b->done);
}

static int bio_validate(bio*b){
	bio_crypt_ctx last;
	size_t i,total=0;
	uint64_t sectors,start;
	unsigned block;
	int r;
	if(unlikely(!b||!b->disk||!b->disk->queue||!b->disk->ops))RET(EINVAL);
	if(unlikely(b->op!=BIO_READ&&b->op!=BIO_WRITE&&b->op!=BIO_FLUSH&&
		b->op!=BIO_RESET&&b->op!=BIO_DISCARD&&b->op!=BIO_SECURE_ERASE))RET(EINVAL);
	if(unlikely(b->extended_verify&&b->op!=BIO_RESET))RET(EINVAL);
	for(gendisk*d=b->disk;d;d=d->parent)
		if(d->readonly_policy&&(r=blk_readonly_check(d->readonly_policy,b->op)))return r;
	if(unlikely(b->op==BIO_WRITE&&blk_disk_read_only(b->disk)))RET(EROFS);
	if(b->op==BIO_READ||b->op==BIO_WRITE){
		if(!blk_disk_media_present(b->disk))RET(ENOMEDIUM);
	}
	if(b->op==BIO_FLUSH||b->op==BIO_RESET){
		if(unlikely(b->vec_count||b->bytes||b->crypt_ctx||b->crypt_keyslot))
			RET(EINVAL);
		return 0;
	}
	if(b->op==BIO_DISCARD||b->op==BIO_SECURE_ERASE){
		uint64_t maximum=b->op==BIO_DISCARD?b->disk->max_discard_sectors:
			b->disk->max_secure_erase_sectors;
		unsigned granularity=b->op==BIO_DISCARD?b->disk->discard_granularity:
			b->disk->secure_erase_granularity;
		if(unlikely(b->vec_count||b->crypt_ctx||b->crypt_keyslot||!b->bytes))RET(EINVAL);
		if(blk_disk_read_only(b->disk)&&!b->disk->erase_read_only)RET(EROFS);
		if(unlikely(!maximum||!blk_disk_media_present(b->disk)))RET(ENOTSUP);
		if(unlikely(b->bytes%BLOCK_SECTOR_SIZE))RET(EINVAL);
		sectors=b->bytes/BLOCK_SECTOR_SIZE;
		if(unlikely(b->sector>b->disk->capacity||sectors>b->disk->capacity-b->sector))RET(EIO);
		granularity=granularity?:b->disk->logical_block_size;
		if(unlikely(!granularity||granularity%BLOCK_SECTOR_SIZE))RET(EINVAL);
		if(unlikely(b->disk->start_sector>UINT64_MAX-b->sector))RET(EOVERFLOW);
		start=b->disk->start_sector+b->sector;
		if(start>UINT64_MAX/BLOCK_SECTOR_SIZE)RET(EOVERFLOW);
		start*=BLOCK_SECTOR_SIZE;
		if(unlikely(start%granularity||b->bytes%granularity))RET(EINVAL);
		if(unlikely(blk_write_protected_range_owner(
			b->disk,b->sector,sectors,b->holder)))return EBUSY;
		return 0;
	}
	if(unlikely(!b->vecs||!b->vec_count))RET(EINVAL);
	for(i=0;i<b->vec_count;i++){
		if(unlikely(!b->vecs[i].data||!b->vecs[i].len))RET(EINVAL);
		if(unlikely(total>SIZE_MAX-b->vecs[i].len))RET(EOVERFLOW);
		total+=b->vecs[i].len;
	}
	if(b->bytes&&unlikely(b->bytes!=total))RET(EINVAL);
	b->bytes=total;
	block=b->disk->logical_block_size?:BLOCK_SECTOR_SIZE;
	if(unlikely(block<BLOCK_SECTOR_SIZE||block%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if(unlikely(total%block))RET(EINVAL);
	sectors=total/BLOCK_SECTOR_SIZE;
	if(unlikely(b->sector>b->disk->capacity||sectors>b->disk->capacity-b->sector))RET(EIO);
	if(unlikely(b->op==BIO_WRITE&&write_protected_range_owner(
		b->disk,b->sector,sectors,b->holder,
		b->raw_write_unprotected&&b->holder)))return EBUSY;
	if(b->crypt_ctx){
		const blk_crypto_key*key=b->crypt_ctx->bc_key;
		bool supported;
		unsigned unit;
		if(unlikely(!key||!b->disk->queue->crypto_profile))RET(ENOTSUP);
		supported=blk_crypto_config_supported(b->disk->queue->crypto_profile,&key->crypto_cfg);
		if(unlikely(!supported))RET(ENOTSUP);
		unit=key->crypto_cfg.data_unit_size;
		if(unlikely(!unit||total%unit))RET(EINVAL);
		last=*b->crypt_ctx;
		if(unlikely((r=bio_crypt_ctx_advance(&last,total-unit))!=0))return r;
	}else if(unlikely(b->crypt_keyslot))RET(EINVAL);
	return 0;
}

static void dispatch_one(request*r){
	int status=0;
	bio*b=r->bio;
	sector_t saved=b->sector;
	if(r->crypt_ctx){
		status=blk_crypto_get_keyslot(
			b->disk->queue->crypto_profile,
			r->crypt_ctx->bc_key,
			&r->crypt_keyslot
		);
		b->crypt_keyslot=r->crypt_keyslot;
	}
	if(unlikely(status))bio_endio(b,status);
	else if(unlikely(b->disk->start_sector>UINT64_MAX-b->sector))
		bio_endio(b,EOVERFLOW);
	else{
		b->sector+=b->disk->start_sector;
		if(b->op==BIO_FLUSH){
			if(b->disk->ops->flush)status=b->disk->ops->flush(b->disk);
			else status=0;
			bio_endio(b,status);
		}else if(b->op==BIO_RESET){
			if(b->disk->ops->reset)status=b->disk->ops->reset(b->disk,b->extended_verify);
			else status=ENOTSUP;
			bio_endio(b,status);
		}else if(unlikely(!b->disk->ops->submit))bio_endio(b,ENOTSUP);
		else if(unlikely((status=b->disk->ops->submit(b->disk,b))!=0))bio_endio(b,status);
	}
	blk_wait_for_completion(&b->done);
	status=b->status;
	spinlock_lock(&b->disk->lifetime_lock);
	if(b->op==BIO_READ){
		b->disk->read_ops++;
		b->disk->read_bytes+=b->bytes;
	}else if(b->op==BIO_WRITE){
		b->disk->write_ops++;
		b->disk->write_bytes+=b->bytes;
	}
	if(status)b->disk->errors++;
	spinlock_unlock(&b->disk->lifetime_lock);
	if(r->crypt_keyslot)blk_crypto_put_keyslot(r->crypt_keyslot);
	b->crypt_keyslot=NULL,r->crypt_keyslot=NULL;
	b->sector=saved;
	r->bio->status=status;
	complete(&r->done);
}

int submit_bio(bio*b){
	int r;
	bool dispatch=false;
	request req={
		.bio=b,
		.next=NULL,
	};
	request_queue*q;
	if(unlikely(!b||!b->disk))RET(EINVAL);
	if(unlikely((r=blk_disk_enter_io(b->disk))!=0))return r;
	if(unlikely((r=bio_validate(b))!=0))goto done;
	completion_init(&b->done,"bio");
	completion_init(&req.done,"block-request");
	req.crypt_ctx=b->crypt_ctx;
	b->status=EINPROGRESS;
	q=b->disk->queue;
	spinlock_lock(&q->lock);
	if(q->tail)q->tail->next=&req;
	else q->head=&req;
	q->tail=&req;
	if(!q->active)q->active=true,dispatch=true;
	spinlock_unlock(&q->lock);
	if(dispatch)for(;;){
		request*cur;
		spinlock_lock(&q->lock);
		cur=q->head;
		if(!cur){
			q->active=false;
			spinlock_unlock(&q->lock);
			break;
		}
		q->head=cur->next;
		if(!q->head)q->tail=NULL;
		spinlock_unlock(&q->lock);
		dispatch_one(cur);
	}
	blk_wait_for_completion(&req.done);
	r=b->status;
done:
	blk_disk_exit_io(b->disk);
	return r;
}

static int blk_rw(
	gendisk*d,sector_t sector,void*data,size_t bytes,bio_op op,
	void*holder,bool unprotected
){
	bio_vec vec={
		.data=data,
		.len=bytes,
	};
	bio b={
		.disk=d,
		.sector=sector,
		.op=op,
		.vecs=&vec,
		.vec_count=1,
		.bytes=bytes,
		.holder=holder,
		.raw_write_unprotected=unprotected,
	};
	if(unlikely(!data||!bytes))RET(EINVAL);
	return submit_bio(&b);
}

int blk_read(gendisk*d,sector_t sector,void*data,size_t bytes){
	return blk_rw(d,sector,data,bytes,BIO_READ,NULL,false);
}

int blk_write(gendisk*d,sector_t sector,const void*data,size_t bytes){
	return blk_write_owner(d,sector,data,bytes,NULL);
}

int blk_write_owner(gendisk*d,sector_t sector,const void*data,size_t bytes,void*holder){
	return blk_rw(d,sector,(void*)data,bytes,BIO_WRITE,holder,false);
}

int blk_write_owner_unprotected(
	gendisk*d,sector_t sector,const void*data,size_t bytes,void*holder,
	bool unprotected
){
	return blk_rw(d,sector,(void*)data,bytes,BIO_WRITE,holder,unprotected);
}

int blk_discard(gendisk*d,sector_t sector,size_t bytes,bool secure){
	unsigned char token;
	bio b={
		.disk=d,
		.sector=sector,
		.op=secure?BIO_SECURE_ERASE:BIO_DISCARD,
		.bytes=bytes,
		.holder=&token,
	};
	int r;
	if(unlikely(!d||!bytes))RET(EINVAL);
	if((r=blk_raw_erase_begin(d,&token))!=0)return r;
	r=submit_bio(&b);
	blk_raw_write_end(d,&token);
	return r;
}

int blk_flush(gendisk*d){
	bio b={
		.disk=d,
		.op=BIO_FLUSH,
	};
	return submit_bio(&b);
}

int blk_reset(gendisk*d,bool extended_verify){
	bio b={
		.disk=d,
		.op=BIO_RESET,
		.extended_verify=extended_verify,
	};
	return submit_bio(&b);
}

static gendisk*whole_disk(gendisk*d){
	while(d&&d->parent)d=d->parent;
	return d;
}

static int blk_claim_locked(gendisk*d,void*holder){
	if(d->rescan_active||d->range_claims||d->partition_editor)return EBUSY;
	if(!d->claim_holder&&!d->shared_claim_count)d->claim_holder=holder,d->claim_count=1;
	else if(d->claim_holder==holder)d->claim_count++;
	else return EBUSY;
	return 0;
}

int blk_claim(gendisk*d,void*holder){
	int r;
	if(unlikely(!(d=whole_disk(d))||!holder))RET(EINVAL);
	spinlock_lock(&d->claim_lock);
	r=blk_claim_locked(d,holder);
	spinlock_unlock(&d->claim_lock);
	return r;
}

int blk_partition_edit_claim(gendisk*d,file*owner,bool acquire){
	int r=0;
	if(!d||!owner)return EINVAL;
	spinlock_lock(&d->claim_lock);
	if(acquire){
		r=d->claim_holder?EBUSY:blk_claim_locked(d,owner);
		if(!r)d->partition_editor=owner;
	}else if(d->partition_editor==owner){
		if(d->rescan_active||d->raw_owner)r=EBUSY;
		else d->partition_editor=NULL,d->claim_holder=NULL,d->claim_count=0;
	}
	spinlock_unlock(&d->claim_lock);
	return r;
}

void blk_release(gendisk*d,void*holder){
	if(unlikely(!(d=whole_disk(d))||!holder))return;
	spinlock_lock(&d->claim_lock);
	if(d->claim_holder==holder&&d->claim_count&&!--d->claim_count)
		d->claim_holder=NULL;
	spinlock_unlock(&d->claim_lock);
}

int blk_claim_shared(gendisk*d){
	int r=0;
	if(unlikely(!(d=whole_disk(d))))RET(EINVAL);
	spinlock_lock(&d->claim_lock);
	if(d->rescan_active||d->claim_holder)r=EBUSY;
	else for(blk_range_claim*claim=d->range_claims;claim;claim=claim->next)
		if(!claim->shared){r=EBUSY;break;}
	if(!r){
		if(unlikely(d->shared_claim_count==UINT_MAX))r=EOVERFLOW;
		else d->shared_claim_count++;
	}
	spinlock_unlock(&d->claim_lock);
	return r;
}

void blk_release_shared(gendisk*d){
	if(unlikely(!(d=whole_disk(d))))return;
	spinlock_lock(&d->claim_lock);
	WARN_ON(!d->shared_claim_count);
	if(d->shared_claim_count)d->shared_claim_count--;
	spinlock_unlock(&d->claim_lock);
}

bool blk_claimed(gendisk*d){
	bool claimed;
	if(unlikely(!(d=whole_disk(d))))return false;
	spinlock_lock(&d->claim_lock);
	claimed=d->claim_holder!=NULL||d->shared_claim_count!=0||d->range_claims!=NULL;
	spinlock_unlock(&d->claim_lock);
	return claimed;
}

static bool range_bounds(gendisk*d,sector_t*start,sector_t count);

bool blk_write_protected_range(gendisk*d,sector_t start,sector_t count){
	return blk_write_protected_range_owner(d,start,count,NULL);
}

static bool range_bounds(gendisk*d,sector_t*start,sector_t count){
	if(!d||!count||*start>d->capacity||count>d->capacity-*start)return false;
	if(d->start_sector>UINT64_MAX-*start)return false;
	*start+=d->start_sector;
	return *start<=UINT64_MAX-count;
}

bool blk_range_claimed(gendisk*d,sector_t start,sector_t count){
	gendisk*root=whole_disk(d);
	bool claimed=false;
	if(!root||!range_bounds(d,&start,count))return true;
	spinlock_lock(&root->claim_lock);
	if(root->claim_holder||root->shared_claim_count)claimed=true;
	for(blk_range_claim*claim=root->range_claims;!claimed&&claim;claim=claim->next)
		if(start<claim->end&&start+count>claim->start)claimed=true;
	spinlock_unlock(&root->claim_lock);
	return claimed;
}

static bool write_protected_range_owner(
	gendisk*d,sector_t start,sector_t count,void*owner,bool raw
){
	gendisk*root=whole_disk(d);
	sector_t end;
	bool protected=false,owned=false;
	if(unlikely(!root||!range_bounds(d,&start,count)))return true;
	end=start+count;
	if(blk_disk_read_only(d)&&!d->erase_read_only)return true;
	spinlock_lock(&root->claim_lock);
	if(raw){
		spinlock_unlock(&root->claim_lock);
		return false;
	}
	protected=root->shared_claim_count!=0;
	for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next){
		if(start<claim->end&&end>claim->start&&(claim->shared||claim->holder!=owner)){
			protected=true;
			break;
		}
		if(claim->holder==owner&&!claim->shared&&start>=claim->start&&end<=claim->end)
			owned=true;
	}
	if(root->claim_holder&&root->claim_holder!=owner&&
	   (root->claim_holder!=root->raw_owner||!owned))protected=true;
	spinlock_unlock(&root->claim_lock);
	return protected;
}

bool blk_write_protected_range_owner(gendisk*d,sector_t start,sector_t count,void*owner){
	return write_protected_range_owner(d,start,count,owner,false);
}

static int claim_range(gendisk*d,void*holder,sector_t start,sector_t count,bool shared){
	gendisk*root=whole_disk(d);
	sector_t end;
	blk_range_claim*claim;
	int r=0;
	if(unlikely(!root||!holder||!range_bounds(d,&start,count)))RET(EINVAL);
	end=start+count;
	if(unlikely(!(claim=malloc(sizeof(*claim)))))RET(ENOMEM);
	spinlock_lock(&root->claim_lock);
	if(root->rescan_active||root->claim_holder||
	   (!shared&&root->shared_claim_count))r=EBUSY;
	if(!r)for(blk_range_claim*cur=root->range_claims;cur;cur=cur->next)
		if(start<cur->end&&end>cur->start&&cur->holder!=holder&&!(shared&&cur->shared)){
			r=EBUSY;
			break;
		}
	if(!r){
		claim->holder=holder;
		claim->shared=shared;
		claim->start=start;
		claim->end=end;
		claim->next=root->range_claims;
		root->range_claims=claim;
	}
	spinlock_unlock(&root->claim_lock);
	if(r)free(claim);
	return r;
}

int blk_claim_range(gendisk*d,void*holder,sector_t start,sector_t count){
	return claim_range(d,holder,start,count,false);
}

int blk_claim_range_shared(gendisk*d,void*holder,sector_t start,sector_t count){
	return claim_range(d,holder,start,count,true);
}

int blk_convert_range(gendisk*d,void*holder,sector_t start,sector_t count,bool shared){
	gendisk*root=whole_disk(d);
	blk_range_claim*owned=NULL;
	int r=0;
	if(!root||!holder||!range_bounds(d,&start,count))return EINVAL;
	sector_t end=start+count;
	spinlock_lock(&root->claim_lock);
	for(blk_range_claim*cur=root->range_claims;cur;cur=cur->next){
		if(start>=cur->end||end<=cur->start)continue;
		if(cur->holder==holder&&cur->start==start&&cur->end==end&&!owned)
			owned=cur;
		else if(!shared||!cur->shared||cur->holder==holder)r=EBUSY;
	}
	if(!owned)r=ENOENT;
	else if(owned->shared==shared)r=EINVAL;
	else if(root->claim_holder||(!shared&&root->shared_claim_count))r=EBUSY;
	if(!r)owned->shared=shared;
	spinlock_unlock(&root->claim_lock);
	return r;
}

int blk_release_range_checked(gendisk*d,void*holder,sector_t start,sector_t count){
	gendisk*root=whole_disk(d);
	sector_t end;
	blk_range_claim*claim=NULL;
	if(unlikely(!root||!holder||!range_bounds(d,&start,count)))return EINVAL;
	end=start+count;
	spinlock_lock(&root->claim_lock);
	for(blk_range_claim**link=&root->range_claims;*link;link=&(*link)->next)
		if((*link)->holder==holder&&(*link)->start==start&&(*link)->end==end){
			claim=*link;
			*link=claim->next;
			break;
		}
	spinlock_unlock(&root->claim_lock);
	if(!claim)return ENOENT;
	free(claim);
	return 0;
}

void blk_release_range(gendisk*d,void*holder,sector_t start,sector_t count){
	(void)blk_release_range_checked(d,holder,start,count);
}

void blk_release_holder(gendisk*d,void*holder){
	gendisk*root=whole_disk(d);
	blk_range_claim*released=NULL;
	if(unlikely(!root||!holder))return;
	spinlock_lock(&root->claim_lock);
	for(blk_range_claim**link=&root->range_claims;*link;){
		blk_range_claim*claim=*link;
		if(claim->holder!=holder){
			link=&claim->next;
			continue;
		}
		*link=claim->next;
		claim->next=released;
		released=claim;
	}
	spinlock_unlock(&root->claim_lock);
	while(released){
		blk_range_claim*next=released->next;
		free(released);
		released=next;
	}
}
