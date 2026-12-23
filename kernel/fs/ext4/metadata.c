/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ext4.h"
#include<kernel/time/timer.h>
#include<kernel/fs/disk-acl.h>
#include<kernel/task/perm.h>
#include<sys/xattr.h>

static int ext_scan_xattrs(const uint8_t*raw,size_t size,size_t first,
		size_t base,unsigned index,const char*name,void*value,size_t capacity,size_t*used){
	size_t pos=first,end,nlen,entry_size,offset,value_size;
	const uint8_t*entry;
	int result=ENODATA;
	while(true){
		if(pos>size||size-pos<4)return EIO;
		if(!ext_get_le32(raw+pos))break;
		if(size-pos<16)return EIO;
		entry=raw+pos;
		nlen=entry[0];
		entry_size=(16+nlen+3)&~(size_t)3;
		if(entry_size>size-pos||memchr(entry+16,0,nlen))return EIO;
		pos+=entry_size;
	}
	end=pos+4;
	for(pos=first;pos+4<end;pos+=entry_size){
		entry=raw+pos;
		nlen=entry[0];
		entry_size=(16+nlen+3)&~(size_t)3;
		value_size=ext_get_le32(entry+8);
		offset=ext_get_le16(entry+2);
		if(value_size>XATTR_SIZE_MAX)return EIO;
		if(!ext_get_le32(entry+4)&&value_size){
			if(offset>size-base||base+offset<end||
				value_size>size-base-offset||
				((value_size+3)&~(size_t)3)>size-base-offset)
				return EIO;
		}
	}
	if(name&&!strcmp(name,"capability")){
		bool found=false;
		for(pos=first;pos+4<end;pos+=entry_size){
			entry=raw+pos;
			nlen=entry[0];
			entry_size=(16+nlen+3)&~(size_t)3;
			if(entry[1]!=6||nlen!=10||memcmp(entry+16,name,10))continue;
			if(found)return EIO;
			found=true;
		}
	}
	for(pos=first;pos+4<end;pos+=entry_size){
		entry=raw+pos;
		nlen=entry[0];
		entry_size=(16+nlen+3)&~(size_t)3;
		value_size=ext_get_le32(entry+8);
		offset=ext_get_le16(entry+2);
		if(entry[1]!=index||(!nlen&&index==6))continue;
		if(name){
			if(strlen(name)!=nlen||memcmp(entry+16,name,nlen))continue;
			if(ext_get_le32(entry+4))
				return !strcmp(name,"capability")?EIO:EOPNOTSUPP;
			if(value&&capacity<value_size)return ERANGE;
			if(value&&value_size)memcpy(value,raw+base+offset,value_size);
			*used=value_size;
			return 0;
		}
		if(*used>XATTR_SIZE_MAX-(9+nlen+1))return E2BIG;
		if(value){
			if(*used>capacity||9+nlen+1>capacity-*used)return ERANGE;
			memcpy((char*)value+*used,"security.",9);
			memcpy((char*)value+*used+9,entry+16,nlen);
			((char*)value)[*used+9+nlen]=0;
		}
		*used+=9+nlen+1;
		result=0;
	}
	return result;
}

