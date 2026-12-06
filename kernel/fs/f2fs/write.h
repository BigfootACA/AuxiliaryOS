/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_F2FS_WRITE_H
#define KERNEL_FS_F2FS_WRITE_H

#include "f2fs.h"

/* Serialized per volume. A transaction owns all returned pages and nids until
 * commit or abort. Readers outside the transaction see the last checkpoint. */
typedef struct f2fs_tx f2fs_tx;

typedef enum f2fs_log_type {
	F2FS_HOT_DATA, F2FS_WARM_DATA, F2FS_COLD_DATA,
	F2FS_HOT_NODE, F2FS_WARM_NODE, F2FS_COLD_NODE,
	F2FS_LOG_COUNT,
} f2fs_log_type;

typedef struct f2fs_block_owner {
	uint32_t nid;           /* data's parent dnode, or node's own nid */
	uint16_t slot;          /* address index within parent, zero for node */
	uint8_t version;        /* NAT generation of parent for data */
	f2fs_log_type log;
} f2fs_block_owner;

/* block_limit is an exclusive filesystem block address, zero for the entire
 * main area. Every new allocation, including nodes, honors it during GC. */
extern int f2fs_tx_begin(optical_super*super,uint32_t block_limit,f2fs_tx**out);
extern void f2fs_tx_abort(f2fs_tx*tx);
/* Consumes tx even on error. An uncertain final flush stops further writes. */
extern int f2fs_tx_commit(f2fs_tx*tx);

/* Return a mutable 4096-byte node. New nodes have a zero body and an
 * initialized footer. Pass ino=0 for a new inode, otherwise its owning ino.
 * noffset is the logical node offset used in the on-disk footer. */
extern int f2fs_tx_node(f2fs_tx*tx,uint32_t nid,uint8_t**raw);
extern int f2fs_tx_new_node(f2fs_tx*tx,uint32_t ino,uint32_t noffset,
	uint32_t*nid,uint8_t**raw);
/* Caller has removed references and released all child pages. */
extern int f2fs_tx_drop_node(f2fs_tx*tx,uint32_t nid);

/* Full data pages. Holes read as zeros. write/punch update the node chain,
 * inode block count and extent hint. Caller sets i_size and timestamps.
 * NULL crypto is for plaintext or directory metadata. A non-NULL context
 * describes this file logical data unit; unsupported crypto fails closed. */
extern int f2fs_tx_read_data(f2fs_tx*tx,uint32_t ino,uint32_t logical,
	const bio_crypt_ctx*crypto,void*page);
extern int f2fs_tx_write_data(f2fs_tx*tx,uint32_t ino,uint32_t logical,
	const bio_crypt_ctx*crypto,const void*page);
extern int f2fs_tx_punch_data(f2fs_tx*tx,uint32_t ino,uint32_t logical);

/* Resolve a physical live block for foreground GC. ENOENT means free.
 * A curseg in the excluded tail can be moved even when it is empty. */
extern int f2fs_tx_owner(f2fs_tx*tx,uint32_t block,f2fs_block_owner*owner);
extern int f2fs_tx_rotate_logs(f2fs_tx*tx);
extern int f2fs_writer_sync(optical_super*super);

#endif
