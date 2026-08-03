/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Block request core
 *
 */

#include<kernel/block.h>

void blk_queue_init(request_queue*q){
	if(unlikely(!q))return;
	spinlock_init(&q->lock);
	q->head=q->tail=NULL;
	q->active=false;
}

void bio_endio(bio*b,int status){
	if(unlikely(!b))return;
	b->status=status;
	if(b->end_io)b->end_io(b);
	complete(&b->done);
}

static int bio_validate(bio*b){
	size_t i,total=0;
	uint64_t sectors;
	unsigned block;
	if(unlikely(!b||!b->disk||!b->disk->queue||!b->disk->ops))RET(EINVAL);
	if(unlikely(b->op!=BIO_READ&&b->op!=BIO_WRITE&&b->op!=BIO_FLUSH))RET(EINVAL);
	if(unlikely(b->op==BIO_WRITE&&b->disk->read_only))RET(EROFS);
	if(b->op==BIO_FLUSH){
		if(unlikely(b->vec_count||b->bytes))RET(EINVAL);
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
	return 0;
}

static void dispatch_one(request*r){
	int status;
	bio*b=r->bio;
	sector_t saved=b->sector;
	if(unlikely(b->disk->start_sector>UINT64_MAX-b->sector))status=EOVERFLOW;
	else{
		b->sector+=b->disk->start_sector;
		if(b->op==BIO_FLUSH){
			if(b->disk->ops->flush)status=b->disk->ops->flush(b->disk);
			else status=0;
			bio_endio(b,status);
		}else if(unlikely(!b->disk->ops->submit))bio_endio(b,ENOTSUP);
		else if(unlikely((status=b->disk->ops->submit(b->disk,b))!=0))bio_endio(b,status);
		wait_for_completion(&b->done);
		status=b->status;
	}
	b->sector=saved;
	r->bio->status=status;
	complete(&r->done);
}

int submit_bio(bio*b){
	int r;
	bool dispatch=false;
	request req={.bio=b,.next=NULL};
	request_queue*q;
	if(unlikely((r=bio_validate(b))!=0))return r;
	completion_init(&b->done,"bio");
	completion_init(&req.done,"block-request");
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
	wait_for_completion(&req.done);
	return b->status;
}

static int blk_rw(gendisk*d,sector_t sector,void*data,size_t bytes,bio_op op){
	bio_vec vec={.data=data,.len=bytes};
	bio b={.disk=d,.sector=sector,.op=op,.vecs=&vec,.vec_count=1,.bytes=bytes};
	if(unlikely(!data||!bytes))RET(EINVAL);
	return submit_bio(&b);
}

int blk_read(gendisk*d,sector_t sector,void*data,size_t bytes){
	return blk_rw(d,sector,data,bytes,BIO_READ);
}

int blk_write(gendisk*d,sector_t sector,const void*data,size_t bytes){
	return blk_rw(d,sector,(void*)data,bytes,BIO_WRITE);
}

int blk_flush(gendisk*d){
	bio b={.disk=d,.op=BIO_FLUSH};
	return submit_bio(&b);
}

static gendisk*whole_disk(gendisk*d){
	while(d&&d->parent)d=d->parent;
	return d;
}

int blk_claim(gendisk*d,void*holder){
	int r=0;
	if(unlikely(!(d=whole_disk(d))||!holder))RET(EINVAL);
	spinlock_lock(&d->claim_lock);
	if(!d->claim_holder)d->claim_holder=holder,d->claim_count=1;
	else if(d->claim_holder==holder)d->claim_count++;
	else r=EBUSY;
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

bool blk_claimed(gendisk*d){
	bool claimed;
	if(unlikely(!(d=whole_disk(d))))return false;
	spinlock_lock(&d->claim_lock);
	claimed=d->claim_holder!=NULL;
	spinlock_unlock(&d->claim_lock);
	return claimed;
}
