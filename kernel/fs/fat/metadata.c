/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"fat.h"
#include<kernel/time/timer.h>

typedef enum fat_metadata_offset{
	FAT_DIRENT_ATTRIBUTES=11,
	FAT_DIRENT_BIRTH_CENTISECONDS=13,
	FAT_DIRENT_BIRTH_TIME=14,
	FAT_DIRENT_BIRTH_DATE=16,
	FAT_DIRENT_ACCESS_DATE=18,
	FAT_DIRENT_MODIFY_TIME=22,
	FAT_DIRENT_MODIFY_DATE=24,
}fat_metadata_offset;

static bool leap_year(unsigned year){
	return !(year%4)&&(year%100||!(year%400));
}

static unsigned month_days(unsigned year,unsigned month){
	static const unsigned days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	return days[month-1]+(month==2&&leap_year(year));
}

static int decode_stamp(uint16_t date,uint16_t time,uint8_t fraction,int64_t*seconds,uint64_t*nanoseconds){
	unsigned year=1980+(date>>9),month=(date>>5)&15,day=date&31;
	unsigned hour=time>>11,minute=(time>>5)&63,second=(time&31)*2,i;
	uint64_t days=0;
	if(!date)RET(ENOENT);
	if(!month||month>12||!day||day>month_days(year,month)||hour>23||minute>59||second>59||fraction>199)RET(EIO);
	for(i=1970;i<year;i++)days+=365+leap_year(i);
	for(i=1;i<month;i++)days+=month_days(year,i);
	days+=day-1;
	*seconds=(int64_t)(days*86400+hour*3600+minute*60+second+fraction/100);
	*nanoseconds=(fraction%100)*10000000ULL;
	return 0;
}

static int encode_stamp(int64_t seconds,uint64_t nanoseconds,uint16_t*date,uint16_t*time,uint8_t*fraction){
	uint64_t days,inside;
	unsigned year=1970,month=1,length;
	if(seconds<315532800LL||seconds>4354819199LL)RET(EOVERFLOW);
	days=(uint64_t)seconds/86400;
	inside=(uint64_t)seconds%86400;
	while(days>=(length=365+leap_year(year)))days-=length,year++;
	while(days>=(length=month_days(year,month)))days-=length,month++;
	*date=(uint16_t)(((year-1980)<<9)|(month<<5)|(days+1));
	*time=(uint16_t)(((inside/3600)<<11)|(((inside%3600)/60)<<5)|((inside%60)/2));
	*fraction=(uint8_t)((seconds&1)*100+nanoseconds/10000000);
	return 0;
}

/*
 * The permissions a node on the media has. The media's own bits say
 * everybody may read and everybody may write; the mount's masks say
 * which of those bits are taken away.
 */
mode_t fat_node_mode(const fat_node*node){
	fat_super*sb;
	mode_t mode,mask;
	if(unlikely(!node))return 0;
	sb=node->sb;
	mode=node->directory?0555:0444;
	if(!(node->attr&FAT_ATTR_READ_ONLY)&&!sb->read_only)mode|=0222;
	mask=node->directory?sb->dmask:sb->fmask;
	return mode&~(mode_t)(mask&0777U);
}

/*
 * Who owns a file on the media: FAT keeps no owners of its own, so the
 * owner is the one the mount named, and the mode is the one the media
 * itself gives.
 */
int fat_get_perm(file*fo,file_perm*perm){
	fat_super*sb=fat_file_super(fo);
	if(unlikely(!fo||!perm))RET(EINVAL);
	memzero(perm,sizeof(*perm));
	if(unlikely(!sb))RET(EINVAL);
	perm->uid=sb->uid;
	perm->gid=sb->gid;
	perm->mode=fo->mode&07777;
	return 0;
}

typedef struct fat_allocation_reader{
	fat_super*super;
	uint64_t offset;
	size_t valid;
	uint8_t bytes[4096];
}fat_allocation_reader;

