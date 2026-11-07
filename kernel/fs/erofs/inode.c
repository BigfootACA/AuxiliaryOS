/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"erofs.h"

#define EROFS_INODE_COMPACT_SIZE 32U
#define EROFS_INODE_EXTENDED_SIZE 64U
#define EROFS_XATTR_HEADER_SIZE 12U

typedef struct erofs_inode{
	uint8_t layout;
	uint32_t inode_size;
	uint32_t xattr_size;
	mode_t mode;
	uid_t uid;
	gid_t gid;
	uint64_t size;
	uint32_t raw_block;
	int64_t mtime;
	uint32_t mtime_nsec;
}erofs_inode;

static int erofs_inode_read(optical_super*super,uint64_t position,erofs_inode*inode){
	erofs_volume*volume=erofs_volume_of(super);
	uint8_t raw[EROFS_INODE_EXTENDED_SIZE];
	uint16_t format,xattr_count;
	int r;
	/* Inodes are slot aligned; an extended one may cross into the next block. */
	if((r=optical_read(super,position,raw,EROFS_INODE_COMPACT_SIZE)))return r;
	format=optical_le16(raw);
	xattr_count=optical_le16(raw+2);
	inode->layout=(uint8_t)((format>>1)&7U);
	inode->mode=optical_le16(raw+4);
	if(!(format&1U)){
		inode->uid=optical_le16(raw+24);
		inode->gid=optical_le16(raw+26);
	}else{
		inode->uid=optical_le32(raw+24);
		inode->gid=optical_le32(raw+28);
	}
	inode->raw_block=optical_le32(raw+16);
	inode->xattr_size=xattr_count?EROFS_XATTR_HEADER_SIZE+4U*(xattr_count-1U):0;
	if(!(format&1U)){
		inode->inode_size=EROFS_INODE_COMPACT_SIZE;
		inode->size=optical_le32(raw+8);
		inode->mtime=volume->epoch+optical_le32(raw+12);
		inode->mtime_nsec=volume->fixed_nsec;
		return 0;
	}
	if((r=optical_read(super,position+EROFS_INODE_COMPACT_SIZE,raw+EROFS_INODE_COMPACT_SIZE,EROFS_INODE_EXTENDED_SIZE-EROFS_INODE_COMPACT_SIZE)))return r;
	inode->inode_size=EROFS_INODE_EXTENDED_SIZE;
	inode->size=optical_le64(raw+8);
	inode->mtime=(int64_t)optical_le64(raw+32);
	inode->mtime_nsec=optical_le32(raw+40);
	return 0;
}

/* Uncompressed data: whole blocks from raw_block, then for inline files the tail after the inode. */
static int erofs_map_flat(optical_node*node,const erofs_inode*inode,uint64_t inode_end){
	erofs_volume*volume=erofs_volume_of(node->super);
	uint64_t blocks=(inode->size+volume->block_size-1U)>>volume->block_bits,full,tail;
	int r;
	if(!inode->size)return 0;
	if(inode->layout==EROFS_FLAT_INLINE)blocks--;
	full=MIN(blocks<<volume->block_bits,inode->size);
	tail=inode->size-full;
	if(full){
		if(inode->raw_block==EROFS_NULL_ADDR)return EIO;
		if((r=optical_node_extent(node,(uint64_t)inode->raw_block<<volume->block_bits,full,false)))return r;
	}
	if(!tail)return 0;
	if(inode->layout!=EROFS_FLAT_INLINE)return EIO;
	/* The inline tail never crosses a block boundary. */
	if((inode_end&(volume->block_size-1U))+tail>volume->block_size)return EIO;
	return optical_node_extent(node,inode_end,tail,false);
}

/* Directories and symlinks are small; read them whole so lookups need no further I/O. */
static int erofs_read_whole(optical_node*node,uint8_t**data){
	size_t done=0;
	int r;
	*data=NULL;
	if(node->size>EROFS_DIRECTORY_MAX)return EFBIG;
	if(!(*data=malloc(node->size?(size_t)node->size:1U)))return ENOMEM;
	if((r=optical_node_read(node,0,*data,(size_t)node->size,&done))||done!=node->size){
		free(*data);
		*data=NULL;
		return r?:EIO;
	}
	return 0;
}

static file_type erofs_file_type(mode_t mode){
	switch(mode&S_IFMT){
		case S_IFDIR:return FILE_FOLDER;
		case S_IFLNK:return FILE_SYMLINK;
		default:return FILE_NORMAL;
	}
}

