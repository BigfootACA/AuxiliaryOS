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
#include<kernel/fs/buffer.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/block-write-fence.h>
#include<kernel/crypt/crypto.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/fs/sysfs.h>
#include<kernel/soc/cpu.h>
#include<stdlib.h>
#include<stdio.h>

struct blk_range_claim{
	blk_range_claim*next;
	void*holder;
	sector_t start,end;
	bool shared;
};

static gendisk*whole_disk(gendisk*d){
	while(d&&d->parent)d=d->parent;
	return d;
}

static int fence_check(bio*b,sector_t sectors){
	if(b->op!=BIO_WRITE&&b->op!=BIO_RESET)return 0;
	gendisk*root=whole_disk(b->disk);
	int r=0;
	spinlock_lock(&root->claim_lock);
	const blk_write_fence*fence=b->disk->write_fence;
	if(b->op==BIO_RESET){
		if(root->write_fence_count)r=EROFS;
	}else if(fence){
		unsigned unit=fence->unit_sectors;
		sector_t first=b->sector/unit,count=sectors/unit;
		if(b->holder!=fence->owner||b->sector%unit||sectors%unit||
			first>=fence->units||count>fence->units-first||
			(first<fence->guarded_units&&(count!=1||first!=fence->armed_unit)))r=EROFS;
		for(sector_t i=first;!r&&i<first+count;i++)
			if(!(fence->allowed[i/8]&(0x80U>>(i%8))))r=EROFS;
	}
	spinlock_unlock(&root->claim_lock);
	return r;
}

static void blk_wait_for_completion(completion*done){
	while(wait_for_completion(done)!=0)task_yield();
}

static bool write_protected_range_owner(
	gendisk*d,sector_t start,sector_t count,void*owner,bool raw
);

static blk_cpu_stats*blk_stat_cpu(gendisk*disk){
	cpu*c=cpu_get_current();
	if(!disk||!disk->cpu_stats||!c||c->index>=CPU_MAX_COUNT)return NULL;
	return &disk->cpu_stats[c->index];
}

static uint64_t blk_stat_ticks_to_milliseconds_at(uint64_t ticks,uint64_t frequency){
	uint128_t milliseconds;
	if(!frequency)return 0;
	milliseconds=(uint128_t)ticks*1000/frequency;
	return milliseconds>UINT64_MAX?UINT64_MAX:(uint64_t)milliseconds;
}

static uint64_t blk_stat_ticks_to_milliseconds(uint64_t ticks){
	return blk_stat_ticks_to_milliseconds_at(ticks,timer_read_freq());
}

#ifdef CONFIG_FULL_SELFTEST
uint64_t blk_stat_test_ticks_to_milliseconds(
	uint64_t ticks,uint64_t frequency
){
	return blk_stat_ticks_to_milliseconds_at(ticks,frequency);
}
#endif

static void blk_stat_timing_update_locked(gendisk*disk){
	uint64_t now;
	if(!disk||!disk->stat_io_depth)return;
	now=timer_read_tick();
	disk->stat_time_in_queue+=(now-disk->stat_queued_updated)*disk->stat_io_depth;
	disk->stat_io_ticks+=now-disk->stat_queued_updated;
	disk->stat_queued_updated=now;
}

static void blk_stat_add(
	blk_cpu_stats*stats,bio_op op,uint64_t sectors,uint64_t ticks
){
	if(!stats)return;
	switch(op){
	case BIO_READ:
		stats->reads++,stats->read_sectors+=sectors,stats->read_ticks+=ticks;
		break;
	case BIO_WRITE:
		stats->writes++,stats->write_sectors+=sectors,stats->write_ticks+=ticks;
		break;
	case BIO_FLUSH:
		stats->flushes++,stats->flush_ticks+=ticks;
		break;
	case BIO_RESET:
		break;
	default:break;
	}
}

