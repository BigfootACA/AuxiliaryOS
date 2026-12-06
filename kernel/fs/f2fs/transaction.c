/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "write.h"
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

/* The optical mount holds a shared read claim. Keep the write API closed
 * until the writer can acquire its own claim and commit the inactive pack. */
int f2fs_tx_begin(optical_super*super,uint32_t block_limit,f2fs_tx**out){
	(void)block_limit;
	if(!super||!out)return EINVAL;
	*out=NULL;
	return EROFS;
}

void f2fs_tx_abort(f2fs_tx*tx){
	(void)tx;
}

int f2fs_tx_commit(f2fs_tx*tx){
	(void)tx;
	return -ENOSYS;
}

int f2fs_tx_node(f2fs_tx*tx,uint32_t nid,uint8_t**raw){
	(void)tx;(void)nid;(void)raw;
	return -ENOSYS;
}

int f2fs_tx_new_node(f2fs_tx*tx,uint32_t ino,uint32_t noffset,
	uint32_t*nid,uint8_t**raw){
	(void)tx;(void)ino;(void)noffset;(void)nid;(void)raw;
	return -ENOSYS;
}

int f2fs_tx_drop_node(f2fs_tx*tx,uint32_t nid){
	(void)tx;(void)nid;
	return -ENOSYS;
}

int f2fs_tx_orphan(f2fs_tx*tx,uint32_t ino,bool add){
	(void)tx;(void)ino;(void)add;
	return -ENOSYS;
}

int f2fs_tx_read_data(f2fs_tx*tx,uint32_t ino,uint32_t logical,
	const bio_crypt_ctx*crypto,void*page){
	(void)tx;(void)ino;(void)logical;(void)crypto;(void)page;
	return -ENOSYS;
}

int f2fs_tx_write_data(f2fs_tx*tx,uint32_t ino,uint32_t logical,
	const bio_crypt_ctx*crypto,const void*page){
	(void)tx;(void)ino;(void)logical;(void)crypto;(void)page;
	return -ENOSYS;
}

int f2fs_tx_punch_data(f2fs_tx*tx,uint32_t ino,uint32_t logical){
	(void)tx;(void)ino;(void)logical;
	return -ENOSYS;
}

int f2fs_tx_owner(f2fs_tx*tx,uint32_t block,f2fs_block_owner*owner){
	(void)tx;(void)block;(void)owner;
	return -ENOSYS;
}

int f2fs_tx_relocate(f2fs_tx*tx,uint32_t block,
	const f2fs_block_owner*expected,const bio_crypt_ctx*crypto){
	(void)tx;(void)block;(void)expected;(void)crypto;
	return -ENOSYS;
}

int f2fs_tx_rotate_logs(f2fs_tx*tx){
	(void)tx;
	return -ENOSYS;
}

int f2fs_tx_set_geometry(f2fs_tx*tx,const f2fs_resize_geometry*geometry){
	(void)tx;(void)geometry;
	return -ENOSYS;
}

int f2fs_writer_sync(optical_super*super){
	return super?optical_check_media(super):EINVAL;
}
