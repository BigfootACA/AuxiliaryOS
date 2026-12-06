/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "shrink-guard.h"
#include "writer-private.h"

#define SHRINK_JOURNAL_MAGIC 0x314c4e4a53463246ULL
#define SHRINK_RECORD_MAGIC 0x31474f4c53463246ULL
#define SHRINK_RECORD_START 24U
#define SHRINK_RECORD_BYTES 48U

static uint32_t page_crc(const uint8_t*page){
	static const uint32_t table[16]={
		0x00000000,0x105ec76f,0x20bd8ede,0x30e349b1,
		0x417b1dbc,0x5125dad3,0x61c69362,0x7198540d,
		0x82f63b78,0x92a8fc17,0xa24bb5a6,0xb21572c9,
		0xc38d26c4,0xd3d3e1ab,0xe330a81a,0xf36e6f75,
	};
	uint32_t crc=UINT32_MAX;
	for(unsigned i=0;i<F2FS_CP_CHECKSUM;i++){
		crc^=page[i];
		crc=table[crc&15]^(crc>>4);
		crc=table[crc&15]^(crc>>4);
	}
	return ~crc;
}

int shrink_hash(const void*data,size_t size,uint8_t*digest){
	crypto_request req={
		.algorithm=CRYPTO_ALGORITHM_SHA256,
		.src=data,
		.length=size,
		.digest=digest,
		.digest_length=32,
	};
	return crypto_submit(&req);
}

int shrink_identity_check(gendisk*raw,const f2fs_shrink_identity*id){
	if(!raw||!id||id->new_blocks<F2FS_BLOCKS_PER_SEG||id->new_blocks%F2FS_BLOCKS_PER_SEG||
		id->old_blocks<=id->new_blocks||id->old_blocks>=F2FS_COMPRESS_ADDR||
		id->old_blocks>raw->capacity/SHRINK_UNIT)return EINVAL;
	if(raw->partition.scheme!=BLK_PARTITION_GPT||memcmp(raw->partition.unique_guid,id->partuuid,16)||
		memcmp(raw->partition.disk_guid,id->disk_guid,16))return ESTALE;
	uint8_t zero[16]={0};
	if(!memcmp(id->install_id,zero,16)||!memcmp(id->partuuid,zero,16)||!memcmp(id->disk_guid,zero,16))return EINVAL;
	if(raw->write_caching&&!raw->ops->flush)return EOPNOTSUPP;
	return 0;
}

static uint32_t page_at(const shrink_log*log,unsigned copy,uint32_t index){
	uint32_t slot=log->backup_count+copy*log->log_count;
	return log->segments[slot+index/F2FS_BLOCKS_PER_SEG]+index%F2FS_BLOCKS_PER_SEG;
}

uint32_t shrink_backup_at(const shrink_log*log,uint32_t block){
	return log->segments[block/F2FS_BLOCKS_PER_SEG]+block%F2FS_BLOCKS_PER_SEG;
}

int shrink_raw_io(shrink_log*log,uint32_t block,void*buffer,size_t bytes,bool write){
	uint8_t*p=buffer;
	size_t limit=128U*1024U;
	while(bytes){
		size_t n=MIN(limit,bytes);
		int r;
		if(write)r=blk_write_raw(log->raw,shrink_sector(block),p,n,log->holder);
		else r=blk_read_raw(log->raw,shrink_sector(block),p,n);
		if(r==E2BIG&&n>F2FS_BLOCK_SIZE){
			limit=(n/2/F2FS_BLOCK_SIZE)*F2FS_BLOCK_SIZE;
			continue;
		}
		if(r)return r;
		block+=n/F2FS_BLOCK_SIZE;
		p+=n;
		bytes-=n;
	}
	return 0;
}

static int write_flush(shrink_log*log,uint32_t block,const uint8_t*page){
	int r=blk_write_raw(log->raw,shrink_sector(block),page,F2FS_BLOCK_SIZE,log->holder);
	if(!r)r=blk_flush(log->raw);
	return r;
}

static void encode_header(const shrink_log*log,uint8_t*p,unsigned copy){
	const f2fs_shrink_identity*id=&log->identity;
	memzero(p,F2FS_BLOCK_SIZE);
	f2fs_put64(p,SHRINK_JOURNAL_MAGIC);
	f2fs_put32(p+8,1);
	f2fs_put32(p+12,SHRINK_HEADER_LIST);
	f2fs_put64(p+16,log->generation);
	memcpy(p+24,id->install_id,16);
	memcpy(p+40,id->partuuid,16);
	memcpy(p+56,id->disk_guid,16);
	f2fs_put64(p+72,id->old_blocks);
	f2fs_put64(p+80,id->new_blocks);
	memcpy(p+88,id->primary_sha256,32);
	f2fs_put32(p+120,log->metadata_blocks);
	f2fs_put32(p+124,log->backup_count);
	f2fs_put32(p+128,log->log_count);
	f2fs_put32(p+132,log->record_limit);
	f2fs_put32(p+136,log->records);
	f2fs_put64(p+144,log->cp_version);
	f2fs_put32(p+152,log->cp_crc);
	f2fs_put32(p+156,copy);
	for(unsigned i=0;i<log->backup_count+2*log->log_count;i++)
		f2fs_put32(p+SHRINK_HEADER_LIST+4*i,log->segments[i]);
	f2fs_put32(p+F2FS_CP_CHECKSUM,page_crc(p));
}