void blk_disk_stats_get(gendisk*disk,blk_stat_summary*stats){
	uintn_t flags;
	if(!disk||!stats)return;
	memzero(stats,sizeof(*stats));
	flags=spinlock_lock_irqsave(&disk->stat_lock);
	if(!disk->cpu_stats)goto out;
	blk_stat_timing_update_locked(disk);
	for(unsigned i=0;i<CPU_MAX_COUNT;i++){
		blk_cpu_stats*c=&disk->cpu_stats[i];
		stats->reads+=c->reads;
		stats->read_sectors+=c->read_sectors;
		stats->read_ticks+=c->read_ticks;
		stats->writes+=c->writes;
		stats->write_sectors+=c->write_sectors;
		stats->write_ticks+=c->write_ticks;
		stats->flushes+=c->flushes;
		stats->flush_ticks+=c->flush_ticks;
		stats->discards+=c->discards;
		stats->discard_sectors+=c->discard_sectors;
		stats->discard_ticks+=c->discard_ticks;
	}
	stats->in_flight=disk->stat_io_depth;
	stats->reads_in_flight=disk->stat_read_depth;
	stats->writes_in_flight=disk->stat_write_depth;
	stats->total_ticks=blk_stat_ticks_to_milliseconds(stats->read_ticks+
		stats->write_ticks+stats->discard_ticks+stats->flush_ticks);
	stats->read_ticks=blk_stat_ticks_to_milliseconds(stats->read_ticks);
	stats->write_ticks=blk_stat_ticks_to_milliseconds(stats->write_ticks);
	stats->discard_ticks=blk_stat_ticks_to_milliseconds(stats->discard_ticks);
	stats->flush_ticks=blk_stat_ticks_to_milliseconds(stats->flush_ticks);
	stats->io_ticks=blk_stat_ticks_to_milliseconds(disk->stat_io_ticks);
	stats->time_in_queue=blk_stat_ticks_to_milliseconds(disk->stat_time_in_queue);
out:
	spinlock_unlock_irqrestore(&disk->stat_lock,flags);
}

static int blk_stat_read(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	gendisk*disk=context;
	blk_stat_summary stats;
	char line[17*21+1];
	size_t length;
	if(!disk||!buffer||!done)RET(EINVAL);
	blk_disk_stats_get(disk,&stats);
	length=snprintf(line,sizeof(line),
		"%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
		(unsigned long long)stats.reads,
		(unsigned long long)stats.read_merges,
		(unsigned long long)stats.read_sectors,
		(unsigned long long)stats.read_ticks,
		(unsigned long long)stats.writes,
		(unsigned long long)stats.write_merges,
		(unsigned long long)stats.write_sectors,
		(unsigned long long)stats.write_ticks,
		(unsigned long long)stats.in_flight,
		(unsigned long long)stats.io_ticks,
		(unsigned long long)stats.total_ticks,
		(unsigned long long)stats.discards,
		(unsigned long long)stats.discard_merges,
		(unsigned long long)stats.discard_sectors,
		(unsigned long long)stats.discard_ticks,
		(unsigned long long)stats.flushes,
		(unsigned long long)stats.flush_ticks);
	if(offset>=length)*done=0;
	else *done=MIN(size,length-(size_t)offset),memcpy(buffer,line+(size_t)offset,*done);
	return 0;
}

static int blk_stat_get_size(void*context,size_t*size){
	blk_stat_summary stats;
	char line[17*21+1];
	if(!context||!size)RET(EINVAL);
	blk_disk_stats_get(context,&stats);
	*size=(size_t)snprintf(line,sizeof(line),
		"%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
		(unsigned long long)stats.reads,(unsigned long long)stats.read_merges,
		(unsigned long long)stats.read_sectors,(unsigned long long)stats.read_ticks,
		(unsigned long long)stats.writes,(unsigned long long)stats.write_merges,
		(unsigned long long)stats.write_sectors,(unsigned long long)stats.write_ticks,
		(unsigned long long)stats.in_flight,(unsigned long long)stats.io_ticks,
		(unsigned long long)stats.total_ticks,(unsigned long long)stats.discards,
		(unsigned long long)stats.discard_merges,
		(unsigned long long)stats.discard_sectors,
		(unsigned long long)stats.discard_ticks,
		(unsigned long long)stats.flushes,(unsigned long long)stats.flush_ticks);
	return 0;
}

