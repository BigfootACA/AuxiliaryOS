#include"../ext4.h"
#include<kernel/crypt/crypto.h>

static int extent_free_node(ext_node*node,const uint8_t*raw,size_t bytes,unsigned expected,bool free_children){
	uint16_t entries,depth,i;
	uint64_t block,start;
	uint32_t len,j;
	uint8_t*child=NULL;
	int first=0,r;
	if(unlikely((r=ext_extent_header(raw,bytes,expected,&entries,&depth))!=0))RET(r);
	if(!depth){
		for(i=0;i<entries;i++){
			const uint8_t*ex=raw+12+i*12;
			len=ext_get_le16(ex+4);
			if(len>0x8000U)len-=0x8000U;
			start=((uint64_t)ext_get_le16(ex+6)<<32)|ext_get_le32(ex+8);
			for(j=0;j<len;j++){
				if(unlikely(!ext_data_block(node->sb,start+j))){
					if(!first)first=EIO;
					continue;
				}
				r=ext_block_free(node->sb,start+j);
				if(r&&!first)first=r;
				else if(!r)ext_node_del_sector(node);
			}
		}
		return first;
	}
	if(unlikely(!(child=malloc(node->sb->block_size))))RET(ENOMEM);
	for(i=0;i<entries;i++){
		const uint8_t*ix=raw+12+i*12;
		block=((uint64_t)ext_get_le16(ix+8)<<32)|ext_get_le32(ix+4);
		if(unlikely(!ext_data_block(node->sb,block))){
			if(!first)first=EIO;
			continue;
		}
		if(unlikely((r=ext_block_read(node->sb,block,child))!=0)){
			if(!first)first=r;
			continue;
		}
		r=extent_free_node(node,child,node->sb->block_size,expected-1,true);
		if(r&&!first)first=r;
		if(free_children){
			r=ext_block_free(node->sb,block);
			if(r&&!first)first=r;
			else if(!r)ext_node_del_sector(node);
		}
	}
	free(child);
	return first;
}

static int extent_drop_all(ext_node*node){
	uint8_t raw[60],empty[60];
	uint16_t depth;
	int r;
	ext_extent_root_load(node,raw);
	depth=ext_get_le16(raw+6);
	if(depth)RET(ENOTSUP);
	memzero(empty,sizeof(empty));
	ext_put_le16(empty,EXT_EXT_MAGIC),ext_put_le16(empty+4,4);
	ext_extent_root_store(node,empty);
	if(unlikely((r=ext_inode_sync(node))!=0)){
		ext_extent_root_store(node,raw);
		return r;
	}
	r=extent_free_node(node,raw,sizeof(raw),depth,true);
	int sync_r=ext_inode_sync(node);
	if(!r)r=sync_r;
	return r;
}

static int extent_drop_tail(ext_node*node,uint64_t first){
	uint8_t raw[60];
	struct free_range{
		uint64_t physical;
		uint32_t first;
		uint32_t count;
	}ranges[4];
	uint16_t entries,depth,i,out=0;
	uint32_t logical,len,keep,j,nranges=0;
	uint64_t physical;
	bool unwritten;
	int r,first_error=0;
	ext_extent_root_load(node,raw);
	depth=ext_get_le16(raw+6);
	if(depth)RET(ENOTSUP);
	if(unlikely((r=ext_extent_header(raw,sizeof(raw),0,&entries,&depth))!=0))RET(r);
	for(i=0;i<entries;i++){
		uint8_t*ex=raw+12+i*12;
		logical=ext_get_le32(ex),len=ext_get_le16(ex+4);
		unwritten=len>0x8000U;
		if(unwritten)len-=0x8000U;
		physical=((uint64_t)ext_get_le16(ex+6)<<32)|ext_get_le32(ex+8);
		if((uint64_t)logical+len<=first){
			if(out!=i)memcpy(raw+12+out*12,ex,12);
			out++;
			continue;
		}
		keep=first>logical?(uint32_t)(first-logical):0;
		if(nranges<sizeof(ranges)/sizeof(ranges[0]))ranges[nranges++]=(struct free_range){
			.physical=physical,
			.first=keep,
			.count=len-keep,
		};
		if(keep){
			ext_put_le16(ex+4,(uint16_t)(keep+(unwritten?0x8000U:0)));
			if(out!=i)memcpy(raw+12+out*12,ex,12);
			out++;
		}
	}
	memzero(raw+12+out*12,(entries-out)*12);
	ext_put_le16(raw+2,out);
	ext_extent_root_store(node,raw);
	if(unlikely((r=ext_inode_sync(node))!=0))return r;
	for(i=0;i<nranges;i++)for(j=0;j<ranges[i].count;j++){
		r=ext_block_free(node->sb,ranges[i].physical+ranges[i].first+j);
		if(r&&!first_error)first_error=r;
		else if(!r)ext_node_del_sector(node);
	}
	r=ext_inode_sync(node);
	if(!first_error)first_error=r;
	return first_error;
}