static int ext_security_xattr_locked(file*fo,unsigned index,const char*name,void*value,size_t size,
		size_t*len){
	ext_node*node=ext_file_node(fo);
	ext_super*sb=ext_file_super(fo);
	uint8_t*raw=NULL;
	uint64_t offset;
	size_t first;
	int r=ENODATA,one;
	if(!node||!sb||!len)return EINVAL;
	*len=0;
	raw=malloc(sb->inode_size);
	if(!raw){r=ENOMEM;goto out;}
	r=ext_inode_location(sb,node->ino,&offset,NULL,NULL);
	if(!r)r=ext_meta_read(sb,offset,raw,sb->inode_size);
	if(r)goto out;
	r=ENODATA;
	if(sb->inode_size>132){
		first=128+ext_get_le16(raw+128);
		if(first>sb->inode_size||first%4){r=EIO;goto out;}
		if(sb->inode_size-first>=4&&
			ext_get_le32(raw+first)==EXT_XATTR_MAGIC){
			if(sb->inode_size-first<8){r=EIO;goto out;}
			if(name&&!strcmp(name,"capability")&&node->file_acl){
				size_t used=0;
				one=ext_scan_xattrs(raw,sb->inode_size,first+4,first+4,
					6,name,NULL,0,&used);
				if(one!=ENODATA){
					uint8_t*block;
					if(one){r=one;goto out;}
					if(node->file_acl<sb->first_data_block||
						node->file_acl>=sb->blocks_count){r=EIO;goto out;}
					block=malloc(sb->block_size);
					if(!block){r=ENOMEM;goto out;}
					r=ext_block_read(sb,node->file_acl,block);
					if(!r)r=ext_xattr_csum_verify(sb,node->file_acl,block);
					if(!r&&(ext_get_le32(block)!=EXT_XATTR_MAGIC||
						!ext_get_le32(block+4)||ext_get_le32(block+8)!=1))r=EIO;
					if(!r)r=ext_scan_xattrs(block,sb->block_size,32,0,
						6,name,NULL,0,&used);
					free(block);
					if(r!=ENODATA){if(!r)r=EIO;goto out;}
				}
			}
			r=ext_scan_xattrs(raw,sb->inode_size,first+4,first+4,
				index,name,value,size,len);
			if(r!=ENODATA&&name)goto out;
			if(r!=ENODATA&&r)goto out;
		}
	}
	if(node->file_acl){
		free(raw);
		raw=NULL;
		if(node->file_acl<sb->first_data_block||
			node->file_acl>=sb->blocks_count){r=EIO;goto out;}
		raw=malloc(sb->block_size);
		if(!raw){r=ENOMEM;goto out;}
		r=ext_block_read(sb,node->file_acl,raw);
		if(r)goto out;
		r=ext_xattr_csum_verify(sb,node->file_acl,raw);
		if(r)goto out;
		if(ext_get_le32(raw)!=EXT_XATTR_MAGIC||
			!ext_get_le32(raw+4)||ext_get_le32(raw+8)!=1){
			r=EIO;
			goto out;
		}
		one=ext_scan_xattrs(raw,sb->block_size,32,0,index,name,value,size,len);
		r=one;
	}
	if(!name&&r==ENODATA)r=0;
out:
	free(raw);
	return r;
}

static int ext_security_xattr(file *fo, unsigned index, const char *name, void *value, size_t size,
			      size_t *len)
{
	ext_super *sb = ext_file_super(fo);
	int r;

	if (!sb)
		return EINVAL;
	mutex_lock_uninterruptible(&sb->lock);
	r = ext_security_xattr_locked(fo, index, name, value, size, len);
	mutex_unlock(&sb->lock);
	return r;
}

int ext_file_getxattr(file*fo,const char*name,void*value,size_t size,size_t*len){
	if(strncmp(name,"security.",9)||!name[9])return EOPNOTSUPP;
	return ext_security_xattr(fo,6,name+9,value,size,len);
}

int ext_file_listxattr(file*fo,char*list,size_t size,size_t*len){
	return ext_security_xattr(fo,6,NULL,list,size,len);
}

static int ext_read_acl_locked(file *fo, unsigned index, perm_acl **acl)
{
	uint8_t*data;
	size_t length=0,actual=0;
	int r;
	*acl=NULL;
	r = ext_security_xattr_locked(fo, index, "", NULL, 0, &length);
	if(r==ENODATA)return 0;
	if(r)return r;
	if(!length||length>XATTR_SIZE_MAX)return EIO;
	if(!(data=malloc(length)))return ENOMEM;
	r = ext_security_xattr_locked(fo, index, "", data, length, &actual);
	if(!r&&actual!=length)r=EIO;
	if(!r)r=fs_disk_acl_parse(data,length,acl);
	free(data);
	return r==EINVAL||r==E2BIG?EIO:r;
}

static int ext_acl_mode_check_locked(file *fo, mode_t mode)
{
	ext_node *node = ext_file_node(fo);
	perm_acl *acl = NULL;
	int r;
	if (!((node->mode ^ mode) & 0777))
		return 0;
	r = ext_read_acl_locked(fo, 2, &acl);
	if (!r && acl)
		r = EOPNOTSUPP;
	perm_acl_put(acl);
	return r;
}

int ext_file_get_perm(file*fo,file_perm*perm){
	ext_node*node=ext_file_node(fo);
	ext_super*sb=ext_file_super(fo);
	int r;
	if(!node||!sb||!perm)return EINVAL;
	mutex_lock_uninterruptible(&sb->lock);
	memzero(perm,sizeof(*perm));
	perm->uid=node->uid;
	perm->gid=node->gid;
	perm->mode=node->mode&07777;
	perm->owned=true;
	r=ext_read_acl_locked(fo,2,&perm->acl);
	if(!r&&perm->acl&&perm_acl_mode(perm->acl)!=(perm->mode&0777)){
		perm_acl_put(perm->acl);
		perm->acl=NULL;
		r=EIO;
	}
	mutex_unlock(&sb->lock);
	return r;
}