static int allocation_next(fat_allocation_reader*reader,uint32_t cluster,uint32_t*next){
	fat_super*sb=reader->super;
	uint64_t table_size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
	uint64_t table_start=((uint64_t)sb->first_fat_sector+(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
	uint64_t offset=sb->kind==FAT_KIND_12?cluster+cluster/2:(uint64_t)cluster*(sb->kind==FAT_KIND_16?2:4);
	size_t length=sb->kind==FAT_KIND_32?4:2,done=0;
	uint8_t entry[4];
	int r=fat_check_media(sb);
	if(r)return r;
	if(offset>table_size||length>table_size-offset)return EIO;
	while(done<length){
		if(!reader->valid||offset<reader->offset||offset-reader->offset>=reader->valid){
			reader->offset=offset/sizeof(reader->bytes)*sizeof(reader->bytes);
			reader->valid=0;
			size_t size=MIN(sizeof(reader->bytes),table_size-reader->offset);
			if((r=fat_raw_read(sb,table_start+reader->offset,reader->bytes,size)))return r;
			reader->valid=size;
		}
		size_t inside=offset-reader->offset,chunk=MIN(length-done,reader->valid-inside);
		memcpy(entry+done,reader->bytes+inside,chunk);
		done+=chunk,offset+=chunk;
	}
	if(sb->kind==FAT_KIND_12){
		uint32_t value=fat_get_le16(entry);
		*next=cluster&1?value>>4:value&0x0fff;
	}else if(sb->kind==FAT_KIND_16)*next=fat_get_le16(entry);
	else *next=fat_get_le32(entry)&0x0fffffff;
	return 0;
}

static int node_allocation(fat_node*node,uint64_t*allocated){
	fat_super*sb=node->sb;
	uint32_t cluster=node->start,next,count=0;
	/* One query owns its read window under the mount lock. Batch neighboring
	 * FAT entries without retaining stale allocation state across writes. */
	fat_allocation_reader*reader;
	int r=0;
	*allocated=0;
	if(node->root&&sb->kind!=FAT_KIND_32){
		*allocated=(uint64_t)sb->root_dir_sectors*sb->bytes_per_sector;
		return 0;
	}
	if(!cluster)return node->directory||node->size?EIO:0;
	if(!(reader=malloc(sizeof(*reader))))return ENOMEM;
	reader->super=sb;
	reader->valid=0;
	for(;;){
		if(++count>sb->data_clusters){
			r=ELOOP;
			break;
		}
		if(!fat_cluster_valid(sb,cluster)){
			r=EIO;
			break;
		}
		if((r=allocation_next(reader,cluster,&next)))break;
		if(fat_value_eoc(sb,next))break;
		if(fat_value_bad(sb,next)||fat_value_reserved(sb,next)){
			r=EIO;
			break;
		}
		cluster=next;
	}
	if(!r)*allocated=(uint64_t)count*sb->bytes_per_sector*sb->sectors_per_cluster;
	free(reader);
	return r;
}

static int entry_snapshot(fat_node*node,fat_node*parent,uint8_t raw[32]){
	int r;
	if(node->root)RET(ENOTSUP);
	if(node->unlinked)RET(ESTALE);
	memzero(parent,sizeof(*parent));
	parent->sb=node->sb;
	parent->directory=true;
	parent->start=node->parent_cluster;
	parent->root=!node->parent_cluster&&node->sb->kind!=FAT_KIND_32;
	if((r=fat_dir_slot_read(node->sb,parent,node->dir_index,raw)))return r;
	if(!raw[0]||raw[0]==0xe5||raw[FAT_DIRENT_ATTRIBUTES]==FAT_ATTR_LFN)RET(ESTALE);
	return 0;
}

int fat_file_get_short_name(file*fo,uint8_t out[11]){
	fat_node*node=fat_file_node(fo),parent;
	fat_super*sb=fat_file_super(fo);
	uint8_t raw[32];
	int r;
	if(!node||!sb||!out)return EINVAL;
	mutex_lock(&sb->lock);
	r=entry_snapshot(node,&parent,raw);
	if(!r)memcpy(out,raw,11);
	mutex_unlock(&sb->lock);
	return r;
}

static int check_request(fat_node*node,const file_metadata*metadata){
	uint16_t date,time;
	uint8_t fraction;
	int r;
	if(node->sb->read_only)RET(EROFS);
	if(node->root)RET(ENOTSUP);
	if(node->unlinked)RET(ESTALE);
	if(metadata->fields&FILE_METADATA_MODE)RET(EPERM);
	if(metadata->fields&FILE_METADATA_ACCESS){
		r=encode_stamp(metadata->times.access,metadata->times.access_nsec,&date,&time,&fraction);
		if(r)return r;
	}
	if(metadata->fields&FILE_METADATA_MODIFY){
		r=encode_stamp(metadata->times.modify,metadata->times.modify_nsec,&date,&time,&fraction);
		if(r)return r;
	}
	if(metadata->fields&FILE_METADATA_BIRTH){
		r=encode_stamp(metadata->birth,metadata->birth_nsec,&date,&time,&fraction);
		if(r)return r;
	}
	return 0;
}

int fat_file_get_metadata(file*fo,file_metadata*metadata){
	fat_node*node=fat_file_node(fo),parent;
	fat_super*sb=fat_file_super(fo);
	uint8_t raw[32];
	int r=0;
	if(unlikely(!node||!sb||!metadata))RET(EINVAL);
	mutex_lock(&sb->lock);
	memzero(metadata,sizeof(*metadata));
	metadata->fields=FILE_METADATA_MODE|FILE_METADATA_ATTRIBUTES|FILE_METADATA_ALLOCATION;
	if((r=node_allocation(node,&metadata->allocated_size)))goto out;
	metadata->mode=fat_node_mode(node);
	if(node->attr&FAT_ATTR_READ_ONLY)metadata->attributes|=FILE_ATTRIBUTE_READ_ONLY;
	if(node->attr&FAT_ATTR_HIDDEN)metadata->attributes|=FILE_ATTRIBUTE_HIDDEN;
	if(node->attr&FAT_ATTR_SYSTEM)metadata->attributes|=FILE_ATTRIBUTE_SYSTEM;
	if(node->attr&FAT_ATTR_ARCHIVE)metadata->attributes|=FILE_ATTRIBUTE_ARCHIVE;
	if(node->root)goto out;
	metadata->settable=FILE_METADATA_ALL&~FILE_METADATA_ALLOCATION;
	metadata->settable_attributes=FILE_ATTRIBUTE_ALL;
	if((r=entry_snapshot(node,&parent,raw)))goto out;
	r=decode_stamp(fat_get_le16(raw+FAT_DIRENT_ACCESS_DATE),0,0,&metadata->times.access,&metadata->times.access_nsec);
	if(!r)metadata->fields|=FILE_METADATA_ACCESS;
	else if(r!=ENOENT)goto out;
	r=decode_stamp(
		fat_get_le16(raw+FAT_DIRENT_MODIFY_DATE),fat_get_le16(raw+FAT_DIRENT_MODIFY_TIME),
		0,&metadata->times.modify,&metadata->times.modify_nsec
	);
	if(!r)metadata->fields|=FILE_METADATA_MODIFY;
	else if(r!=ENOENT)goto out;
	r=decode_stamp(
		fat_get_le16(raw+FAT_DIRENT_BIRTH_DATE),fat_get_le16(raw+FAT_DIRENT_BIRTH_TIME),
		raw[FAT_DIRENT_BIRTH_CENTISECONDS],&metadata->birth,&metadata->birth_nsec
	);
	if(!r)metadata->fields|=FILE_METADATA_BIRTH;
	else if(r!=ENOENT)goto out;
	r=0;
out:
	mutex_unlock(&sb->lock);
	return r;
}

int fat_file_check_metadata(file*fo,const file_metadata*metadata){
	fat_node*node=fat_file_node(fo);
	fat_super*sb=fat_file_super(fo);
	int r;
	if(unlikely(!node||!sb||!metadata))RET(EINVAL);
	mutex_lock(&sb->lock);
	r=check_request(node,metadata);
	mutex_unlock(&sb->lock);
	return r;
}

int fat_file_set_metadata(file*fo,const file_metadata*metadata){
	fat_node*node=fat_file_node(fo),parent;
	fat_super*sb=fat_file_super(fo);
	uint8_t raw[32],fraction,attr;
	uint16_t date,time;
	int r;
	if(unlikely(!node||!sb||!metadata))RET(EINVAL);
	mutex_lock(&sb->lock);
	if((r=check_request(node,metadata)))goto out;
	if((r=entry_snapshot(node,&parent,raw)))goto out;
	attr=node->attr;
	if(metadata->fields&FILE_METADATA_ATTRIBUTES){
		attr&=(uint8_t)~(FAT_ATTR_READ_ONLY|FAT_ATTR_HIDDEN|FAT_ATTR_SYSTEM|FAT_ATTR_ARCHIVE);
		if(metadata->attributes&FILE_ATTRIBUTE_READ_ONLY)attr|=FAT_ATTR_READ_ONLY;
		if(metadata->attributes&FILE_ATTRIBUTE_HIDDEN)attr|=FAT_ATTR_HIDDEN;
		if(metadata->attributes&FILE_ATTRIBUTE_SYSTEM)attr|=FAT_ATTR_SYSTEM;
		if(metadata->attributes&FILE_ATTRIBUTE_ARCHIVE)attr|=FAT_ATTR_ARCHIVE;
	}
	raw[FAT_DIRENT_ATTRIBUTES]=attr;
	if(metadata->fields&FILE_METADATA_ACCESS){
		encode_stamp(metadata->times.access,metadata->times.access_nsec,&date,&time,&fraction);
		fat_put_le16(raw+FAT_DIRENT_ACCESS_DATE,date);
	}
	if(metadata->fields&FILE_METADATA_MODIFY){
		encode_stamp(metadata->times.modify,metadata->times.modify_nsec,&date,&time,&fraction);
		fat_put_le16(raw+FAT_DIRENT_MODIFY_TIME,time);
		fat_put_le16(raw+FAT_DIRENT_MODIFY_DATE,date);
	}
	if(metadata->fields&FILE_METADATA_BIRTH){
		encode_stamp(metadata->birth,metadata->birth_nsec,&date,&time,&fraction);
		fat_put_le16(raw+FAT_DIRENT_BIRTH_TIME,time);
		fat_put_le16(raw+FAT_DIRENT_BIRTH_DATE,date);
		raw[FAT_DIRENT_BIRTH_CENTISECONDS]=fraction;
	}
	r=fat_dir_slot_write(sb,&parent,node->dir_index,raw);
	if(r)sb->read_only=true;
	else node->attr=attr,fo->mode=fat_node_mode(node);
out:
	mutex_unlock(&sb->lock);
	return r;
}

void fat_metadata_stamp_now(uint8_t raw[32]){
	timespec now;
	uint16_t date,time;
	uint8_t fraction;
	if(kernel_clock_gettime(CLOCK_REALTIME,&now)!=0)return;
	if(encode_stamp(now.tv_sec,(uint64_t)now.tv_nsec,&date,&time,&fraction)!=0)return;
	fat_put_le16(raw+FAT_DIRENT_BIRTH_TIME,time);
	fat_put_le16(raw+FAT_DIRENT_BIRTH_DATE,date);
	raw[FAT_DIRENT_BIRTH_CENTISECONDS]=fraction;
	fat_put_le16(raw+FAT_DIRENT_ACCESS_DATE,date);
	fat_put_le16(raw+FAT_DIRENT_MODIFY_TIME,time);
	fat_put_le16(raw+FAT_DIRENT_MODIFY_DATE,date);
}