int ext_drop_blocks(ext_node*node,uint64_t first,bool all){
	uint64_t old_blocks,l;
	int r=0,one;
	if(unlikely(!node||node->sb->read_only))RET(node&&node->sb->read_only?EROFS:EINVAL);
	if(ext_node_fast_symlink(node)){
		if(all)memzero(node->block,sizeof(node->block));
		node->map_blocks=0;
		return 0;
	}
	if(node->flags&EXT_EXTENTS_FL)
		r=all?extent_drop_all(node):extent_drop_tail(node,first);
	else if(all)r=ext_classic_drop_all(node);
	else{
		old_blocks=node->map_blocks;
		for(l=first;l<old_blocks;l++){
			if(l>UINT32_MAX){
				r=EFBIG;
				break;
			}
			one=ext_classic_clear_one(node,(uint32_t)l);
			if(one&&!r)r=one;
			if(one)break;
		}
		if(!r)r=ext_inode_sync(node);
	}
	if(!r)node->map_blocks=all?0:MIN(node->map_blocks,first);
	return r;
}

static int file_block_io(ext_node*node,fscrypt_inode_info*key,uint32_t logical,
	uint64_t physical,size_t inside,void*data,size_t length,bool write){
	ext_super*sb=node->sb;
	uint64_t physical_off=physical*sb->block_size;
	int r;
	if(!key){
		if(write)return ext_raw_write(sb,physical_off+inside,data,length);
		return ext_raw_read(sb,physical_off+inside,data,length);
	}
	uint8_t*bounce=malloc(sb->block_size);
	if(!bounce)return ENOMEM;
	if(!write||inside||length!=sb->block_size){
		r=ext_block_read(sb,physical,bounce);
		if(r)goto out;
		r=ext_crypt_block(node,key,logical,bounce,false);
		if(r)goto out;
	}
	if(write){
		memcpy(bounce+inside,data,length);
		r=ext_crypt_block(node,key,logical,bounce,true);
		if(!r)r=ext_raw_write(sb,physical_off,bounce,sb->block_size);
	}else memcpy(data,bounce+inside,length);
out:
	crypto_memzero(bounce,sb->block_size);
	free(bounce);
	return r;
}

struct encrypted_extent_run{
	uint32_t logical;
	uint64_t physical,count;
};

static int publish_encrypted_runs(ext_node*node,
	const struct encrypted_extent_run*runs,unsigned count){
	ext_super*sb=node->sb;
	int r;
	for(unsigned run=0;run<count;run++)
		if(!runs[run].count||runs[run].count-1U>UINT32_MAX-runs[run].logical)
			RET(EFBIG);
	if(!count)return 0;
	/* Persist ciphertext before publishing any initialized extent. */
	if((r=ext_flush_media(sb)))return r;
	for(unsigned run=0;run<count;run++)
		for(uint64_t i=0;i<runs[run].count;i++)
			if((r=ext_publish_file_block(node,
				runs[run].logical+(uint32_t)i,runs[run].physical+i)))return r;
	return ext_flush_media(sb);
}