int ext_file_get_default_acl(file*fo,perm_acl**acl){
	ext_super *sb = ext_file_super(fo);
	int r;
	if (!sb || !acl)
		return EINVAL;
	mutex_lock_uninterruptible(&sb->lock);
	r = ext_read_acl_locked(fo, 3, acl);
	mutex_unlock(&sb->lock);
	return r;
}

int ext_file_set_perm(file*fo,unsigned what,const file_perm*perm){
	ext_node*node=ext_file_node(fo);
	ext_super*sb=ext_file_super(fo);
	uid_t uid,old_uid;
	gid_t gid,old_gid;
	mode_t mode,old_mode;
	uint16_t old_mode_disk;
	uint32_t old_ctime_nsec;
	int64_t old_ctime;
	bool tx=false;
	int r=0;
	if(!node||!sb||!perm)return EINVAL;
	if(what&FILE_PERM_ACL)return EOPNOTSUPP;
	mutex_lock_uninterruptible(&sb->lock);
	if(sb->read_only){r=EROFS;goto out;}
	old_uid=uid=node->uid;
	old_gid=gid=node->gid;
	old_mode_disk=node->mode,old_mode=fo->mode;
	mode=node->mode;
	if(what&FILE_PERM_OWNER)uid=perm->uid;
	if(what&FILE_PERM_GROUP)gid=perm->gid;
	if(what&FILE_PERM_MODE){
		r=ext_acl_mode_check_locked(fo,perm->mode);
		if(r)goto out;
		mode=(mode&S_IFMT)|(perm->mode&07777);
	}
	if(sb->inode_size<128&&(uid>UINT16_MAX||gid>UINT16_MAX)){
		r=EOVERFLOW;
		goto out;
	}
	if(sb->has_quota&&(what&(FILE_PERM_OWNER|FILE_PERM_GROUP))){
		if(unlikely((r=ext_quota_check_ids(sb,old_uid,old_gid,
			node->projid))!=0))goto out;
		if(unlikely((r=ext_quota_check_ids(sb,uid,gid,node->projid))!=0))goto out;
	}
	if((r=ext_txn_begin(sb))!=0)goto out;
	tx=true;
	old_ctime=node->ctime,old_ctime_nsec=node->ctime_nsec;
	node->uid=uid;
	node->gid=gid;
	node->mode=(uint16_t)mode;
	if(unlikely((r=ext_quota_transfer(node,old_uid,old_gid))!=0)){
		node->uid=old_uid;
		node->gid=old_gid;
		node->mode=old_mode_disk;
		goto out;
	}
	ext_inode_times_touch(node,false,true);
	r=ext_inode_sync(node);
	if(r){
		node->uid=old_uid;
		node->gid=old_gid;
		node->mode=old_mode_disk;
		node->ctime=old_ctime,node->ctime_nsec=old_ctime_nsec;
		fo->mode=old_mode;
	}else fo->mode=mode&07777;
out:
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_remove_cap_entry(uint8_t *raw,size_t size,size_t first,size_t base){
	uint8_t *copy;
	size_t src,dst,end,entry_size,value_size,value_offset,used=0;
	uint32_t hash=0;
	bool hashable=true;
	int r=ext_scan_xattrs(raw,size,first,base,6,"capability",NULL,0,&used);
	if(r)return r;
	copy=malloc(size);
	if(!copy)return ENOMEM;
	memcpy(copy,raw,size);
	memset(copy+first,0,size-first);
	src=dst=first;
	end=size;
	while(ext_get_le32(raw+src)){
		uint8_t *entry=raw+src;
		entry_size=(16+entry[0]+3)&~(size_t)3;
		if(entry[1]==6&&entry[0]==10&&!memcmp(entry+16,"capability",10)){
			src+=entry_size;
			continue;
		}
		value_size=ext_get_le32(entry+8);
		if(!ext_get_le32(entry+4)&&value_size){
			size_t aligned=(value_size+3)&~(size_t)3;
			if(aligned>end||end-aligned<base){r=EIO;goto out;}
			end-=aligned;
			value_offset=ext_get_le16(entry+2);
			memcpy(copy+end,raw+base+value_offset,value_size);
		}
		if(dst>end||entry_size>end-dst||end-dst-entry_size<4){r=EIO;goto out;}
		memcpy(copy+dst,entry,entry_size);
		if(!ext_get_le32(entry+4)&&value_size)
			ext_put_le16(copy+dst+2,(uint16_t)(end-base));
		if(first==32){
			uint32_t one=ext_get_le32(entry+12);
			if(!one)hashable=false;
			else if(hashable)hash=(hash<<16)^(hash>>16)^one;
		}
		dst+=entry_size;
		src+=entry_size;
	}
	if(first==32)ext_put_le32(copy+12,hashable?hash:0);
	memcpy(raw,copy,size);
	r=0;
out:
	free(copy);
	return r;
}

int ext_file_removexattr(file *fo,const char *name){
	ext_node *node=ext_file_node(fo);
	ext_super *sb=ext_file_super(fo);
	uint8_t *inode=NULL,*block=NULL;
	uint64_t offset,old_block,new_block=0;
	uint32_t refs=0;
	size_t first,used=0;
	bool tx=false;
	int in_inode=ENODATA,in_block=ENODATA,r;
	if(!name)return EINVAL;
	if(strcmp(name,"security.capability"))return EOPNOTSUPP;
	if(!node||!sb)return EINVAL;
	mutex_lock_uninterruptible(&sb->lock);
	if(sb->read_only){r=EROFS;goto out;}
	if(unlikely((r=ext_quota_check_ids(sb,node->uid,node->gid,
		node->projid))!=0))goto out;
	if((r=ext_txn_begin(sb))!=0)goto out;
	tx=true;
	inode=malloc(sb->inode_size);
	if(!inode){r=ENOMEM;goto out;}
	r=ext_inode_location(sb,node->ino,&offset,NULL,NULL);
	if(!r)r=ext_meta_read(sb,offset,inode,sb->inode_size);
	if(r)goto out;
	first=sb->inode_size;
	if(sb->inode_size>132){
		first=128+ext_get_le16(inode+128);
		if(first>sb->inode_size||first%4){r=EIO;goto out;}
		if(sb->inode_size-first>=4&&ext_get_le32(inode+first)==EXT_XATTR_MAGIC){
			if(sb->inode_size-first<8){r=EIO;goto out;}
			in_inode=ext_scan_xattrs(inode,sb->inode_size,first+4,first+4,
				6,"capability",NULL,0,&used);
			if(in_inode&&in_inode!=ENODATA){r=in_inode;goto out;}
		}
	}
	old_block=node->file_acl;
	if(old_block){
		if(!ext_data_block(sb,old_block)){r=EIO;goto out;}
		block=malloc(sb->block_size);
		if(!block){r=ENOMEM;goto out;}
		r=ext_block_read(sb,old_block,block);
		if(r)goto out;
		r=ext_xattr_csum_verify(sb,old_block,block);
		if(r)goto out;
		refs=ext_get_le32(block+4);
		if(ext_get_le32(block)!=EXT_XATTR_MAGIC||!refs||ext_get_le32(block+8)!=1){r=EIO;goto out;}
		in_block=ext_scan_xattrs(block,sb->block_size,32,0,6,"capability",NULL,0,&used);
		if(in_block&&in_block!=ENODATA){r=in_block;goto out;}
	}
	if(!in_inode&&!in_block){r=EIO;goto out;}
	if(!in_inode){
		r=ext_remove_cap_entry(inode,sb->inode_size,first+4,first+4);
		if(!r){
			ext_inode_times_touch(node,false,true);
			ext_inode_times_store(node,inode);
			node->csum_seed=ext_inode_csum_seed(sb,node->ino,
				ext_get_le32(inode+100));
			ext_inode_csum_set(node,inode);
			r=ext_meta_write(sb,offset,inode,sb->inode_size);
		}
		goto out;
	}
	if(in_block){r=ENODATA;goto out;}
	r=ext_remove_cap_entry(block,sb->block_size,32,0);
	if(r)goto out;
	ext_inode_times_touch(node,false,true);
	if(!ext_get_le32(block+32)){
		uint64_t old_sectors=node->sectors;
		node->file_acl=0;
		if(node->sectors>=sb->block_size/512U)node->sectors-=sb->block_size/512U;
		else node->sectors=0;
		r=ext_inode_sync(node);
		if(r){node->file_acl=old_block;node->sectors=old_sectors;goto out;}
	}else if(refs>1){
		r=ext_block_alloc(sb,&new_block);
		if(r)goto out;
		ext_put_le32(block+4,1);
		ext_xattr_csum_set(sb,new_block,block);
		r=ext_block_write(sb,new_block,block);
		if(r){ext_block_free(sb,new_block);goto out;}
		node->file_acl=new_block;
		r=ext_inode_sync(node);
		if(r){node->file_acl=old_block;goto out;}
	}else{
		ext_xattr_csum_set(sb,old_block,block);
		r=ext_block_write(sb,old_block,block);
		if(!r)r=ext_inode_sync(node);
		goto out;
	}
	if(refs>1){
		r=ext_block_read(sb,old_block,block);
		if(!r){
			ext_put_le32(block+4,refs-1);
			ext_xattr_csum_set(sb,old_block,block);
			r=ext_block_write(sb,old_block,block);
		}
	}else r=ext_block_free(sb,old_block);
out:
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	free(block);
	free(inode);
	mutex_unlock(&sb->lock);
	return r;
}

typedef enum ext_timestamp_offset{
	EXT_INODE_ATIME=8,
	EXT_INODE_CTIME=12,
	EXT_INODE_MTIME=16,
	EXT_INODE_EXTRA_SIZE=128,
	EXT_INODE_CTIME_EXTRA=132,
	EXT_INODE_MTIME_EXTRA=136,
	EXT_INODE_ATIME_EXTRA=140,
	EXT_INODE_BTIME=144,
	EXT_INODE_BTIME_EXTRA=148,
}ext_timestamp_offset;

static bool field_fits(ext_super*sb,const uint8_t*raw,unsigned offset){
	unsigned extra;
	if(offset<EXT_GOOD_OLD_INODE_SIZE)return offset+4<=sb->inode_size;
	if(sb->inode_size<EXT_INODE_EXTRA_SIZE+2)return false;
	extra=ext_get_le16(raw+EXT_INODE_EXTRA_SIZE);
	return offset+4<=sb->inode_size&&offset+4<=EXT_GOOD_OLD_INODE_SIZE+extra;
}

static int inode_snapshot(ext_node*node,uint8_t**raw,uint64_t*offset){
	ext_super*sb=node->sb;
	int r;
	*raw=NULL;
	if((r=ext_inode_location(sb,node->ino,offset,NULL,NULL)))return r;
	if(!(*raw=malloc(sb->inode_size)))RET(ENOMEM);
	r=ext_meta_read(sb,*offset,*raw,sb->inode_size);
	if(!r&&sb->inode_size>=EXT_INODE_EXTRA_SIZE+2){
		unsigned extra=ext_get_le16(*raw+EXT_INODE_EXTRA_SIZE);
		if(extra>sb->inode_size-EXT_GOOD_OLD_INODE_SIZE)r=EIO;
	}
	if(r){
		free(*raw);
		*raw=NULL;
	}
	return r;
}

static int decode_time(ext_super*sb,const uint8_t*raw,unsigned base,unsigned extra,int64_t*seconds,uint64_t*nanoseconds){
	uint32_t bits=0;
	*seconds=(int32_t)ext_get_le32(raw+base);
	if(field_fits(sb,raw,extra))bits=ext_get_le32(raw+extra);
	*seconds+=(int64_t)(bits&3)<<32;
	*nanoseconds=bits>>2;
	if(*nanoseconds>=1000000000)RET(EIO);
	return 0;
}

static int check_time(ext_super*sb,const uint8_t*raw,unsigned base,unsigned extra,int64_t seconds){
	int64_t maximum=INT32_MAX;
	if(!field_fits(sb,raw,base))RET(ENOTSUP);
	if(field_fits(sb,raw,extra))maximum+=(int64_t)3<<32;
	if(seconds<INT32_MIN||seconds>maximum)RET(EOVERFLOW);
	return 0;
}

static void encode_time(ext_super*sb,uint8_t*raw,unsigned base,unsigned extra,int64_t seconds,uint64_t nanoseconds){
	uint32_t epoch=(uint32_t)((seconds-(int32_t)seconds)>>32)&3;
	ext_put_le32(raw+base,(uint32_t)seconds);
	if(field_fits(sb,raw,extra))ext_put_le32(raw+extra,epoch|((uint32_t)nanoseconds<<2));
}

int ext_inode_times_load(ext_node*node,const uint8_t*raw){
	ext_super*sb=node?node->sb:NULL;
	uint64_t nanoseconds;
	int r;
	if(unlikely(!sb||!raw))RET(EINVAL);
	if((r=decode_time(sb,raw,EXT_INODE_ATIME,EXT_INODE_ATIME_EXTRA,
		&node->atime,&nanoseconds))!=0)RET(r);
	node->atime_nsec=(uint32_t)nanoseconds;
	if((r=decode_time(sb,raw,EXT_INODE_MTIME,EXT_INODE_MTIME_EXTRA,
		&node->mtime,&nanoseconds))!=0)RET(r);
	node->mtime_nsec=(uint32_t)nanoseconds;
	if((r=decode_time(sb,raw,EXT_INODE_CTIME,EXT_INODE_CTIME_EXTRA,
		&node->ctime,&nanoseconds))!=0)RET(r);
	node->ctime_nsec=(uint32_t)nanoseconds;
	node->has_btime=field_fits(sb,raw,EXT_INODE_BTIME);
	if(!node->has_btime)return 0;
	if((r=decode_time(sb,raw,EXT_INODE_BTIME,EXT_INODE_BTIME_EXTRA,
		&node->btime,&nanoseconds))!=0)RET(r);
	node->btime_nsec=(uint32_t)nanoseconds;
	return 0;
}

void ext_inode_times_store(const ext_node*node,uint8_t*raw){
	ext_super*sb=node?node->sb:NULL;
	if(!sb||!raw)return;
	encode_time(sb,raw,EXT_INODE_ATIME,EXT_INODE_ATIME_EXTRA,
		node->atime,node->atime_nsec);
	encode_time(sb,raw,EXT_INODE_MTIME,EXT_INODE_MTIME_EXTRA,
		node->mtime,node->mtime_nsec);
	encode_time(sb,raw,EXT_INODE_CTIME,EXT_INODE_CTIME_EXTRA,
		node->ctime,node->ctime_nsec);
	if(node->has_btime&&field_fits(sb,raw,EXT_INODE_BTIME))
		encode_time(sb,raw,EXT_INODE_BTIME,EXT_INODE_BTIME_EXTRA,
			node->btime,node->btime_nsec);
}

void ext_inode_times_touch(ext_node*node,bool modify,bool change){
	timespec now;
	if(!node||kernel_clock_gettime(CLOCK_REALTIME,&now)!=0)return;
	if(modify)node->mtime=now.tv_sec,node->mtime_nsec=(uint32_t)now.tv_nsec;
	if(change)node->ctime=now.tv_sec,node->ctime_nsec=(uint32_t)now.tv_nsec;
}

static int check_request(ext_super*sb,const uint8_t*raw,const file_metadata*metadata){
	timespec now;
	int r;
	if(sb->read_only)RET(EROFS);
	if(metadata->fields&FILE_METADATA_ATTRIBUTES&&metadata->attributes&~FILE_ATTRIBUTE_READ_ONLY)RET(ENOTSUP);
	if(metadata->fields&FILE_METADATA_ACCESS){
		r=check_time(sb,raw,EXT_INODE_ATIME,EXT_INODE_ATIME_EXTRA,metadata->times.access);
		if(r)return r;
	}
	if(metadata->fields&FILE_METADATA_MODIFY){
		r=check_time(sb,raw,EXT_INODE_MTIME,EXT_INODE_MTIME_EXTRA,metadata->times.modify);
		if(r)return r;
	}
	if(metadata->fields&FILE_METADATA_BIRTH){
		r=check_time(sb,raw,EXT_INODE_BTIME,EXT_INODE_BTIME_EXTRA,metadata->birth);
		if(r)return r;
	}
	if(kernel_clock_gettime(CLOCK_REALTIME,&now)==0){
		r=check_time(sb,raw,EXT_INODE_CTIME,EXT_INODE_CTIME_EXTRA,now.tv_sec);
		if(r)return r;
	}
	return 0;
}

void ext_inode_initialize_times(ext_super*sb,uint8_t*raw){
	timespec now;
	if(sb->inode_size>=160)ext_put_le16(raw+EXT_INODE_EXTRA_SIZE,32);
	if(kernel_clock_gettime(CLOCK_REALTIME,&now)!=0)return;
	if(check_time(sb,raw,EXT_INODE_ATIME,EXT_INODE_ATIME_EXTRA,now.tv_sec)!=0)return;
	encode_time(sb,raw,EXT_INODE_ATIME,EXT_INODE_ATIME_EXTRA,now.tv_sec,(uint64_t)now.tv_nsec);
	encode_time(sb,raw,EXT_INODE_MTIME,EXT_INODE_MTIME_EXTRA,now.tv_sec,(uint64_t)now.tv_nsec);
	encode_time(sb,raw,EXT_INODE_CTIME,EXT_INODE_CTIME_EXTRA,now.tv_sec,(uint64_t)now.tv_nsec);
	if(field_fits(sb,raw,EXT_INODE_BTIME))
		encode_time(sb,raw,EXT_INODE_BTIME,EXT_INODE_BTIME_EXTRA,now.tv_sec,(uint64_t)now.tv_nsec);
}

int ext_file_get_metadata(file*fo,file_metadata*metadata){
	ext_node*node=ext_file_node(fo);
	ext_super*sb=ext_file_super(fo);
	uint8_t*raw;
	uint64_t offset;
	int r;
	if(unlikely(!node||!sb||!metadata))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->txn_failed))r=EIO;
	else r=inode_snapshot(node,&raw,&offset);
	if(r)goto out;
	memzero(metadata,sizeof(*metadata));
	metadata->fields=FILE_METADATA_MODE|FILE_METADATA_ACCESS|FILE_METADATA_MODIFY|FILE_METADATA_ATTRIBUTES;
	metadata->fields|=FILE_METADATA_ALLOCATION;
	if(node->sectors>UINT64_MAX/512){
		r=EOVERFLOW;
		goto free_raw;
	}
	metadata->allocated_size=node->sectors*512;
	metadata->mode=node->mode&07777;
	metadata->settable_attributes=FILE_ATTRIBUTE_READ_ONLY;
	if(!(node->mode&0222))metadata->attributes=FILE_ATTRIBUTE_READ_ONLY;
	r=decode_time(sb,raw,EXT_INODE_ATIME,EXT_INODE_ATIME_EXTRA,&metadata->times.access,&metadata->times.access_nsec);
	if(!r)r=decode_time(sb,raw,EXT_INODE_MTIME,EXT_INODE_MTIME_EXTRA,&metadata->times.modify,&metadata->times.modify_nsec);
	if(!r)r=decode_time(sb,raw,EXT_INODE_CTIME,EXT_INODE_CTIME_EXTRA,&metadata->times.change,&metadata->times.change_nsec);
	if(r)goto free_raw;
	if(field_fits(sb,raw,EXT_INODE_BTIME)){
		metadata->fields|=FILE_METADATA_BIRTH;
		r=decode_time(sb,raw,EXT_INODE_BTIME,EXT_INODE_BTIME_EXTRA,&metadata->birth,&metadata->birth_nsec);
	}
	metadata->settable=metadata->fields&~FILE_METADATA_ALLOCATION;