static int blk_inflight_read(void*context,uint64_t offset,void*buffer,size_t size,size_t*done){
	gendisk*disk=context;
	blk_stat_summary stats;
	char line[48];
	size_t length;
	if(!disk||!buffer||!done)RET(EINVAL);
	blk_disk_stats_get(disk,&stats);
	length=snprintf(line,sizeof(line),"%llu %llu\n",
		(unsigned long long)stats.reads_in_flight,
		(unsigned long long)stats.writes_in_flight);
	if(offset>=length)*done=0;
	else *done=MIN(size,length-(size_t)offset),memcpy(buffer,line+(size_t)offset,*done);
	return 0;
}

static int blk_inflight_get_size(void*context,size_t*size){
	blk_stat_summary stats;
	char line[48];
	if(!context||!size)RET(EINVAL);
	blk_disk_stats_get(context,&stats);
	*size=(size_t)snprintf(line,sizeof(line),"%llu %llu\n",
		(unsigned long long)stats.reads_in_flight,
		(unsigned long long)stats.writes_in_flight);
	return 0;
}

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
	q->crypto_passthrough=false;
}

static void blk_stat_begin(bio*b){
	if(b->op==BIO_RESET)return;
	b->stat_start_tick=timer_read_tick();
	for(gendisk*disk=b->disk;disk;disk=disk->parent){
		uintn_t flags;
		if(disk->parent&&b->op==BIO_FLUSH)continue;
		flags=spinlock_lock_irqsave(&disk->stat_lock);
		blk_stat_timing_update_locked(disk);
		if(!disk->stat_io_depth++)disk->stat_queued_updated=b->stat_start_tick;
		if(b->op==BIO_READ)disk->stat_read_depth++;
		else if(b->op==BIO_WRITE)disk->stat_write_depth++;
		spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	}
	b->stat_active=true;
}

static void blk_stat_end(bio*b){
	uint64_t elapsed,sectors;
	if(!b->stat_active)return;
	b->stat_active=false;
	elapsed=timer_read_tick()-b->stat_start_tick;
	sectors=(b->op==BIO_READ||b->op==BIO_WRITE)?b->bytes/BLOCK_SECTOR_SIZE:0;
	for(gendisk*disk=b->disk;disk;disk=disk->parent){
		uintn_t flags;
		if(disk->parent&&b->op==BIO_FLUSH)continue;
		flags=spinlock_lock_irqsave(&disk->stat_lock);
		blk_stat_timing_update_locked(disk);
		blk_stat_add(blk_stat_cpu(disk),b->op,sectors,elapsed);
		disk->stat_io_depth--;
		switch(b->op){
		case BIO_READ:disk->stat_read_depth--;break;
		case BIO_WRITE:disk->stat_write_depth--;break;
		default:break;
		}
		spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	}
}