static int file_zero_block_tail(ext_node*node,fscrypt_inode_info*key,
	uint32_t logical,uint64_t physical,size_t inside){
	ext_super*sb=node->sb;
	uint8_t*raw;
	int r;
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	if((r=ext_block_read(sb,physical,raw))!=0)goto out;
	if(key){
		if((r=ext_crypt_block(node,key,logical,raw,false))!=0)goto out;
		memzero(raw+inside,sb->block_size-inside);
		if((r=ext_crypt_block(node,key,logical,raw,true))!=0)goto out;
	}else memzero(raw+inside,sb->block_size-inside);
	if(!sb->journal_active||!sb->txn_depth)
		r=ext_raw_write(sb,physical*sb->block_size,raw,sb->block_size);
	else r=ext_block_write(sb,physical,raw);
out:
	if(raw)crypto_memzero(raw,sb->block_size);
	free(raw);
	return r;
}

static int ext_read_folio(struct address_space*m,folio*f){
	ext_node*node=m?m->private:NULL;
	ext_super*sb;
	fscrypt_inode_info*key=NULL;
	uint64_t offset,physical;
	size_t inside,chunk,done=0,limit;
	bool unwritten;
	int r=0;
	if(!node||!f||!(sb=node->sb))return EINVAL;
	offset=f->index<<PAGE_SIZE_BITS;
	memzero(page_to_virt(f),PAGE_SIZE);
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->txn_failed)){
		r=EIO;
		goto out;
	}
	if(offset>=node->size){
		r=ENXIO;
		goto out;
	}
	limit=MIN((uint64_t)PAGE_SIZE,node->size-offset);
	if((r=ext_crypt_prepare(node,true,&key)))goto out;
	while(done<limit){
		inside=(size_t)((offset+done)%sb->block_size);
		chunk=MIN(limit-done,(size_t)sb->block_size-inside);
		if(unlikely((offset+done)/sb->block_size>UINT32_MAX)){
			r=EFBIG;
			break;
		}
		r=ext_map_block(node,(uint32_t)((offset+done)/sb->block_size),
			false,&physical,&unwritten);
		if(r)break;
		if(!physical||unwritten)memzero((uint8_t*)page_to_virt(f)+done,chunk);
		else r=file_block_io(node,key,
			(uint32_t)((offset+done)/sb->block_size),physical,inside,
			(uint8_t*)page_to_virt(f)+done,chunk,false);
		if(r)break;
		done+=chunk;
	}
out:
	fscrypt_inode_destroy(key);
	mutex_unlock(&sb->lock);
	return r;
}

const struct address_space_operations ext_filemap_aops={
	.read_folio=ext_read_folio,
};

int ext_file_read(file*fo,void*buff,size_t len,size_t*done,off_t*pos){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	fscrypt_inode_info*key=NULL;
	uint64_t offset,left,physical;
	size_t total=0,inside,chunk;
	bool unwritten;
	off_t start=file_io_offset(fo,pos);
	int r=0;
	if(unlikely(!fo||!buff||!done||!sb||!node||start<0))RET(EINVAL);
	if(unlikely(ext_node_is_dir(node)))RET(EISDIR);
	if(unlikely(ext_node_is_symlink(node)))RET(EINVAL);
	*done=0;
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->txn_failed)){r=EIO;goto out;}
	if((r=ext_crypt_prepare(node,true,&key)))goto out;
	offset=(uint64_t)start;
	if(offset>=node->size)goto out;
	left=MIN((uint64_t)len,node->size-offset);
	while(total<left){
		inside=(size_t)(offset%sb->block_size);
		chunk=(size_t)MIN(left-total,(uint64_t)sb->block_size-inside);
		if(unlikely(offset/sb->block_size>UINT32_MAX)){
			r=EFBIG;
			break;
		}
		r=ext_map_block(node,(uint32_t)(offset/sb->block_size),false,&physical,&unwritten);
		if(r)break;
		if(!physical||unwritten)memzero((uint8_t*)buff+total,chunk);
		else{
			r=file_block_io(node,key,(uint32_t)(offset/sb->block_size),physical,
				inside,(uint8_t*)buff+total,chunk,false);
			if(r)break;
		}
		offset+=chunk;
		total+=chunk;
	}
	file_io_advance(fo,pos,total),*done=total;
