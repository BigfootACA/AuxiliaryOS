/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ext4.h"
#include<kernel/time/timer.h>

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
	r=ext_raw_read(sb,*offset,*raw,sb->inode_size);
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
	mutex_lock(&sb->lock);
	if((r=inode_snapshot(node,&raw,&offset)))goto out;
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

int ext_file_check_metadata(file*fo,const file_metadata*metadata){
	ext_node*node=ext_file_node(fo);
	ext_super*sb=ext_file_super(fo);
	uint8_t*raw;
	uint64_t offset;
	int r;
	if(unlikely(!node||!sb||!metadata))RET(EINVAL);
	mutex_lock(&sb->lock);
	if(!(r=inode_snapshot(node,&raw,&offset))){
		r=check_request(sb,raw,metadata);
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
	mode_t mode;
	timespec now;
	int r;
	if(unlikely(!node||!sb||!metadata))RET(EINVAL);
	mutex_lock(&sb->lock);
	if((r=inode_snapshot(node,&raw,&offset)))goto out;
	if((r=check_request(sb,raw,metadata)))goto free_raw;
	mode=node->mode;
	if(metadata->fields&FILE_METADATA_MODE)mode=(mode&S_IFMT)|(metadata->mode&07777);
	if(metadata->fields&FILE_METADATA_ATTRIBUTES){
		if(metadata->attributes&FILE_ATTRIBUTE_READ_ONLY)mode&=~0222;
		else if(!(mode&0222))mode|=S_IWUSR;
	}
	ext_put_le16(raw,(uint16_t)mode);
	if(metadata->fields&FILE_METADATA_ACCESS)
		encode_time(sb,raw,EXT_INODE_ATIME,EXT_INODE_ATIME_EXTRA,metadata->times.access,metadata->times.access_nsec);
	if(metadata->fields&FILE_METADATA_MODIFY)
		encode_time(sb,raw,EXT_INODE_MTIME,EXT_INODE_MTIME_EXTRA,metadata->times.modify,metadata->times.modify_nsec);
	if(metadata->fields&FILE_METADATA_BIRTH)
		encode_time(sb,raw,EXT_INODE_BTIME,EXT_INODE_BTIME_EXTRA,metadata->birth,metadata->birth_nsec);
	if(kernel_clock_gettime(CLOCK_REALTIME,&now)==0){
		if((r=check_time(sb,raw,EXT_INODE_CTIME,EXT_INODE_CTIME_EXTRA,now.tv_sec)))goto free_raw;
		encode_time(sb,raw,EXT_INODE_CTIME,EXT_INODE_CTIME_EXTRA,now.tv_sec,(uint64_t)now.tv_nsec);
	}
	r=ext_raw_write(sb,offset,raw,sb->inode_size);
	if(r)sb->read_only=true;
	else node->mode=(uint16_t)mode,fo->mode=mode&07777;
free_raw:
	free(raw);
out:
	mutex_unlock(&sb->lock);
	return r;
}

int ext_get_label(filesystem*fs,char*label,size_t capacity){
	ext_super*sb=fs?fs->userdata:NULL;
	size_t length;
	int r=0;
	if(unlikely(!sb||!label||!capacity))RET(EINVAL);
	mutex_lock(&sb->lock);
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
	mutex_lock(&sb->lock);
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