static int decode_header(shrink_log*log,const uint8_t*p,uint32_t at){
	const f2fs_shrink_identity*id=&log->identity;
	if(optical_le64(p)!=SHRINK_JOURNAL_MAGIC||memcmp(p+24,id->install_id,16)||memcmp(p+40,id->partuuid,16)||
		memcmp(p+56,id->disk_guid,16)||optical_le64(p+72)!=id->old_blocks||
		optical_le64(p+80)!=id->new_blocks||memcmp(p+88,id->primary_sha256,32))return ENOENT;
	if(optical_le32(p+8)!=1||optical_le32(p+12)!=SHRINK_HEADER_LIST||
		optical_le32(p+F2FS_CP_CHECKSUM)!=page_crc(p))return EUCLEAN;
	log->generation=optical_le64(p+16);
	log->metadata_blocks=optical_le32(p+120);
	log->backup_count=optical_le32(p+124);
	log->log_count=optical_le32(p+128);
	log->record_limit=optical_le32(p+132);
	log->records=optical_le32(p+136);
	log->cp_version=optical_le64(p+144);
	log->cp_crc=optical_le32(p+152);
	log->copy=optical_le32(p+156);
	uint64_t total=(uint64_t)log->backup_count+2ULL*log->log_count;
	if(!log->generation||log->copy>1||!log->metadata_blocks||log->metadata_blocks>=id->new_blocks||
		log->metadata_blocks%F2FS_BLOCKS_PER_SEG||log->backup_count!=log->metadata_blocks/F2FS_BLOCKS_PER_SEG||
		!log->log_count||total>SHRINK_MAX_SEGMENTS||log->records<log->metadata_blocks/SHRINK_CHUNK_BLOCKS||
		log->records>log->record_limit||
		log->record_limit>(log->log_count*F2FS_BLOCKS_PER_SEG-1U)*SHRINK_LOG_ENTRIES)return EUCLEAN;
	for(unsigned i=0;i<total;i++){
		uint32_t block=optical_le32(p+SHRINK_HEADER_LIST+4*i);
		if(block<id->new_blocks||block%F2FS_BLOCKS_PER_SEG||(uint64_t)block+F2FS_BLOCKS_PER_SEG>id->old_blocks||
			(i&&block<=log->segments[i-1]))return EUCLEAN;
		log->segments[i]=block;
	}
	return page_at(log,log->copy,0)==at?0:EUCLEAN;
}

static int record_page_read(shrink_log*log,unsigned copy,uint32_t index,uint8_t*page){
	int r=blk_read_raw(log->raw,shrink_sector(page_at(log,copy,1+index)),page,F2FS_BLOCK_SIZE);
	if(r)return r;
	uint32_t count=optical_le32(page+16),first=index*SHRINK_LOG_ENTRIES;
	if(optical_le64(page)!=SHRINK_RECORD_MAGIC||optical_le64(page+8)!=first+1U||
		count<MIN(log->records-first,SHRINK_LOG_ENTRIES)||count>SHRINK_LOG_ENTRIES||
		optical_le32(page+F2FS_CP_CHECKSUM)!=page_crc(page))return EUCLEAN;
	return 0;
}

int shrink_log_scan(shrink_log*log,shrink_record_fn visit,void*data){
	uint8_t*page=malloc(F2FS_BLOCK_SIZE);
	if(!page)return ENOMEM;
	int r=0;
	for(uint32_t i=0;i<log->records;i++){
		uint32_t slot=i%SHRINK_LOG_ENTRIES;
		if(!slot&&(r=record_page_read(log,log->copy,i/SHRINK_LOG_ENTRIES,page)))break;
		const uint8_t*p=page+SHRINK_RECORD_START+slot*SHRINK_RECORD_BYTES;
		if(optical_le64(p)!=i+1U){r=EUCLEAN;break;}
		if(visit&&(r=visit(log,i,optical_le16(p+14),optical_le32(p+8),optical_le16(p+12),p+16,data)))break;
	}
	free(page);
	return r;
}