void bio_endio(bio*b,int status){
	if(unlikely(!b))return;
	blk_stat_end(b);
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
	if(unlikely(b->crypt_flags&~(BIO_CRYPT_SKIP_DEFAULT_KEY|BIO_CRYPT_DEFAULT_KEY_CONSUMED|
		BIO_CRYPT_RAW_VIEW)))RET(EINVAL);
	if(unlikely((b->crypt_flags&BIO_CRYPT_RAW_VIEW)&&
		(b->crypt_ctx||b->crypt_flags&(BIO_CRYPT_SKIP_DEFAULT_KEY|BIO_CRYPT_DEFAULT_KEY_CONSUMED))))
		RET(EINVAL);
	if(unlikely((b->crypt_flags&BIO_CRYPT_SKIP_DEFAULT_KEY)&&
		(!bio_crypt_fscrypt_inode(b)||(b->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED))))RET(EINVAL);
	if(unlikely(!!(b->crypt_flags&BIO_CRYPT_DEFAULT_KEY_CONSUMED)!=!!b->crypt_default_key_owner))RET(EINVAL);
	for(gendisk*d=b->disk;d;d=d->parent)
		if(d->readonly_policy&&(r=blk_readonly_check(d->readonly_policy,b->op)))return r;
	if(unlikely(b->op==BIO_WRITE&&blk_disk_read_only(b->disk)))RET(EROFS);
	if(b->op==BIO_READ||b->op==BIO_WRITE){
		if(!blk_disk_media_present(b->disk))RET(ENOMEDIUM);
	}
	if(b->op==BIO_FLUSH||b->op==BIO_RESET){
		if(unlikely(b->vec_count||b->bytes||b->crypt_ctx||b->crypt_keyslot||b->crypt_flags))
			RET(EINVAL);
		return fence_check(b,0);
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
	if(b->op==BIO_WRITE){
		blk_readonly_policy*policy=NULL;
		for(gendisk*d=b->disk;d;d=d->parent)if(d->readonly_policy){
			policy=d->readonly_policy;
			break;
		}
		if(policy&&!blk_readonly_window_contains(policy,b->disk,b->sector,sectors))RET(EROFS);
	}
	if(unlikely((r=fence_check(b,sectors))))return r;
	if(unlikely(b->op==BIO_WRITE&&write_protected_range_owner(
		b->disk,b->sector,sectors,b->holder,
		b->raw_write_unprotected&&b->holder)))return EBUSY;
	if(b->crypt_ctx){
		const blk_crypto_key*key=b->crypt_ctx->bc_key;
		bool supported;
		unsigned unit;
		if(unlikely(!key))RET(EINVAL);
		supported=b->crypt_ctx->software||b->disk->queue->crypto_passthrough||
			blk_crypto_config_supported(b->disk->queue->crypto_profile,&key->crypto_cfg);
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
	if(r->crypt_ctx&&!b->disk->queue->crypto_passthrough){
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

int blk_disk_enter_tree(gendisk*disk){
	int r;
	if(disk->parent&&(r=blk_disk_enter_tree(disk->parent)))return r;
	if(!(r=blk_disk_enter_io(disk)))return 0;
	for(gendisk*parent=disk->parent;parent;parent=parent->parent)
		blk_disk_exit_io(parent);
	return r;
}

void blk_disk_exit_tree(gendisk*disk){
	for(;disk;disk=disk->parent)blk_disk_exit_io(disk);
}

/* File DUNs have reached the leaf queue. Preserve the original vectors
 * until every unit succeeds and never forward a transient key to ICE. */
static int software_bio(bio*b){
	bio_crypt_ctx ctx=*b->crypt_ctx;
	const blk_crypto_key*key=ctx.bc_key;
	unsigned unit=key->crypto_cfg.data_unit_size;
	if(key->crypto_cfg.key_type!=BLK_CRYPTO_KEY_TYPE_RAW||
		key->crypto_cfg.crypto_mode!=BLK_ENCRYPTION_MODE_AES_256_XTS||
		key->size!=64||b->crypt_keyslot)return ENOTSUP;
	uint8_t*buf=malloc(b->bytes);
	if(!buf)return ENOMEM;
	bio_vec vec={.data=buf,.len=b->bytes};
	bio child={.disk=b->disk,.op=b->op,.sector=b->sector,.holder=b->holder,
		.raw_write_unprotected=b->raw_write_unprotected,
		.vecs=&vec,.vec_count=1,.bytes=b->bytes};
	int r=0;
	if(b->op==BIO_READ)r=submit_bio(&child);
	else for(size_t i=0,off=0;i<b->vec_count;off+=b->vecs[i++].len)
		memcpy(buf+off,b->vecs[i].data,b->vecs[i].len);
	for(size_t off=0;!r&&off<b->bytes;off+=unit){
		uint8_t iv[16];
		for(unsigned i=0;i<sizeof(iv);i++)iv[i]=ctx.bc_dun[i/8]>>(8*(i%8));
		crypto_request request={.algorithm=CRYPTO_ALGORITHM_AES_XTS,.encrypt=b->op==BIO_WRITE,
			.key=key->bytes,.key_length=key->size,.iv=iv,.iv_length=sizeof(iv),
			.src=buf+off,.dst=buf+off,.length=unit};
		r=crypto_submit_provider("software-aes",&request);
		if(!r&&off+unit<b->bytes)r=bio_crypt_ctx_advance(&ctx,unit);
	}
	if(!r&&b->op==BIO_WRITE)r=submit_bio(&child);
	if(!r&&b->op==BIO_READ)
		for(size_t i=0,off=0;i<b->vec_count;off+=b->vecs[i++].len)
			memcpy(b->vecs[i].data,buf+off,b->vecs[i].len);
	crypto_memzero(buf,b->bytes);
	free(buf);
	return r;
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
	might_sleep();
	if(unlikely((r=blk_disk_enter_tree(b->disk))!=0))return r;
	if(unlikely((r=bio_validate(b))!=0))goto done;
	completion_init(&b->done,"bio");
	if(b->crypt_ctx&&b->crypt_ctx->software&&!b->disk->queue->crypto_passthrough){
		r=software_bio(b);
		bio_endio(b,r);
		goto done;
	}
	completion_init(&req.done,"block-request");
	req.crypt_ctx=b->crypt_ctx;
	b->status=EINPROGRESS;
	blk_stat_begin(b);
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
	if(b->op==BIO_WRITE&&!b->buffer_write)bdev_written(b);
done:
	blk_disk_exit_tree(b->disk);
	return r;
}

int blk_disk_stats_publish(gendisk*disk){
	int r;
	blk_cpu_stats*stats;
	uintn_t flags;
	if(unlikely(!disk))RET(EINVAL);
	if(unlikely(disk->stats_attr||disk->inflight_attr))RET(EEXIST);
	stats=zalloc(sizeof(*stats)*CPU_MAX_COUNT);
	if(!stats)RET(ENOMEM);
	disk->stats_attr=zalloc(sizeof(*disk->stats_attr));
	disk->inflight_attr=zalloc(sizeof(*disk->inflight_attr));
	if(!disk->stats_attr||!disk->inflight_attr){
		free(disk->stats_attr),free(disk->inflight_attr),free(stats);
		disk->stats_attr=NULL,disk->inflight_attr=NULL;
		return ENOMEM;
	}
	flags=spinlock_lock_irqsave(&disk->stat_lock);
	disk->cpu_stats=stats;
	spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	if(disk->parent)snprintf(disk->stats_path,sizeof(disk->stats_path),
		"/block/%s/%s/stat",disk->parent->name,disk->name);
	else snprintf(disk->stats_path,sizeof(disk->stats_path),"/block/%s/stat",disk->name);
	*disk->stats_attr=(sysfs_attribute){.path=disk->stats_path,.mode=0444,.context=disk,
		.read=blk_stat_read,.get_size=blk_stat_get_size};
	if(disk->parent)snprintf(disk->inflight_path,sizeof(disk->inflight_path),
		"/block/%s/%s/inflight",disk->parent->name,disk->name);
	else snprintf(disk->inflight_path,sizeof(disk->inflight_path),"/block/%s/inflight",disk->name);
	*disk->inflight_attr=(sysfs_attribute){.path=disk->inflight_path,.mode=0444,.context=disk,
		.read=blk_inflight_read,.get_size=blk_inflight_get_size};
	if((r=sysfs_register_attribute(disk->stats_attr))!=0)goto fail;
	if((r=sysfs_register_attribute(disk->inflight_attr))!=0){
		(void)sysfs_unregister_attribute(disk->stats_attr);
		goto fail;
	}
	return 0;
fail:
	blk_disk_stats_unpublish(disk);
	return r;
}

void blk_disk_stats_unpublish(gendisk*disk){
	blk_cpu_stats*stats;
	uintn_t flags;
	if(!disk)return;
	if(disk->inflight_attr)(void)sysfs_unregister_attribute(disk->inflight_attr);
	if(disk->stats_attr)(void)sysfs_unregister_attribute(disk->stats_attr);
	flags=spinlock_lock_irqsave(&disk->stat_lock);
	stats=disk->cpu_stats;
	disk->cpu_stats=NULL;
	spinlock_unlock_irqrestore(&disk->stat_lock,flags);
	free(disk->inflight_attr),free(disk->stats_attr),free(stats);
	disk->inflight_attr=NULL,disk->stats_attr=NULL;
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

static int blk_rw_raw(gendisk*d,sector_t sector,void*data,size_t bytes,bio_op op){
	bio_vec vec={.data=data,.len=bytes};
	bio b={.disk=d,.sector=sector,.op=op,.vecs=&vec,.vec_count=1,.bytes=bytes,
		.crypt_flags=BIO_CRYPT_RAW_VIEW};
	return submit_bio(&b);
}

int blk_read_raw(gendisk*d,sector_t sector,void*data,size_t bytes){
	return blk_rw_raw(d,sector,data,bytes,BIO_READ);
}

int blk_write_raw(gendisk*d,sector_t sector,const void*data,size_t bytes,void*holder){
	bio_vec vec={.data=(void*)data,.len=bytes};
	bio b={.disk=d,.sector=sector,.op=BIO_WRITE,.vecs=&vec,.vec_count=1,.bytes=bytes,
		.holder=holder,.crypt_flags=BIO_CRYPT_RAW_VIEW};
	return submit_bio(&b);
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

static int blk_claim_locked(gendisk*d,void*holder){
	if(d->rescan_active||d->partition_editor||d->shared_claim_count)return EBUSY;
	for(blk_range_claim*claim=d->range_claims;claim;claim=claim->next)
		if(claim->holder!=holder||claim->shared)return EBUSY;
	if(!d->claim_holder)d->claim_holder=holder,d->claim_count=1;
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

bool blk_range_claimed_locked(gendisk*root,gendisk*d){
	sector_t start=0,count;
	if(unlikely(!root||!d))return false;
	count=d->capacity;
	if(unlikely(!count||!range_bounds(d,&start,count)))return false;
	for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next)
		if(start<claim->end&&start+count>claim->start)return true;
	return false;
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

int blk_write_fence_set(gendisk*d,const blk_write_fence*fence){
	gendisk*root=whole_disk(d);
	sector_t start=0;
	if(!root||!fence||!fence->owner||!fence->allowed||!fence->unit_sectors||
		!fence->units||fence->units>d->capacity/fence->unit_sectors||!range_bounds(d,&start,d->capacity))
		return EINVAL;
	int r=EPERM;
	spinlock_lock(&root->claim_lock);
	for(blk_range_claim*c=root->range_claims;c;c=c->next)
		if(!c->shared&&c->holder==fence->owner&&start==c->start&&d->capacity==c->end-start){r=0;break;}
	if(!r&&d->write_fence&&d->write_fence->owner!=fence->owner)r=EBUSY;
	if(!r){
		if(!d->write_fence)root->write_fence_count++;
		d->write_fence=fence;
	}
	spinlock_unlock(&root->claim_lock);
	return r;
}

static void fence_clear_locked(gendisk*d,gendisk*root,void*owner){
	if(d->write_fence&&d->write_fence->owner==owner){
		d->write_fence=NULL;
		root->write_fence_count--;
	}
}

void blk_write_fence_clear(gendisk*d,void*owner){
	gendisk*root=whole_disk(d);
	if(!root)return;
	spinlock_lock(&root->claim_lock);
	fence_clear_locked(d,root,owner);
	spinlock_unlock(&root->claim_lock);
}

bool blk_range_claim_partial_locked(gendisk*root){
	sector_t covered=0;
	bool grown=true;
	if(unlikely(!root||!root->capacity))return false;
	while(grown&&covered<root->capacity){
		grown=false;
		for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next)
			if(claim->start<=covered&&claim->end>covered){
				covered=claim->end;
				grown=true;
			}
	}
	if(covered>=root->capacity)return false;
	for(blk_range_claim*claim=root->range_claims;claim;claim=claim->next)
		if(claim->end>claim->start)return true;
	return false;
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
	if(root->transaction_owner){
		if(root->transaction_owner==owner&&root->transaction_disk==d&&
			start>=root->transaction_start&&end<=root->transaction_start+root->transaction_count)
			protected=false;
		else protected=true;
	}else if(root->claim_holder&&root->claim_holder!=owner&&
	   (root->claim_holder!=root->raw_owner||!owned))protected=true;
	spinlock_unlock(&root->claim_lock);
	return protected;
}

bool blk_write_protected_range_owner(
	gendisk*d,sector_t start,sector_t count,void*owner
){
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
	if(root->rescan_active||root->raw_owner||
	   (root->claim_holder&&(shared||root->claim_holder!=holder))||
	   (!shared&&root->shared_claim_count))r=EBUSY;
	if(!r)for(blk_range_claim*cur=root->range_claims;cur;cur=cur->next)
		if(start<cur->end&&end>cur->start&&cur->holder!=holder&&!(shared&&cur->shared)){
			r=EBUSY;
			break;
		}
	if(!r){
		claim->holder=holder;
		if(!root->raw_claim_token&&
			(!root->claim_holder||root->claim_holder==holder))
			root->raw_claim_token=holder;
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
			fence_clear_locked(d,root,holder);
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