free_raw:
	free(raw);
out:
	mutex_unlock(&sb->lock);
	return r;
}

static mode_t ext_metadata_mode(ext_node *node, const file_metadata *metadata)
{
	mode_t mode = node->mode;
	if (metadata->fields & FILE_METADATA_MODE)
		mode = (mode & S_IFMT) | (metadata->mode & 07777);
	if (metadata->fields & FILE_METADATA_ATTRIBUTES) {
		if (metadata->attributes & FILE_ATTRIBUTE_READ_ONLY)
			mode &= ~0222;
		else if (!(mode & 0222))
			mode |= S_IWUSR;
	}
	return mode;
}

int ext_file_check_metadata(file*fo,const file_metadata*metadata){
	ext_node*node=ext_file_node(fo);
	ext_super*sb=ext_file_super(fo);
	uint8_t*raw;
	uint64_t offset;
	int r;
	if(unlikely(!node||!sb||!metadata))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->txn_failed))r=EIO;
	else if(!(r=inode_snapshot(node,&raw,&offset))){
		r=check_request(sb,raw,metadata);
		if (!r)
			r = ext_acl_mode_check_locked(fo, ext_metadata_mode(node, metadata));
		free(raw);
	}
	mutex_unlock(&sb->lock);
	return r;
}

int ext_file_set_metadata(file*fo,const file_metadata*metadata){
	ext_node*node=ext_file_node(fo);
	ext_super*sb=ext_file_super(fo);
	uint8_t*raw;
	uint64_t offset;
	mode_t mode,old_mode;
	uint16_t old_mode_disk;
	timespec now;
	int64_t old_atime,old_mtime,old_ctime,old_btime;
	uint32_t old_atime_nsec,old_mtime_nsec,old_ctime_nsec,old_btime_nsec;
	bool old_has_btime;
	bool tx=false;
	int r;
	if(unlikely(!node||!sb||!metadata))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	if(unlikely(sb->txn_failed))r=EIO;
	else r=inode_snapshot(node,&raw,&offset);
	if(r)goto out;
	if((r=check_request(sb,raw,metadata)))goto free_raw;
	mode = ext_metadata_mode(node, metadata);
	r = ext_acl_mode_check_locked(fo, mode);
	if (r)
		goto free_raw;
	if((r=ext_txn_begin(sb))!=0)goto free_raw;
	tx=true;
	old_mode_disk=node->mode,old_mode=fo->mode;
	old_atime=node->atime,old_mtime=node->mtime;
	old_ctime=node->ctime,old_btime=node->btime;
	old_atime_nsec=node->atime_nsec,old_mtime_nsec=node->mtime_nsec;
	old_ctime_nsec=node->ctime_nsec,old_btime_nsec=node->btime_nsec;
	old_has_btime=node->has_btime;
	if(metadata->fields&FILE_METADATA_ACCESS){
		node->atime=metadata->times.access;
		node->atime_nsec=(uint32_t)metadata->times.access_nsec;
	}
	if(metadata->fields&FILE_METADATA_MODIFY){
		node->mtime=metadata->times.modify;
		node->mtime_nsec=(uint32_t)metadata->times.modify_nsec;
	}
	if(metadata->fields&FILE_METADATA_BIRTH){
		node->btime=metadata->birth;
		node->btime_nsec=(uint32_t)metadata->birth_nsec;
		node->has_btime=true;
	}
	if(kernel_clock_gettime(CLOCK_REALTIME,&now)==0){
		if((r=check_time(sb,raw,EXT_INODE_CTIME,EXT_INODE_CTIME_EXTRA,
			now.tv_sec)))goto restore;
		node->ctime=now.tv_sec,node->ctime_nsec=(uint32_t)now.tv_nsec;
	}
	node->mode=(uint16_t)mode;
	if((r=ext_inode_sync(node))!=0)goto restore;
	fo->mode=mode&07777;
	goto free_raw;
restore:
	node->mode=old_mode_disk,fo->mode=old_mode;
	node->atime=old_atime,node->mtime=old_mtime;
	node->ctime=old_ctime,node->btime=old_btime;
	node->atime_nsec=old_atime_nsec,node->mtime_nsec=old_mtime_nsec;
	node->ctime_nsec=old_ctime_nsec,node->btime_nsec=old_btime_nsec;
	node->has_btime=old_has_btime;
free_raw:
	free(raw);
out:
	if(tx){
		if(!r)r=ext_txn_commit(sb);
		else ext_txn_abort(sb,r);
	}
	mutex_unlock(&sb->lock);
	return r;
}

