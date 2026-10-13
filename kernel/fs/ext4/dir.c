/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ext directory records and VFS integration.
 */

#include"ext4.h"
#include<kernel/sections.h>
#include<kernel/initdata.h>

static uint32_t dir_rec_decode(ext_super*sb,uint16_t raw){
	if(sb->block_size<65536)return raw;
	if(raw==0xffff||raw==0)return 65536;
	return (raw&0xfffcU)|((uint32_t)(raw&3U)<<16);
}

static uint16_t dir_rec_encode(ext_super*sb,uint32_t len){
	if(sb->block_size<65536)return (uint16_t)len;
	if(len==65536)return 0xffff;
	return (uint16_t)((len&0xfffcU)|((len>>16)&3U));
}

static int dir_block(ext_node*dir,uint32_t logical,uint8_t*raw,uint64_t*physical){
	bool unwritten;
	int r=ext_map_block(dir,logical,false,physical,&unwritten);
	if(r)return r;
	if(unlikely(!*physical||unwritten))RET(EIO);
	return ext_block_read(dir->sb,*physical,raw);
}

static int dir_entry_parse(ext_node*dir,const uint8_t*raw,uint32_t logical,
	uint32_t offset,ext_dirloc*loc){
	ext_super*sb=dir->sb;
	uint32_t ino,rec,name_len;
	if(unlikely(offset>sb->block_size-8))RET(EIO);
	ino=ext_get_le32(raw+offset);
	rec=dir_rec_decode(sb,ext_get_le16(raw+offset+4));
	name_len=sb->has_filetype?raw[offset+6]:ext_get_le16(raw+offset+6);
	if(unlikely(rec<8||(rec&3)||rec>sb->block_size-offset||name_len>255||
		ext_dir_min_rec(name_len)>rec||(ino&&ino>sb->inode_count)))RET(EIO);
	if(loc){
		memzero(loc,sizeof(*loc));
		loc->ino=ino,loc->logical=logical,loc->offset=offset;
		loc->rec_len=rec,loc->name_len=(uint8_t)name_len;
		loc->file_type=sb->has_filetype?raw[offset+7]:EXT_FT_UNKNOWN;
		if(name_len)memcpy(loc->name,raw+offset+8,name_len);
		loc->name[name_len]=0;
	}
	return 0;
}

