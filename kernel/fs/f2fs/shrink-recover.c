/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "shrink-guard.h"

typedef struct shrink_proof{
	uint8_t*backup,*current,*unknown;
	uint32_t pending;
	unsigned super_writes;
	bool verified_shrunk,verified_rolled_back;
}shrink_proof;

static void set_unknown(shrink_proof*p,uint32_t block,bool value){
	uint8_t mask=0x80U>>(block%8);
	if(value)p->unknown[block/8]|=mask;
	else p->unknown[block/8]&=~mask;
}

static int read_raw(shrink_log*log,uint32_t block,void*buf,size_t bytes){
	return shrink_raw_io(log,block,buf,bytes,false);
}

static int match_backup(shrink_log*log,shrink_proof*p,uint32_t block,const uint8_t*expected){
	uint8_t hash[32];
	int r=read_raw(log,shrink_backup_at(log,block),p->backup,SHRINK_CHUNK_BYTES);
	if(!r)r=shrink_hash(p->backup,SHRINK_CHUNK_BYTES,hash);
	if(!r&&memcmp(hash,expected,sizeof(hash)))r=EUCLEAN;
	if(!r&&!block){
		r=shrink_hash(p->backup,F2FS_BLOCK_SIZE,hash);
		if(!r&&memcmp(hash,log->identity.primary_sha256,sizeof(hash)))r=ESTALE;
	}
	if(!r)r=read_raw(log,block,p->current,SHRINK_CHUNK_BYTES);
	if(r)return r;
	for(unsigned i=0;i<SHRINK_CHUNK_BLOCKS;i++){
		size_t off=i*F2FS_BLOCK_SIZE;
		set_unknown(p,block+i,memcmp(p->backup+off,p->current+off,F2FS_BLOCK_SIZE)!=0);
	}
	return 0;
}

static int check_record(
	shrink_log*log,uint32_t index,unsigned kind,uint32_t block,uint16_t length,const uint8_t*digest,void*data
){
	shrink_proof*p=data;
	if(index<log->metadata_blocks/SHRINK_CHUNK_BLOCKS){
		if(kind!=SHRINK_REC_BACKUP||block!=index*SHRINK_CHUNK_BLOCKS||length!=SHRINK_CHUNK_BLOCKS)return EUCLEAN;
		return match_backup(log,p,block,digest);
	}
	if(length!=1||block>=log->metadata_blocks)return EUCLEAN;
	switch(kind){
	case SHRINK_REC_INTENT:
		if(p->pending!=UINT32_MAX)return EUCLEAN;
		p->pending=block;
		return 0;
	case SHRINK_REC_COMPLETE:{
		if(p->pending!=block)return EUCLEAN;
		p->pending=UINT32_MAX;
		if(block<2)p->super_writes|=1U<<block;
		if(!f2fs_test_bit(block,p->unknown))return 0;
		int r=read_raw(log,block,p->current,F2FS_BLOCK_SIZE);
		uint8_t hash[32];
		if(!r)r=shrink_hash(p->current,F2FS_BLOCK_SIZE,hash);
		if(!r&&!memcmp(hash,digest,sizeof(hash)))set_unknown(p,block,false);
		return r;
	}
	case SHRINK_REC_FS_VERIFIED:
		if(block||p->pending!=UINT32_MAX||p->verified_shrunk)return EUCLEAN;
		p->verified_shrunk=true;
		return 0;
	case SHRINK_REC_FS_ROLLED_BACK:
		if(block||p->pending!=UINT32_MAX||p->verified_rolled_back)return EUCLEAN;
		p->verified_rolled_back=true;
		return 0;
	default:
		return EUCLEAN;
	}
}

static int restore_block(shrink_log*log,uint32_t block,uint8_t*original,uint8_t*scratch,bool pending){
	int r=0;
	if(!pending)r=shrink_log_append(log,SHRINK_REC_INTENT,block,1,NULL);
	if(!r)r=blk_write_raw(log->raw,shrink_sector(block),original,F2FS_BLOCK_SIZE,log->holder);
	if(!r)r=blk_flush(log->raw);
	if(!r)r=read_raw(log,block,scratch,F2FS_BLOCK_SIZE);
	if(!r&&memcmp(original,scratch,F2FS_BLOCK_SIZE))r=EUCLEAN;
	uint8_t digest[32];
	if(!r)r=shrink_hash(scratch,F2FS_BLOCK_SIZE,digest);
	if(!r)r=shrink_log_append(log,SHRINK_REC_COMPLETE,block,1,digest);
	return r;
}