int ext_get_label(filesystem*fs,char*label,size_t capacity){
	ext_super*sb=fs?fs->userdata:NULL;
	size_t length;
	int r=0;
	if(unlikely(!sb||!label||!capacity))RET(EINVAL);
	mutex_lock_uninterruptible(&sb->lock);
	length=strnlen((const char*)sb->raw_super+120,16);
	if(length>=capacity)r=ENOSPC;
	else memcpy(label,sb->raw_super+120,length),label[length]=0;
	mutex_unlock(&sb->lock);
	return r;
}

int ext_set_label(filesystem*fs,const char*label){
	ext_super*sb=fs?fs->userdata:NULL;
	uint8_t saved[16];
	size_t length;
	int r;
	if(unlikely(!sb||!label))RET(EINVAL);
	if((length=strlen(label))>sizeof(saved))RET(ENAMETOOLONG);
	mutex_lock_uninterruptible(&sb->lock);
	if(sb->read_only){
		r=EROFS;
		goto out;
	}
	memcpy(saved,sb->raw_super+120,sizeof(saved));
	memzero(sb->raw_super+120,sizeof(saved));
	memcpy(sb->raw_super+120,label,length);
	r=ext_super_sync(sb,false);
	if(r)memcpy(sb->raw_super+120,saved,sizeof(saved));
out:
	mutex_unlock(&sb->lock);
	return r;
}