int erofs_load(optical_super*super,uint64_t nid,optical_node**out){
	erofs_volume*volume=erofs_volume_of(super);
	erofs_inode inode;
	optical_node*node;
	uint64_t position,inode_end;
	uint8_t*data=NULL;
	int r;
	if(!out)return EINVAL;
	*out=NULL;
	if(nid>(super->bytes-volume->meta_offset)/EROFS_SLOT_SIZE)return EIO;
	position=volume->meta_offset+nid*EROFS_SLOT_SIZE;
	if((r=erofs_inode_read(super,position,&inode)))return r;
	inode_end=position+inode.inode_size+inode.xattr_size;
	if(!(node=optical_node_new(super,nid)))return ENOMEM;
	node->type=erofs_file_type(inode.mode);
	node->uid=inode.uid==UINT32_MAX?OPTICAL_OVERFLOW_ID:(uid_t)inode.uid;
	node->gid=inode.gid==UINT32_MAX?OPTICAL_OVERFLOW_ID:(gid_t)inode.gid;
	node->owner_valid=true;
	/* Device nodes, FIFOs and sockets have no data here; they read as empty files. */
	node->mode=node->type==FILE_NORMAL?S_IFREG|(inode.mode&07777):inode.mode;
	node->times.access=node->times.modify=node->times.change=inode.mtime;
	node->times.access_nsec=node->times.modify_nsec=node->times.change_nsec=inode.mtime_nsec;
	node->birth=inode.mtime;
	if(node->type==FILE_NORMAL&&!S_ISREG(inode.mode))goto done;
	switch(inode.layout){
		case EROFS_FLAT_PLAIN:
		case EROFS_FLAT_INLINE:
			r=erofs_map_flat(node,&inode,inode_end);
			break;
		case EROFS_COMPRESSED_FULL:
		case EROFS_COMPRESSED_COMPACT:
			node->size=inode.size;
			node->allocated=(uint64_t)inode.raw_block<<volume->block_bits;
			r=erofs_compressed_init(node,inode_end,inode.layout);
			break;
		default:
			r=ENOTSUP;
			break;
	}
	if(r)goto fail;
	if(node->type==FILE_FOLDER){
		if((r=erofs_read_whole(node,&data)))goto fail;
		node->inline_data=data;
		node->inline_size=(size_t)node->size;
	}else if(node->type==FILE_SYMLINK){
		if(node->size>=FILE_PATH_MAX){
			r=ENAMETOOLONG;
			goto fail;
		}
		if((r=erofs_read_whole(node,&data)))goto fail;
		if(!(node->link=malloc((size_t)node->size+1U))){
			free(data);
			r=ENOMEM;
			goto fail;
		}
		memcpy(node->link,data,(size_t)node->size);
		node->link[node->size]=0;
		free(data);
	}
done:
	*out=node;
	return 0;
fail:
	optical_node_put(node);
	return r;
}

/*
 * A directory block starts with its dirents; the first one's name offset
 * gives their count, names follow back to back, and the last name ends at
 * the block's end or a NUL. The cursor is the byte position of the next dirent.
 */
int erofs_next(optical_node*directory,uint64_t*cursor,optical_entry*entry){
	uint32_t block_size;
	if(!directory||!cursor||!entry||!directory->inline_data)return EINVAL;
	block_size=erofs_volume_of(directory->super)->directory_block_size;
	for(;;){
		uint64_t block=*cursor/block_size,base=block*block_size;
		const uint8_t*data=directory->inline_data+base,*dirent;
		size_t length,count,index,name,end;
		if(base>=directory->inline_size)return ENOENT;
		length=MIN((size_t)block_size,directory->inline_size-(size_t)base);
		if(length<EROFS_DIRENT_SIZE)return EIO;
		name=optical_le16(data+8);
		if(name<EROFS_DIRENT_SIZE||name>length||name%EROFS_DIRENT_SIZE)return EIO;
		count=name/EROFS_DIRENT_SIZE;
		index=(size_t)(*cursor-base)/EROFS_DIRENT_SIZE;
		if(index>=count){
			*cursor=base+block_size;
			continue;
		}
		*cursor=base+(index+1U)*EROFS_DIRENT_SIZE;
		dirent=data+index*EROFS_DIRENT_SIZE;
		name=optical_le16(dirent+8);
		if(index+1U<count)end=optical_le16(dirent+EROFS_DIRENT_SIZE+8);
		else{
			if(name>length)return EIO;
			end=name+strnlen((const char*)data+name,length-name);
		}
		if(name>=end||end>length||end-name>EROFS_NAME_LEN||end-name>=sizeof(entry->name))return EIO;
		if(end==name)return EIO;
		for(size_t at=name;at<end;at++)if(!data[at]||data[at]=='/')return EIO;
		memcpy(entry->name,data+name,end-name);
		entry->name[end-name]=0;
		if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
		entry->location=optical_le64(dirent)&EROFS_NID_MASK;
		return 0;
	}
}