out:
	fscrypt_inode_destroy(key);
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_zero_eof_gap(ext_node*node,fscrypt_inode_info*key,uint64_t write_pos){
	ext_super*sb=node->sb;
	uint64_t physical,eof=node->size,end;
	size_t inside,len;
	uint8_t*zero;
	bool unwritten;
	int r;
	if(write_pos<=eof||(inside=(size_t)(eof%sb->block_size))==0)return 0;
	end=MIN(write_pos,eof+(sb->block_size-inside));
	if(unlikely(eof/sb->block_size>UINT32_MAX))RET(EFBIG);
	r=ext_map_block(node,(uint32_t)(eof/sb->block_size),false,&physical,&unwritten);
	if(r||!physical||unwritten)return r;
	len=(size_t)(end-eof);
	if(unlikely(!(zero=zalloc(len))))RET(ENOMEM);
	r=file_block_io(node,key,(uint32_t)(eof/sb->block_size),physical,inside,zero,len,true);
	free(zero);
	return r;
}

int ext_file_write(
	file*fo,const void*buff,size_t len,size_t*done,off_t*pos
){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	fscrypt_inode_info*key=NULL;
	uint64_t offset,physical,end;
	struct encrypted_extent_run runs[4];
	uint64_t pending_physical=0,pending_count=0;
	uint32_t pending_logical=0;
	unsigned run_count=0;
	uint64_t old_size,old_map_blocks,old_sectors,old_quota_sectors;
	uint32_t old_block[EXT_N_BLOCKS];
	bool unwritten;
	bool pending=false;
	size_t total=0,inside,chunk;
	off_t start=file_io_offset(fo,pos);
	bool tx=false,tx_failed=false;
	int r=0,sync_r;
	if(unlikely(!fo||!buff||!done||!sb||!node||start<0))RET(EINVAL);
	if(unlikely(ext_node_is_dir(node)))RET(EISDIR);
	if(unlikely(ext_node_is_symlink(node)))RET(EINVAL);
	*done=0;
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->txn_failed)){
		r=EIO;
		goto out;
	}
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto out;
	}
	if(unlikely(ext_node_deep_extent(node))){
		r=ENOTSUP;
		goto out;
	}
	if((r=ext_crypt_prepare(node,true,&key)))goto out;
	if(!len)goto out;
	if(unlikely((r=ext_quota_check_ids(sb,node->uid,node->gid,
		node->projid))!=0))goto out;
	offset=(uint64_t)start;
	if(unlikely((uint64_t)len>UINT64_MAX-offset)){
		r=EFBIG;
		goto out;
	}
	end=offset+len;
	{
		uint64_t first=offset/sb->block_size;
		uint64_t last=(end-1U)/sb->block_size;
		uint64_t allocated=0,metadata=0;
		if(unlikely(first>UINT32_MAX||last>UINT32_MAX||last<first)){
			r=EFBIG;
			goto out;
		}
		/* Damage or an I/O error met here must be told apart like one met while writing. */
		if(unlikely((r=ext_txn_begin(sb))!=0))goto out;
		if(unlikely((r=ext_map_preflight(node,first,last-first+1U,
			&allocated,&metadata))!=0)){
			ext_txn_abort(sb,r);
			goto out;
		}
		if(unlikely((r=ext_txn_commit(sb))!=0))goto out;
		if(unlikely(allocated&&allocated+2U>sb->free_blocks)){
			r=ENOSPC;
			goto out;
		}
		if(allocated&&sb->has_quota&&node->quota_counted)metadata+=2U;
		if(unlikely((r=ext_txn_preflight(sb,metadata))!=0))goto out;
	}
	if(unlikely((r=ext_txn_begin(sb))!=0))goto out;
	tx=true;
	old_size=node->size,old_map_blocks=node->map_blocks;
	old_sectors=node->sectors,old_quota_sectors=node->quota_sectors;
	memcpy(old_block,node->block,sizeof(old_block));
	if(unlikely((r=ext_zero_eof_gap(node,key,offset))!=0))goto out;
	while(total<len){
		inside=(size_t)(offset%sb->block_size);
		chunk=MIN(len-total,(size_t)sb->block_size-inside);
		if(unlikely(offset/sb->block_size>UINT32_MAX)){
			r=EFBIG;
			break;
		}
		if(key){
			uint32_t logical=(uint32_t)(offset/sb->block_size);
			r=ext_map_file_block(node,logical,key,
				&physical,&unwritten);
			if(r)break;
			if(pending&&(!unwritten||logical!=pending_logical+pending_count||
				physical!=pending_physical+pending_count)){
				if(run_count>=ARRAY_SIZE(runs)){
					r=ENOTSUP;
					break;
				}
				runs[run_count++]=(struct encrypted_extent_run){
					pending_logical,pending_physical,pending_count};
				pending=false,pending_count=0;
			}
			r=file_block_io(node,key,logical,physical,inside,
				(uint8_t*)buff+total,chunk,true);
			if(!r&&unwritten){
				if(!pending){
					pending=true,pending_logical=logical,pending_physical=physical;
					pending_count=0;
				}
				pending_count++;
			}
		}else
			r=ext_write_mapped(node,(uint32_t)(offset/sb->block_size),inside,
				(const uint8_t*)buff+total,chunk);
		if(r)break;
		offset+=chunk,total+=chunk;
	}
	if(pending){
		if(run_count<ARRAY_SIZE(runs))
			runs[run_count++]=(struct encrypted_extent_run){
				pending_logical,pending_physical,pending_count};
		else if(!r)r=ENOTSUP;
	}
	if(run_count){
		sync_r=publish_encrypted_runs(node,runs,run_count);
		if(!r&&sync_r)r=sync_r;
	}
	if(total){
		if(offset>node->size)node->size=offset;
		ext_inode_times_touch(node,true,true);
		sync_r=ext_inode_sync(node);
		if(!r&&sync_r)r=sync_r;
	}
