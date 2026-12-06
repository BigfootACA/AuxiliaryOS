/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "writer-private.h"
#include <kernel/fs/f2fs-ns-store.h>

int f2fs_ns_store_init(f2fs_ns_store*store,optical_super*super,
	const struct f2fs_ns_store_ops*ops){
	if(!store||!super||!ops||!ops->begin||!ops->abort||!ops->commit||
		!ops->inode_get||!ops->inode_create||!ops->inode_write||
		!ops->inode_drop||!ops->inode_orphan||!ops->dir_info||
		!ops->dir_read||!ops->dir_write||!ops->dir_resize||
		!ops->dir_convert_inline||!ops->data_write||!ops->data_truncate||
		!ops->xattr_set||!ops->xattr_remove||!ops->prepare_name||
		!ops->prepare_context||!ops->prepare_symlink)return EINVAL;
	*store=(f2fs_ns_store){.super=super,.ops=ops};
	return 0;
}

int f2fs_tx_read_block(f2fs_tx*tx,uint32_t block,void*data){
	if(block>=tx->v->block_count)return EIO;
	return optical_read(tx->super,(uint64_t)block*F2FS_BLOCK_SIZE,data,F2FS_BLOCK_SIZE);
}

int f2fs_tx_submit_block(f2fs_tx*tx,uint32_t block,const void*data){
	int r=optical_check_media(tx->super);
	if(r)return r;
	if(!tx->v->write_claim||tx->v->write_poisoned)return EROFS;
	if(block<tx->v->cp_blkaddr||block>=tx->v->block_count)return EIO;
	return blk_write_owner(tx->super->disk,(uint64_t)block*(F2FS_BLOCK_SIZE/BLOCK_SECTOR_SIZE),
		data,F2FS_BLOCK_SIZE,tx->super);
}

f2fs_write_page*f2fs_tx_page(f2fs_tx*tx,f2fs_page_kind kind,uint32_t key,bool create){
	for(f2fs_write_page*p=tx->pages;p;p=p->next)
		if(p->kind==kind&&p->key==key)return p;
	if(!create)return NULL;
	f2fs_write_page*p=zalloc(sizeof(*p));
	if(p){
		p->kind=kind;p->key=key;p->next=tx->pages;
		tx->pages=p;
	}
	return p;
}

int f2fs_tx_begin(optical_super*super,uint32_t block_limit,f2fs_tx**out){
	f2fs_volume*v=f2fs_volume_of(super);
	if(!super||!out)return EINVAL;
	*out=NULL;
	if(!v||!v->write_claim)return EROFS;
	int r=mutex_lock(&v->write_lock);
	if(r)return r;
	if(v->write_poisoned){r=EUCLEAN;goto unlock;}
	if((r=optical_check_media(super)))goto unlock;
	uint64_t end=(uint64_t)v->main_blkaddr+(uint64_t)v->segment_count_main*F2FS_BLOCKS_PER_SEG;
	if(end>UINT32_MAX){r=EOVERFLOW;goto unlock;}
	if(!block_limit)block_limit=end;
	if(block_limit<=v->main_blkaddr||block_limit>end){r=EINVAL;goto unlock;}
	f2fs_tx*tx=zalloc(sizeof(*tx));
	if(!tx){r=ENOMEM;goto unlock;}
	tx->v=v;tx->super=super;tx->limit=block_limit;tx->main_segments=v->segment_count_main;
	if(!(tx->cp=malloc(v->cp_size))){r=ENOMEM;goto fail;}
	memcpy(tx->cp,v->cp,v->cp_size);
	if(v->orphan_count){
		tx->orphans=malloc(v->orphan_count*sizeof(*tx->orphans));
		if(!tx->orphans){r=ENOMEM;goto fail;}
		memcpy(tx->orphans,v->orphans,v->orphan_count*sizeof(*tx->orphans));
		tx->orphan_count=v->orphan_count;
	}
	if((r=f2fs_tx_load_logs(tx))||(r=f2fs_tx_import_journals(tx)))goto fail;
	*out=tx;
	return 0;
fail:
	f2fs_tx_abort(tx);
	return r;
unlock:
	mutex_unlock(&v->write_lock);
	return r;
}

void f2fs_tx_abort(f2fs_tx*tx){
	if(!tx)return;
	f2fs_volume*v=tx->v;
	while(tx->pages){
		f2fs_write_page*p=tx->pages;
		tx->pages=p->next;
		f2fs_free(p,sizeof(*p));
	}
	free(tx->orphans);
	f2fs_free(tx->cp,v->cp_size);
	f2fs_free(tx,sizeof(*tx));
	mutex_unlock(&v->write_lock);
}

int f2fs_tx_commit(f2fs_tx*tx){
	if(!tx)return EINVAL;
	int r=tx->error;
	if(!r)r=f2fs_tx_place_nodes(tx);
	if(!r)r=f2fs_tx_pack(tx);
	f2fs_tx_abort(tx);
	return r;
}

int f2fs_tx_orphan(f2fs_tx*tx,uint32_t ino,bool add){
	if(!tx||ino<=tx->v->root_ino||ino>=tx->v->max_nid)return EINVAL;
	for(size_t i=0;i<tx->orphan_count;i++)if(tx->orphans[i]==ino){
		if(!add)tx->orphans[i]=tx->orphans[--tx->orphan_count];
		return 0;
	}
	if(!add)return ENOENT;
	if(tx->orphan_count>=1020U*(F2FS_BLOCKS_PER_SEG-8-tx->v->cp_payload))return ENOSPC;
	uint32_t*next=realloc(tx->orphans,(tx->orphan_count+1)*sizeof(*next));
	if(!next)return ENOMEM;
	tx->orphans=next;tx->orphans[tx->orphan_count++]=ino;
	return 0;
}

int f2fs_tx_owner(f2fs_tx*tx,uint32_t block,f2fs_block_owner*owner){
	(void)tx;(void)block;(void)owner;
	return ENOSYS;
}

int f2fs_tx_relocate(f2fs_tx*tx,uint32_t block,
	const f2fs_block_owner*expected,const bio_crypt_ctx*crypto){
	(void)tx;(void)block;(void)expected;(void)crypto;
	return ENOSYS;
}

int f2fs_tx_set_geometry(f2fs_tx*tx,const f2fs_resize_geometry*geometry){
	(void)tx;(void)geometry;
	return ENOSYS;
}

int f2fs_writer_sync(optical_super*super){
	f2fs_volume*v=f2fs_volume_of(super);
	if(!v||!v->write_claim)return optical_check_media(super);
	int r=mutex_lock(&v->write_lock);
	if(!r){
		r=v->write_poisoned?EUCLEAN:blk_flush(super->disk);
		mutex_unlock(&v->write_lock);
	}
	return r;
}