static int dir_scan(ext_node*dir,const char*find,size_t nth,ext_dirloc*out){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t blocks,physical;
	uint32_t logical,offset;
	size_t visible=0;
	ext_dirloc loc;
	int r=ENOENT;
	if(unlikely(!sb||!ext_node_is_dir(dir)||!out))RET(ENOTDIR);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	for(logical=0;logical<blocks;logical++){
		if(unlikely((r=dir_block(dir,logical,raw,&physical))!=0))goto done;
		for(offset=0;offset<sb->block_size;offset+=loc.rec_len){
			if(unlikely((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0))goto done;
			if(!loc.ino)continue;
			/* A metadata-csum tail is not a visible directory entry. */
			if(loc.file_type==0xde&&loc.name_len==0)continue;
			if(find){
				if(strlen(find)==loc.name_len&&!memcmp(find,loc.name,loc.name_len)){
					*out=loc,r=0;goto done;
				}
				continue;
			}
			if(!strcmp(loc.name,".")||!strcmp(loc.name,".."))continue;
			if(visible++==nth){*out=loc,r=0;goto done;}
		}
	}
	r=ENOENT;
done:
	free(raw);
	return r;
}

int ext_dir_find(ext_node*dir,const char*name,ext_dirloc*out){
	if(unlikely(!name||!name[0]))RET(EINVAL);
	return dir_scan(dir,name,0,out);
}

int ext_dir_nth(ext_node*dir,size_t index,ext_dirloc*out){
	return dir_scan(dir,NULL,index,out);
}

static void dir_entry_fill(ext_node*dir,uint8_t*at,uint32_t rec,const char*name,
	uint32_t ino,uint8_t type){
	size_t len=strlen(name);
	memzero(at,rec);
	ext_put_le32(at,ino),ext_put_le16(at+4,dir_rec_encode(dir->sb,rec));
	if(dir->sb->has_filetype)at[6]=(uint8_t)len,at[7]=type;
	else ext_put_le16(at+6,(uint16_t)len);
	memcpy(at+8,name,len);
}

/*
 * Htree leaves are ordinary ext directory blocks, so lookup can scan them
 * linearly. Before the first mutation, drop the index flag; the dx root then
 * remains harmless slack in the oversized ".." record until an insertion
 * splits that record. Linux will subsequently treat the directory as linear.
 */
static int dir_make_linear(ext_node*dir){
	uint32_t flags;
	int r;
	if(unlikely(!dir))RET(EINVAL);
	if(!(dir->flags&EXT_INDEX_FL))return 0;
	flags=dir->flags;
	dir->flags&=~EXT_INDEX_FL;
	if(unlikely((r=ext_inode_sync(dir))!=0))dir->flags=flags;
	return r;
}

int ext_dir_add(ext_node*dir,const char*name,uint32_t ino,uint8_t type,
	ext_dirloc*out){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t blocks,physical;
	uint32_t logical,offset,need,min,space;
	ext_dirloc loc,existing;
	int r;
	if(unlikely(!sb||!ext_node_is_dir(dir)||!name||!name[0]||!ino))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely(strlen(name)>255))RET(ENAMETOOLONG);
	r=ext_dir_find(dir,name,&existing);
	if(!r)RET(EEXIST);
	if(unlikely(r!=ENOENT))return r;
	if(unlikely((r=dir_make_linear(dir))!=0))return r;
	need=ext_dir_min_rec((unsigned)strlen(name));
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	for(logical=0;logical<blocks;logical++){
		if(unlikely((r=dir_block(dir,logical,raw,&physical))!=0))goto done;
		for(offset=0;offset<sb->block_size;offset+=loc.rec_len){
			if(unlikely((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0))goto done;
			if(!loc.ino&&loc.rec_len>=need){
				dir_entry_fill(dir,raw+offset,loc.rec_len,name,ino,type);
				if(unlikely((r=ext_block_write(sb,physical,raw))!=0))goto done;
				goto found;
			}
			if(!loc.ino)continue;
			min=ext_dir_min_rec(loc.name_len);
			space=loc.rec_len-min;
			if(space<need)continue;
			ext_put_le16(raw+offset+4,dir_rec_encode(sb,min));
			offset+=min;
			dir_entry_fill(dir,raw+offset,space,name,ino,type);
			if(unlikely((r=ext_block_write(sb,physical,raw))!=0))goto done;
			goto found;
		}
	}
	if(unlikely(blocks>UINT32_MAX)){r=EFBIG;goto done;}
	logical=(uint32_t)blocks;
	{
		bool unwritten;
		r=ext_map_block(dir,logical,true,&physical,&unwritten);
		if(r)goto done;
	}
	memzero(raw,sb->block_size);
	offset=0;
	dir_entry_fill(dir,raw,sb->block_size,name,ino,type);
	if(unlikely((r=ext_block_write(sb,physical,raw))!=0))goto done;
	dir->size=(uint64_t)(logical+1)*sb->block_size;
	if(unlikely((r=ext_inode_sync(dir))!=0))goto done;
found:
	if(out){
		memzero(out,sizeof(*out));
		out->ino=ino,out->logical=logical,out->offset=offset;
		out->rec_len=dir_rec_decode(sb,ext_get_le16(raw+offset+4));
		out->name_len=(uint8_t)strlen(name),out->file_type=type;
		strlcpy(out->name,name,sizeof(out->name));
	}
	r=0;
done:
	free(raw);
	return r;
}

int ext_dir_delete(ext_node*dir,const ext_dirloc*loc){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t physical;
	uint32_t offset=0,prev=UINT32_MAX;
	ext_dirloc cur;
	int r;
	if(unlikely(!sb||!loc||!ext_node_is_dir(dir)))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely((r=dir_make_linear(dir))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=dir_block(dir,loc->logical,raw,&physical);
	if(r)goto done;
	while(offset<sb->block_size){
		if(unlikely((r=dir_entry_parse(dir,raw,loc->logical,offset,&cur))!=0))goto done;
		if(offset==loc->offset)break;
		prev=offset,offset+=cur.rec_len;
	}
	if(unlikely(offset!=loc->offset||cur.ino!=loc->ino)){r=ENOENT;goto done;}
	if(prev!=UINT32_MAX){
		uint32_t prev_rec=dir_rec_decode(sb,ext_get_le16(raw+prev+4));
		ext_put_le16(raw+prev+4,dir_rec_encode(sb,prev_rec+cur.rec_len));
	}else ext_put_le32(raw+offset,0);
	r=ext_block_write(sb,physical,raw);
done:
	free(raw);
	return r;
}

int ext_dir_replace(ext_node*dir,const ext_dirloc*loc,uint32_t ino,uint8_t type){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t physical;
	ext_dirloc cur;
	int r;
	if(unlikely(!sb||!loc||!ino||!ext_node_is_dir(dir)))RET(EINVAL);
	if(unlikely(sb->read_only))RET(EROFS);
	if(unlikely((r=dir_make_linear(dir))!=0))RET(r);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	r=dir_block(dir,loc->logical,raw,&physical);
	if(!r)r=dir_entry_parse(dir,raw,loc->logical,loc->offset,&cur);
	if(!r&&unlikely(cur.ino!=loc->ino))r=ENOENT;
	if(!r){
		ext_put_le32(raw+loc->offset,ino);
		if(sb->has_filetype)raw[loc->offset+7]=type;
		r=ext_block_write(sb,physical,raw);
	}
	free(raw);
	return r;
}

int ext_dir_empty(ext_node*dir){
	ext_super*sb=dir?dir->sb:NULL;
	uint8_t*raw;
	uint64_t blocks,physical;
	uint32_t logical,offset;
	ext_dirloc loc;
	int r=0;
	if(unlikely(!sb||!ext_node_is_dir(dir)))RET(ENOTDIR);
	if(unlikely(!(raw=malloc(sb->block_size))))RET(ENOMEM);
	blocks=(dir->size+sb->block_size-1)/sb->block_size;
	for(logical=0;logical<blocks;logical++){
		if(unlikely((r=dir_block(dir,logical,raw,&physical))!=0))goto done;
		for(offset=0;offset<sb->block_size;offset+=loc.rec_len){
			if(unlikely((r=dir_entry_parse(dir,raw,logical,offset,&loc))!=0))goto done;
			if(!loc.ino||!strcmp(loc.name,".")||!strcmp(loc.name,"..")||
			   (loc.file_type==0xde&&!loc.name_len))continue;
			r=ENOTEMPTY;goto done;
		}
	}
done:
	free(raw);
	return r;
}

int ext_dir_set_parent(ext_node*dir,uint32_t parent){
	ext_dirloc loc;
	int r=ext_dir_find(dir,"..",&loc);
	if(r)return r;
	return ext_dir_replace(dir,&loc,parent,EXT_FT_DIR);
}

static uint8_t node_file_type(ext_node*node){
	if(ext_node_is_dir(node))return EXT_FT_DIR;
	if(ext_node_is_symlink(node))return EXT_FT_SYMLINK;
	return EXT_FT_REG_FILE;
}

static file_type node_vfs_type(ext_node*node){
	if(ext_node_is_dir(node))return FILE_FOLDER;
	if(ext_node_is_symlink(node))return FILE_SYMLINK;
	return FILE_NORMAL;
}

static int ext_open_cb(file*parent,file**out,const char*name,file_flag flag){
	ext_super*sb=ext_file_super(parent);
	ext_node*dir=ext_file_node(parent),*node=NULL;
	ext_dirloc loc;
	file*fo=NULL;
	int r;
	(void)flag;
	if(unlikely(!parent||!out||!name||!sb||!dir))RET(EINVAL);
	mutex_lock(&sb->lock);
	if(unlikely((r=ext_dir_find(dir,name,&loc))!=0))goto done;
	if(unlikely(!(node=ext_node_get(sb,loc.ino,dir->ino,name)))){r=EIO;goto done;}
	if(unlikely(!(fo=file_new_child(parent,name,node_vfs_type(node))))){r=ENOMEM;goto done;}
	ext_attach(fo,node),*out=fo,r=0;
done:
	if(node)ext_node_unref_locked(node);
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_symlink_store(ext_node*node,const char*target){
	ext_super*sb=node->sb;
	uint8_t raw[sizeof(node->block)];
	uint64_t physical;
	size_t len=strlen(target),done=0,chunk;
	uint32_t logical=0;
	unsigned i;
	bool unwritten;
	int r;
	if(len<sizeof(node->block)){
		memzero(raw,sizeof(raw));
		memcpy(raw,target,len+1);
		node->flags&=~EXT_EXTENTS_FL;
		for(i=0;i<EXT_N_BLOCKS;i++)node->block[i]=ext_get_le32(raw+i*4U);
		node->size=len,node->map_blocks=0,node->sectors=0;
		return ext_inode_sync(node);
	}
	while(done<len){
		if(unlikely((r=ext_map_block(node,logical++,true,&physical,&unwritten))!=0))
			return r;
		if(unlikely(unwritten))RET(EIO);
		chunk=MIN(len-done,(size_t)sb->block_size);
		if(unlikely((r=ext_raw_write(sb,physical*sb->block_size,
			target+done,chunk))!=0))return r;
		done+=chunk;
	}
	node->size=len;
	return ext_inode_sync(node);
}

static int ext_symlink_cb(file*parent,file**out,const char*name,const char*target){
	ext_super*sb=ext_file_super(parent);
	ext_node*dir=ext_file_node(parent),*node=NULL;
	ext_dirloc found;
	file*fo=NULL;
	int r;
	if(unlikely(!parent||!out||!name||!name[0]||!target||!target[0]||
		!sb||!dir))RET(EINVAL);
	*out=NULL;
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){r=EROFS;goto done;}
	r=ext_dir_find(dir,name,&found);
	if(!r){r=EEXIST;goto done;}
	if(unlikely(r!=ENOENT))goto done;
	if(unlikely(!(fo=file_new_child(parent,name,FILE_SYMLINK)))){r=ENOMEM;goto done;}
	if(unlikely((r=ext_inode_alloc(sb,S_IFLNK|0777,dir->ino,name,&node))!=0))goto done;
	if(unlikely((r=ext_symlink_store(node,target))!=0))goto rollback;
	if(unlikely((r=ext_dir_add(dir,name,node->ino,EXT_FT_SYMLINK,NULL))!=0))goto rollback;
	ext_attach(fo,node),*out=fo,fo=NULL,r=0;
	goto done;
rollback:
	node->links=0,node->unlinked=true;
done:
	if(fo)file_unref(fo);
	if(node)ext_node_unref_locked(node);
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_readlink_cb(file*fo,char*target,size_t len,size_t*used){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	uint8_t raw[sizeof(node->block)];
	uint64_t physical;
	size_t total=0,copy,inside;
	unsigned i;
	bool unwritten;
	int r=0;
	if(unlikely(!fo||!target||!len||!sb||!node))RET(EINVAL);
	if(used)*used=0;
	mutex_lock(&sb->lock);
	if(unlikely(!ext_node_is_symlink(node))){r=EINVAL;goto out;}
	copy=MIN(len,(size_t)MIN(node->size,(uint64_t)SIZE_MAX));
	if(ext_node_fast_symlink(node)){
		for(i=0;i<EXT_N_BLOCKS;i++)ext_put_le32(raw+i*4U,node->block[i]);
		memcpy(target,raw,copy),total=copy;
		goto out;
	}
	while(total<copy){
		if(unlikely(total/sb->block_size>UINT32_MAX)){r=EFBIG;break;}
		r=ext_map_block(node,(uint32_t)(total/sb->block_size),false,
			&physical,&unwritten);
		if(r)break;
		if(unlikely(!physical||unwritten)){r=EIO;break;}
		inside=total%sb->block_size;
		i=MIN(copy-total,(size_t)sb->block_size-inside);
		r=ext_raw_read(sb,physical*sb->block_size+inside,target+total,i);
		if(r)break;
		total+=i;
	}
out:
	if(used)*used=total;
	mutex_unlock(&sb->lock);
	return r;
}

static int init_new_directory(ext_node*node,uint32_t parent){
	ext_super*sb=node->sb;
	uint8_t*raw;
	uint64_t physical;
	bool unwritten;
	int r;
	if(unlikely((r=ext_map_block(node,0,true,&physical,&unwritten))!=0))RET(r);
	if(unlikely(!(raw=zalloc(sb->block_size))))RET(ENOMEM);
	dir_entry_fill(node,raw,ext_dir_min_rec(1),".",node->ino,EXT_FT_DIR);
	dir_entry_fill(node,raw+ext_dir_min_rec(1),
		sb->block_size-ext_dir_min_rec(1),"..",parent,EXT_FT_DIR);
	r=ext_block_write(sb,physical,raw);
	free(raw);
	if(r)return r;
	node->size=sb->block_size,node->map_blocks=1;
	return ext_inode_sync(node);
}

static int ext_create_cb(file*parent,file**out,const char*name,file_flag flag,mode_t mode){
	ext_super*sb=ext_file_super(parent);
	ext_node*dir=ext_file_node(parent),*node=NULL;
	ext_dirloc found;
	file*fo=NULL;
	bool directory=has_bit(flag,FILE_DIR);
	uint16_t disk_mode=(uint16_t)((mode&07777)|(directory?S_IFDIR:S_IFREG));
	int r;
	if(unlikely(!parent||!out||!name||!name[0]||!sb||!dir))RET(EINVAL);
	*out=NULL;
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){r=EROFS;goto done;}
	r=ext_dir_find(dir,name,&found);
	if(!r){r=EEXIST;goto done;}
	if(unlikely(r!=ENOENT))goto done;
	if(unlikely(directory&&dir->links==UINT16_MAX)){r=EMLINK;goto done;}
	if(unlikely(!(fo=file_new_child(parent,name,directory?FILE_FOLDER:FILE_NORMAL)))){
		r=ENOMEM;goto done;
	}
	if(unlikely((r=ext_inode_alloc(sb,disk_mode,dir->ino,name,&node))!=0))goto done;
	if(directory&&unlikely((r=init_new_directory(node,dir->ino))!=0))goto rollback;
	if(unlikely((r=ext_dir_add(dir,name,node->ino,node_file_type(node),NULL))!=0))goto rollback;
	if(directory){
		dir->links++;
		if(unlikely((r=ext_inode_sync(dir))!=0)){sb->read_only=true;goto done;}
	}
	ext_attach(fo,node),*out=fo,fo=NULL,r=0;
	goto done;
rollback:
	node->links=0,node->unlinked=true;
done:
	if(fo)file_unref(fo);
	if(node)ext_node_unref_locked(node);
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_close_cb(file*fo){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo);
	if(unlikely(!fo))RET(EINVAL);
	fo->userdata=NULL;
	if(!node)return 0;
	if(sb)mutex_lock(&sb->lock);
	ext_node_unref_locked(node);
	if(sb)mutex_unlock(&sb->lock);
	return 0;
}

static int ext_readdir_cb(file*fo,size_t index,char*name,size_t len){
	ext_super*sb=ext_file_super(fo);
	ext_node*dir=ext_file_node(fo);
	ext_dirloc loc;
	int r;
	if(unlikely(!fo||!name||!len||!sb||!dir))RET(EINVAL);
	mutex_lock(&sb->lock);
	r=ext_dir_nth(dir,index,&loc);
	if(!r)strlcpy(name,loc.name,len);
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_remove_cb(file*fo){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo),*dir;
	ext_dirloc loc;
	int r;
	if(unlikely(!fo||!sb||!node||node->ino==EXT_ROOT_INO))RET(EINVAL);
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){r=EROFS;goto out;}
	if(unlikely(node->unlinked)){r=ENOENT;goto out;}
	dir=fo->parent?ext_node_ref(ext_file_node(fo->parent)):NULL;
	if(unlikely(!dir||dir->sb!=sb)){r=EIO;goto put_dir;}
	r=ext_dir_find(dir,fo->name,&loc);
	if(!r&&loc.ino!=node->ino)r=ENOENT;
	if(!r&&ext_node_is_dir(node))r=ext_dir_empty(node);
	if(!r&&ext_node_is_dir(node)&&unlikely(!dir->links))r=EIO;
	if(!r)r=ext_dir_delete(dir,&loc);
	if(!r){
		if(ext_node_is_dir(node))node->links=0;
		else if(node->links)node->links--;
		node->unlinked=!node->links;
		r=ext_inode_sync(node);
		if(r)sb->read_only=true;
	}
	if(!r&&ext_node_is_dir(node)){
		if(dir->links)dir->links--;
		r=ext_inode_sync(dir);
	}
	put_dir:
	ext_node_unref_locked(dir);
out:
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_directory_cycle(ext_node*node,ext_node*target){
	ext_super*sb=node->sb;
	ext_node*cur;
	ext_dirloc dotdot;
	uint32_t ino=target->ino;
	unsigned walked=0;
	int r=0;
	if(!ext_node_is_dir(node))return 0;
	while(ino!=EXT_ROOT_INO){
		if(ino==node->ino)RET(EINVAL);
		if(unlikely(++walked>sb->inode_count))RET(ELOOP);
		if(unlikely(!(cur=ext_node_get(sb,ino,0,NULL))))RET(EIO);
		r=ext_dir_find(cur,"..",&dotdot);
		ext_node_unref_locked(cur);
		if(r)return r;
		if(unlikely(!dotdot.ino||dotdot.ino==ino))RET(EIO);
		ino=dotdot.ino;
	}
	return ino==node->ino?EINVAL:0;
}

static int ext_rename_cb(file*fo,file*folder,const char*name){
	ext_super*sb=ext_file_super(fo);
	ext_node*node=ext_file_node(fo),*new_dir=ext_file_node(folder);
	ext_node*old_dir=NULL,*victim=NULL;
	file*old_parent_file=NULL;
	ext_dirloc src,dst;
	bool published=false,cross;
	int r;
	if(unlikely(!fo||!folder||!name||!name[0]||!sb||!node||!new_dir||
		node->ino==EXT_ROOT_INO))RET(EINVAL);
	mutex_lock(&sb->lock);
	if(unlikely(sb->read_only)){r=EROFS;goto out;}
	if(unlikely((r=ext_directory_cycle(node,new_dir))!=0))goto out;
	old_dir=fo->parent?ext_node_ref(ext_file_node(fo->parent)):NULL;
	if(unlikely(!old_dir||old_dir->sb!=sb)){r=EIO;goto out;}
	if(unlikely((r=ext_dir_find(old_dir,fo->name,&src))!=0||src.ino!=node->ino)){
		if(!r)r=ENOENT;
		goto out;
	}
	cross=old_dir->ino!=new_dir->ino;
	r=ext_dir_find(new_dir,name,&dst);
	if(!r){
		if(dst.ino==node->ino&&!cross&&!strcmp(fo->name,name)){r=0;goto success;}
		if(unlikely(dst.ino==node->ino)){r=EINVAL;goto out;}
		if(unlikely(!(victim=ext_node_get(sb,dst.ino,new_dir->ino,name)))){r=EIO;goto out;}
		if(ext_node_is_dir(victim)!=ext_node_is_dir(node)){
			r=ext_node_is_dir(victim)?EISDIR:ENOTDIR;goto out;
		}
		if(ext_node_is_dir(victim)&&unlikely((r=ext_dir_empty(victim))!=0))goto out;
		if(unlikely(ext_node_is_dir(node)&&!old_dir->links)){r=EIO;goto out;}
		r=ext_dir_replace(new_dir,&dst,node->ino,node_file_type(node));
		if(!r){
			published=true;
			if(ext_node_is_dir(victim))victim->links=0;
			else if(victim->links)victim->links--;
			victim->unlinked=!victim->links;
			if(unlikely((r=ext_inode_sync(victim))!=0))goto corrupt;
		}
	}else if(r==ENOENT){
		if(unlikely(ext_node_is_dir(node)&&cross&&
			(!old_dir->links||new_dir->links==UINT16_MAX))){
			r=!old_dir->links?EIO:EMLINK;goto out;
		}
		r=ext_dir_add(new_dir,name,node->ino,node_file_type(node),&dst);
		if(!r)published=true;
	}
	if(unlikely(r))goto out;
	if(cross&&ext_node_is_dir(node)&&unlikely((r=ext_dir_set_parent(node,new_dir->ino))!=0))goto corrupt;
	if(unlikely((r=ext_dir_delete(old_dir,&src))!=0))goto corrupt;
	if(ext_node_is_dir(node)&&(cross||victim)){
		if(old_dir->links)old_dir->links--;
		if(cross&&!victim)new_dir->links++;
		if(unlikely((r=ext_inode_sync(old_dir))!=0))goto corrupt;
		if(cross&&unlikely((r=ext_inode_sync(new_dir))!=0))goto corrupt;
	}
	node->parent_ino=new_dir->ino;
	strlcpy(node->name,name,sizeof(node->name));
success:
	if(cross){
		old_parent_file=fo->parent;
		fo->parent=file_ref(folder);
	}
	strlcpy(fo->name,name,sizeof(fo->name));
	r=0;goto out;
corrupt:
	if(published){
		log_error("rename of inode %u was only partially committed",node->ino);
		sb->read_only=true;
	}
out:
	if(victim)ext_node_unref_locked(victim);
	if(old_dir)ext_node_unref_locked(old_dir);
	mutex_unlock(&sb->lock);
	if(old_parent_file)file_unref(old_parent_file);
	return r;
}

static int ext_move_cb(file*fo,file*folder){
	if(unlikely(!ext_file_node(fo)))RET(EINVAL);
	return ext_rename_cb(fo,folder,fo->name);
}

static int ext_sync_cb(filesystem*fs){
	ext_super*sb=fs?fs->userdata:NULL;
	int r;
	if(unlikely(!sb))RET(EINVAL);
	mutex_lock(&sb->lock);
	r=ext_super_sync(sb,false);
	if(!r)r=blk_flush(sb->disk);
	mutex_unlock(&sb->lock);
	return r;
}

static int ext_statfs_cb(filesystem*fs,struct statfs*st){
	ext_super*sb=fs?fs->userdata:NULL;
	if(unlikely(!sb||!st))RET(EINVAL);
	mutex_lock(&sb->lock);
	st->f_type=EXT_MAGIC;
	st->f_bsize=sb->block_size;
	st->f_frsize=sb->block_size;
	st->f_blocks=sb->blocks_count;
	st->f_bfree=sb->free_blocks;
	st->f_bavail=sb->free_blocks>sb->reserved_blocks?
		sb->free_blocks-sb->reserved_blocks:0;
	st->f_files=sb->inode_count;
	st->f_ffree=sb->free_inodes;
	st->f_namelen=255;
	if(sb->read_only)st->f_flags|=ST_RDONLY;
	mutex_unlock(&sb->lock);
	return 0;
}

#define EXT_DRIVER(_name) { \
	.name=_name,.sign=EXT_MAGIC,.requires_device=true,.fs_mount=ext_super_mount, \
	.fs_probe=ext_probe, \
	.fs_umount=ext_super_umount,.fs_sync=ext_sync_cb,.fs_statfs=ext_statfs_cb, \
	.fs_open=ext_open_cb, \
	.fs_create=ext_create_cb,.fs_close=ext_close_cb,.fs_remove=ext_remove_cb, \
	.fs_symlink=ext_symlink_cb,.fs_readlink=ext_readlink_cb, \
	.fs_move=ext_move_cb,.fs_rename=ext_rename_cb,.fs_read=ext_file_read, \
	.fs_write=ext_file_write,.fs_readdir=ext_readdir_cb, \
	.fs_truncate=ext_file_truncate,.fs_get_size=ext_file_get_size, \
}

fs_driver ext4_driver=EXT_DRIVER("ext4");
static fs_driver ext3_driver=EXT_DRIVER("ext3");
static fs_driver ext2_driver=EXT_DRIVER("ext2");
REGISTER_FILESYSTEM_DRIVER(ext4_driver);
REGISTER_FILESYSTEM_DRIVER(ext3_driver);
REGISTER_FILESYSTEM_DRIVER(ext2_driver);