out:
	if(tx){
		if(!r){
			r=ext_txn_commit(sb);
			if(r)tx_failed=true;
		}else{
			ext_txn_abort(sb,r);
			tx_failed=true;
		}
	}
	if(tx_failed){
		node->size=old_size;
		node->map_blocks=old_map_blocks;
		node->sectors=old_sectors;
		node->quota_sectors=old_quota_sectors;
		memcpy(node->block,old_block,sizeof(old_block));
	}
	fscrypt_inode_destroy(key);
	mutex_unlock(&sb->lock);
	if(tx_failed){
		if(fo->f_mapping){
			int map_error=filemap_invalidate(fo->f_mapping);
			if(!r&&map_error)r=map_error;
			else if(map_error)
				log_warn("ext4: cannot invalidate failed write: %s",
					strerror(map_error));
		}
	}else if(!r&&total){
		if(fo->f_mapping)
			filemap_write_end_range(fo->f_mapping,(uint64_t)start,
				(uint64_t)start+total);
		file_io_advance(fo,pos,total),*done=total;
	}
	return r;
}

int ext_file_truncate(file*fo,uint64_t size){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	fscrypt_inode_info*key=NULL;
	uint64_t physical,first,old,tail;
	uint64_t old_map_blocks,old_sectors,old_quota_sectors;
	uint32_t old_block[EXT_N_BLOCKS];
	size_t inside;
	bool unwritten;
	bool tx=false,tx_failed=false;
	int r=0;
	if(unlikely(!fo||!sb||!node))RET(EINVAL);
	if(unlikely(ext_node_is_dir(node)))RET(EISDIR);
	if(unlikely(ext_node_is_symlink(node)))RET(EINVAL);
	if((r=filemap_truncate_lock(&node->mapping)))return r;
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->txn_failed)){
		r=EIO;
		goto out;
	}
	if(unlikely(sb->read_only)){
		r=EROFS;
		goto out;
	}
	if((r=ext_crypt_prepare(node,true,&key)))goto out;
	if(unlikely(ext_node_deep_extent(node))){
		r=ENOTSUP;
		goto out;
	}
	old=node->size;
	if(size==old)goto out;
	if(unlikely((r=ext_quota_check_ids(sb,node->uid,node->gid,
		node->projid))!=0))goto out;
	if(size&&(uint64_t)(size-1)/sb->block_size>UINT32_MAX){
		r=EFBIG;
		goto out;
	}
	tail=size/sb->block_size+(size%sb->block_size!=0);
	if(size&&size<old&&tail<node->map_blocks&&(node->flags&EXT_EXTENTS_FL)&&
		(node->block[1]>>16)){
		r=ENOTSUP;
		goto out;
	}
	if(unlikely((r=ext_txn_begin(sb))!=0))goto out;
	tx=true;
	old_map_blocks=node->map_blocks,old_sectors=node->sectors;
	old_quota_sectors=node->quota_sectors;
	memcpy(old_block,node->block,sizeof(old_block));
	if(size>old){
		if((r=ext_zero_eof_gap(node,key,size)))goto out;
		node->size=size;
		ext_inode_times_touch(node,true,true);
		r=ext_inode_sync(node);
		goto out;
	}
	inside=size%sb->block_size;
	if(inside){
		first=size/sb->block_size;
		if(unlikely(first>UINT32_MAX)){
			r=EFBIG;
			goto out;
		}
		r=ext_map_block(node,(uint32_t)first,false,&physical,&unwritten);
		if(r)goto out;
		if(physical&&!unwritten&&unlikely((r=file_zero_block_tail(node,key,
			(uint32_t)first,physical,inside))!=0))goto out;
	}
	/* Persist the safe short size before detaching and releasing blocks. */
	node->size=size;
	ext_inode_times_touch(node,true,true);
	if(unlikely((r=ext_inode_sync(node))!=0)){
		node->size=old;
		goto out;
	}
	if(!size||tail<node->map_blocks)r=ext_drop_blocks(node,tail,size==0);
