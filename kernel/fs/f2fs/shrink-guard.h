/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_FS_F2FS_SHRINK_GUARD_PRIVATE_H
#define KERNEL_FS_F2FS_SHRINK_GUARD_PRIVATE_H

#include "resize.h"
#include<kernel/fs/f2fs-shrink-guard.h>
#include<kernel/storage/block-write-fence.h>

#define SHRINK_UNIT (F2FS_BLOCK_SIZE/BLOCK_SECTOR_SIZE)
#define SHRINK_CHUNK_BLOCKS 256U
#define SHRINK_CHUNK_BYTES (SHRINK_CHUNK_BLOCKS*F2FS_BLOCK_SIZE)
#define SHRINK_LOG_ENTRIES 84U
#define SHRINK_HEADER_LIST 160U
#define SHRINK_MAX_SEGMENTS ((F2FS_CP_CHECKSUM-SHRINK_HEADER_LIST)/4U)

typedef struct shrink_log{
	f2fs_shrink_identity identity;
	uint32_t metadata_blocks,backup_count,log_count,record_limit,records;
	uint64_t generation,cp_version;
	uint32_t cp_crc;
	uint32_t*segments;
	uint8_t*page;
	uint32_t page_index;
	unsigned copy;
	gendisk*raw;
	void*holder;
}shrink_log;

typedef struct f2fs_guard_open{
	filesystem*fs;
	file*root;
	optical_super*super;
}f2fs_guard_open;

typedef struct f2fs_sit_cursor{
	uint32_t address;
	uint8_t*page;
}f2fs_sit_cursor;

extern int f2fs_guard_open_view(gendisk*view,f2fs_guard_open*mount);
extern void f2fs_guard_close(f2fs_guard_open*mount);
extern int f2fs_guard_sit(optical_super*super,f2fs_sit_cursor*cursor,uint32_t seg,f2fs_sit_entry*entry);
extern int f2fs_guard_write(optical_super*super,uint32_t block,const void*page);
extern int f2fs_guard_refresh(optical_super*super,bool publish_super);
extern bool f2fs_guard_old_live(optical_super*super,uint32_t block);
extern int shrink_identity_check(gendisk*raw,const f2fs_shrink_identity*identity);
extern int shrink_hash(const void*data,size_t length,uint8_t*digest);
typedef int(*shrink_record_fn)(shrink_log*log,uint32_t index,unsigned kind,uint32_t block,
	uint16_t length,const uint8_t*digest,void*data);

extern uint32_t shrink_backup_at(const shrink_log*log,uint32_t block);
extern uint32_t shrink_page_crc(const uint8_t*page);
extern int shrink_raw_io(shrink_log*log,uint32_t block,void*buffer,size_t bytes,bool write);
extern int shrink_log_scan(shrink_log*log,shrink_record_fn visit,void*data);
extern int shrink_log_create(shrink_log*log);
extern int shrink_log_append(shrink_log*log,unsigned kind,uint32_t block,uint16_t length,const uint8_t*digest);
extern int shrink_log_discover(shrink_log*log);
enum shrink_validate_mode{
	SHRINK_VALIDATE_RESTORE,
	SHRINK_VALIDATE_AUTO,
	SHRINK_VALIDATE_SHRUNK,
	SHRINK_VALIDATE_ROLLED_BACK,
};
extern int shrink_log_validate(shrink_log*log,unsigned mode);

enum shrink_record_kind{
	SHRINK_REC_BACKUP=1,
	SHRINK_REC_INTENT,
	SHRINK_REC_COMPLETE,
	SHRINK_REC_FS_VERIFIED,
	SHRINK_REC_FS_ROLLED_BACK,
};

header_func sector_t shrink_sector(uint32_t block){return (sector_t)block*SHRINK_UNIT;}

#endif