static int restore_metadata(shrink_log*log,shrink_proof*p){
	int r=0;
	if(p->pending!=UINT32_MAX){
		r=read_raw(log,shrink_backup_at(log,p->pending),p->backup,F2FS_BLOCK_SIZE);
		if(!r)r=restore_block(log,p->pending,p->backup,p->current,true);
	}
	for(uint32_t b=0;!r&&b<log->metadata_blocks;b+=SHRINK_CHUNK_BLOCKS){
		r=read_raw(log,shrink_backup_at(log,b),p->backup,SHRINK_CHUNK_BYTES);
		if(!r)r=read_raw(log,b,p->current,SHRINK_CHUNK_BYTES);
		for(uint32_t i=0;!r&&i<SHRINK_CHUNK_BLOCKS;i++){
			size_t off=i*F2FS_BLOCK_SIZE;
			if(b+i==p->pending||!memcmp(p->backup+off,p->current+off,F2FS_BLOCK_SIZE))continue;
			r=restore_block(log,b+i,p->backup+off,p->current+off,false);
		}
		if(!r)r=read_raw(log,b,p->current,SHRINK_CHUNK_BYTES);
		if(!r&&memcmp(p->backup,p->current,SHRINK_CHUNK_BYTES))r=EUCLEAN;
	}
	return r;
}

int shrink_log_validate(shrink_log*log,unsigned mode){
	shrink_proof p={
		.backup=malloc(SHRINK_CHUNK_BYTES),
		.current=malloc(SHRINK_CHUNK_BYTES),
		.unknown=zalloc(log->metadata_blocks/8),
		.pending=UINT32_MAX,
	};
	int r=ENOMEM;
	if(!p.backup||!p.current||!p.unknown)goto out;
	r=shrink_log_scan(log,check_record,&p);
	if(r)goto out;
	if(p.pending!=UINT32_MAX){
		if(mode!=SHRINK_VALIDATE_RESTORE){r=EUCLEAN;goto out;}
		set_unknown(&p,p.pending,false);
	}
	for(uint32_t i=0;i<log->metadata_blocks/8;i++)if(p.unknown[i]){r=ESTALE;goto out;}
	if(mode==SHRINK_VALIDATE_RESTORE)r=restore_metadata(log,&p);
	else if(mode==SHRINK_VALIDATE_SHRUNK){
		if(p.verified_shrunk)r=EALREADY;
		else if(p.super_writes!=3)r=EUCLEAN;
	}else if(mode==SHRINK_VALIDATE_ROLLED_BACK){
		if(p.verified_rolled_back)r=EALREADY;
	}else r=EINVAL;
out:
	free(p.backup);
	free(p.current);
	free(p.unknown);
	return r;
}

static int raw_operation(gendisk*raw,const f2fs_shrink_identity*identity,unsigned mode){
	int r=shrink_identity_check(raw,identity);
	if(r)return r;
	uint8_t digest[32],*page=NULL;
	bool have_digest=false;
	shrink_log log={.raw=raw,.identity=*identity};
	log.holder=&log;
	log.segments=malloc(SHRINK_MAX_SEGMENTS*sizeof(*log.segments));
	if(!log.segments)return ENOMEM;
	r=blk_claim_range(raw,log.holder,0,raw->capacity);
	if(r)goto out;
	r=shrink_log_discover(&log);
	if(!r&&mode==SHRINK_VALIDATE_AUTO){
		page=malloc(F2FS_BLOCK_SIZE);
		if(!page)r=ENOMEM;
		else{
			r=read_raw(&log,0,page,F2FS_BLOCK_SIZE);
			if(!r)r=shrink_hash(page,F2FS_BLOCK_SIZE,digest);
			if(!r){
				mode=memcmp(digest,identity->primary_sha256,sizeof(digest))?SHRINK_VALIDATE_SHRUNK:
					SHRINK_VALIDATE_ROLLED_BACK;
				have_digest=true;
			}
		}
	}
	if(!r)r=shrink_log_validate(&log,mode);
	if(!r&&mode!=SHRINK_VALIDATE_RESTORE){
		if(!page&&!(page=malloc(F2FS_BLOCK_SIZE)))r=ENOMEM;
		if(!r&&!have_digest){
			r=read_raw(&log,0,page,F2FS_BLOCK_SIZE);
			if(!r)r=shrink_hash(page,F2FS_BLOCK_SIZE,digest);
		}
		if(!r)r=shrink_log_append(&log,mode==SHRINK_VALIDATE_ROLLED_BACK?
			SHRINK_REC_FS_ROLLED_BACK:SHRINK_REC_FS_VERIFIED,0,1,digest);
	}
	free(page);
	blk_release_range(raw,log.holder,0,raw->capacity);
out:
	free(log.segments);
	free(log.page);
	return r;
}

int f2fs_shrink_guard_recover(gendisk*raw,const f2fs_shrink_identity*identity){
	return raw_operation(raw,identity,SHRINK_VALIDATE_RESTORE);
}

int f2fs_shrink_guard_mark_verified(gendisk*raw,const f2fs_shrink_identity*identity){
	return raw_operation(raw,identity,SHRINK_VALIDATE_AUTO);
}