out:
	if(tx){
		if(!r){
			r=ext_txn_commit(sb);
			if(r)tx_failed=true;
		}else{
			ext_txn_abort(sb,r);
			tx_failed=true;
		}
	}
	if(tx_failed){
		node->size=old;
		node->map_blocks=old_map_blocks;
		node->sectors=old_sectors;
		node->quota_sectors=old_quota_sectors;
		memcpy(node->block,old_block,sizeof(old_block));
	}
	fscrypt_inode_destroy(key);
	if(fo->f_mapping){
		int map_error=filemap_truncate_locked(fo->f_mapping,node->size);
		if(tx_failed)
			filemap_write_end_locked(fo->f_mapping,0,old);
		if(!r&&map_error)r=map_error;
		else if(map_error)
			log_warn("ext4: cannot truncate mapping: %s",strerror(map_error));
	}
	mutex_unlock(&sb->lock);
	filemap_truncate_unlock(&node->mapping);
	fo->mapping_truncate_done=true;
	return r;
}

int ext_file_get_size(file*fo,size_t*size){
	uint64_t wide=0;
	int r=ext_file_get_size64(fo,&wide);
	if(r)return r;
	if(wide>SIZE_MAX)RET(EOVERFLOW);
	*size=(size_t)wide;
	return 0;
}

int ext_file_get_size64(file*fo,uint64_t*size){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	int r=0;
	if(unlikely(!fo||!size||!sb||!node))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->txn_failed))r=EIO;
	else if(unlikely(node->size>SIZE_MAX))r=EOVERFLOW;
	else *size=(size_t)node->size;
	mutex_unlock(&sb->lock);
	return r;
}