int shrink_log_discover(shrink_log*log){
	uint32_t*segments=malloc(SHRINK_MAX_SEGMENTS*sizeof(uint32_t));
	uint8_t*page=malloc(F2FS_BLOCK_SIZE);
	if(!segments||!page){free(segments);free(page);return ENOMEM;}
	shrink_log candidate={.identity=log->identity,.segments=segments,.raw=log->raw,.holder=log->holder};
	f2fs_shrink_locator tail={.first=log->identity.new_blocks,.blocks=log->identity.old_blocks-log->identity.new_blocks};
	int r=ENOENT;
	for(uint32_t off=0;tail.blocks-off>=F2FS_BLOCKS_PER_SEG;off+=F2FS_BLOCKS_PER_SEG){
		uint32_t b=tail.first+off;
		int error=blk_read_raw(log->raw,shrink_sector(b),page,F2FS_BLOCK_SIZE);
		if(error){r=error;break;}
		error=decode_header(&candidate,page,b);
		if(!error&&candidate.generation>log->generation)error=shrink_log_scan(&candidate,NULL,NULL);
		if(error==ENOENT||error==EUCLEAN)continue;
		if(error){r=error;break;}
		if(candidate.generation<=log->generation)continue;
		uint32_t*saved=log->segments;
		*log=candidate;
		log->segments=saved;
		memcpy(saved,segments,(log->backup_count+2*log->log_count)*sizeof(*saved));
		r=0;
	}
	free(segments);
	free(page);
	return r;
}

static int publish(shrink_log*log){
	uint8_t*page=malloc(F2FS_BLOCK_SIZE);
	if(!page)return ENOMEM;
	int r=0;
	log->generation++;
	for(unsigned k=0;k<2&&!r;k++){
		unsigned copy=(log->generation+k)&1U;
		encode_header(log,page,copy);
		r=write_flush(log,page_at(log,copy,0),page);
	}
	free(page);
	return r;
}

static int append(shrink_log*log,unsigned kind,uint32_t block,uint16_t length,const uint8_t*digest,bool durable){
	if(log->records>=log->record_limit||log->generation==UINT64_MAX)return ENOBUFS;
	uint32_t index=log->records/SHRINK_LOG_ENTRIES,slot=log->records%SHRINK_LOG_ENTRIES;
	if(!log->page){
		log->page=malloc(F2FS_BLOCK_SIZE);
		if(!log->page)return ENOMEM;
		log->page_index=UINT32_MAX;
	}
	if(index!=log->page_index){
		if(slot){
			int r=record_page_read(log,log->copy,index,log->page);
			if(r)return r;
		}else{
			memzero(log->page,F2FS_BLOCK_SIZE);
			f2fs_put64(log->page,SHRINK_RECORD_MAGIC);
			f2fs_put64(log->page+8,log->records+1U);
		}
		log->page_index=index;
	}
	uint8_t*p=log->page+SHRINK_RECORD_START+slot*SHRINK_RECORD_BYTES;
	f2fs_put64(p,log->records+1U);
	f2fs_put32(p+8,block);
	f2fs_put16(p+12,length);
	f2fs_put16(p+14,kind);
	if(digest)memcpy(p+16,digest,32);
	else memzero(p+16,32);
	f2fs_put32(log->page+16,slot+1);
	f2fs_put32(log->page+F2FS_CP_CHECKSUM,page_crc(log->page));
	/* Publish a complete new generation on one copy before touching the other. */
	uint8_t*header=durable?malloc(F2FS_BLOCK_SIZE):NULL;
	if(durable&&!header)return ENOMEM;
	log->records++;
	if(durable)log->generation++;
	int r=0;
	for(unsigned k=0;k<2&&!r;k++){
		unsigned copy=(log->generation+k)&1U;
		r=write_flush(log,page_at(log,copy,index+1U),log->page);
		if(!r&&durable){
			encode_header(log,header,copy);
			r=write_flush(log,page_at(log,copy,0),header);
		}
	}
	free(header);
	return r;
}

int shrink_log_append(shrink_log*log,unsigned kind,uint32_t block,uint16_t length,const uint8_t*digest){
	return append(log,kind,block,length,digest,true);
}

int shrink_log_create(shrink_log*log){
	uint8_t*buf=malloc(SHRINK_CHUNK_BYTES);
	if(!buf)return ENOMEM;
	uint8_t digest[32],readback[32];
	int r=0;
	for(uint32_t block=0;!r&&block<log->metadata_blocks;block+=SHRINK_CHUNK_BLOCKS){
		uint32_t backup=shrink_backup_at(log,block);
		r=shrink_raw_io(log,block,buf,SHRINK_CHUNK_BYTES,false);
		if(!r)r=shrink_hash(buf,SHRINK_CHUNK_BYTES,digest);
		if(!r)r=shrink_raw_io(log,backup,buf,SHRINK_CHUNK_BYTES,true);
		if(!r)r=blk_flush(log->raw);
		if(!r)r=shrink_raw_io(log,backup,buf,SHRINK_CHUNK_BYTES,false);
		if(!r)r=shrink_hash(buf,SHRINK_CHUNK_BYTES,readback);
		if(!r&&memcmp(digest,readback,sizeof(digest)))r=EUCLEAN;
		if(!r)r=append(log,SHRINK_REC_BACKUP,block,SHRINK_CHUNK_BLOCKS,digest,false);
	}
	free(buf);
	if(!r)r=publish(log);
	return r;
}
