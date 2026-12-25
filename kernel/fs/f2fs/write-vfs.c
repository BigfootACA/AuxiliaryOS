/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "f2fs"
#include "writer-private.h"
#include <kernel/fs/fiemap.h>
#include <kernel/fs/f2fs-namespace.h>
#include <kernel/time/timer.h>
#include <kernel/core/log.h>

/* A VFS handle retains its inode number while another handle can commit a
 * replacement node. Read the selected NAT entry under the same lock that
 * publishes checkpoints. Never reuse an optical data cache across commits. */
typedef struct f2fs_view{
	file handle;
	f2fs_volume*locked;
}f2fs_view;

static int view_open(file*fo,f2fs_view*view){
	if(!fo||!fo->userdata)return EINVAL;
	optical_node*n=fo->userdata;
	f2fs_volume*v=f2fs_volume_of(n->super);
	view->handle=(file){.userdata=n,.type=fo->type};
	view->locked=NULL;
	if(!v->write_claim)return 0;
	int r=mutex_lock(&v->write_lock);
	if(r)return r;
	if(v->write_poisoned)r=EUCLEAN;
	else r=f2fs_load(n->super,n->location,&n);
	if(r){mutex_unlock(&v->write_lock);return r;}
	view->handle.userdata=n;
	view->locked=v;
	return 0;
}

static void view_close(f2fs_view*view){
	if(view->locked){
		optical_node_put(view->handle.userdata);
		mutex_unlock(&view->locked->write_lock);
	}
}

static struct f2fs_open*open_find(f2fs_volume*v,uint32_t ino){
	for(size_t i=0;i<v->open_count;i++)if(v->opens[i].ino==ino)return &v->opens[i];
	return NULL;
}

static int open_get(f2fs_volume*v,uint32_t ino){
	struct f2fs_open*open=open_find(v,ino);
	if(open){open->count++;return 0;}
	open=realloc(v->opens,(v->open_count+1)*sizeof(*open));
	if(!open)return ENOMEM;
	v->opens=open;
	v->opens[v->open_count++]=(struct f2fs_open){.ino=ino,.count=1};
	return 0;
}

/* Whether that was the last handle. */
static bool open_put(f2fs_volume*v,uint32_t ino){
	struct f2fs_open*open=open_find(v,ino);
	if(!open||--open->count)return false;
	*open=v->opens[--v->open_count];
	return true;
}

/* Free an unlinked inode nothing has open; what fails is left to the next mount. */
static int f2fs_reclaim_orphan(optical_super*super,uint32_t ino){
	f2fs_tx*tx;
	int r=f2fs_tx_begin_reclaim(super,&tx);
	if(r)return r;
	bool orphan=false;
	for(size_t i=0;i<tx->v->orphan_count;i++)if(tx->v->orphans[i]==ino)orphan=true;
	if(!orphan||open_find(tx->v,ino)){
		f2fs_tx_abort(tx);
		return 0;
	}
	if((r=f2fs_tx_remove_inode(tx,ino))||(r=f2fs_tx_orphan(tx,ino,false))){
		f2fs_tx_abort(tx);
		log_warn("cannot free unlinked inode %u: %s",ino,strerror(r));
		return r;
	}
	return f2fs_tx_commit(tx);
}

int f2fs_file_close(file*fo){
	optical_node*n=fo?fo->userdata:NULL;
	f2fs_volume*v=n?f2fs_volume_of(n->super):NULL;
	if(v&&v->write_claim){
		uint32_t ino=(uint32_t)n->location;
		(void)mutex_lock_uninterruptible(&v->write_lock);
		bool last=open_put(v,ino);
		mutex_unlock(&v->write_lock);
		if(last)(void)f2fs_reclaim_orphan(n->super,ino);
	}
	return optical_close(fo);
}

int f2fs_umount(filesystem*fs){
	optical_super*super=fs?fs->userdata:NULL;
	f2fs_volume*v=super?f2fs_volume_of(super):NULL;
	/* Leave no orphan behind: a clean checkpoint has none. */
	if(v&&v->write_claim)
		while(v->orphan_count){
			size_t left=v->orphan_count;
			if(f2fs_reclaim_orphan(super,v->orphans[0])||v->orphan_count>=left)break;
		}
	return optical_umount(fs);
}

static int f2fs_file_attach_inode(file*parent,const char*name,uint32_t ino,file**out){
	optical_node*parent_node=parent?parent->userdata:NULL;
	optical_node*node=NULL;
	f2fs_volume*volume;
	file*child;
	bool locked=false;
	int r;
	if(!parent_node||!out)return EINVAL;
	*out=NULL;
	if(!(volume=f2fs_volume_of(parent_node->super)))return EINVAL;
	if(volume->write_claim){
		if((r=mutex_lock(&volume->write_lock)))return r;
		locked=true;
		if(volume->write_poisoned){r=EUCLEAN;goto out;}
	}
	if((r=f2fs_load(parent_node->super,ino,&node)))goto out;
	if(!(child=file_new_child(parent,name,node->type))){
		r=ENOMEM;
		goto out;
	}
	if(locked&&(r=open_get(volume,ino))){
		file_unref(child);
		goto out;
	}
	child->userdata=optical_node_get(node);
	child->mode=node->mode;
	child->ino=node->ino;
	*out=child;
	r=0;
out:
	if(node)optical_node_put(node);
	if(locked)mutex_unlock(&volume->write_lock);
	return r;
}

static int f2fs_file_namespace_bind(optical_super*super,f2fs_ns_store*store,
	f2fs_ns_store_ops*ops){
	return f2fs_ns_store_bind(store,super,ops);
}

static int f2fs_file_parent_ino(file*parent,optical_node**node,uint32_t*ino){
	if(!parent||!node||!ino||parent->type!=FILE_FOLDER||!parent->userdata)return EINVAL;
	*node=parent->userdata;
	if((*node)->location>UINT32_MAX)return EOVERFLOW;
	*ino=(uint32_t)(*node)->location;
	return 0;
}

int f2fs_file_open(file*parent,file**out,const char*name,file_flag flags){
	optical_node*directory;
	f2fs_ns_store store;
	f2fs_ns_store_ops ops={0};
	f2fs_ns_entry entry;
	uint32_t ino;
	int r;
	if(!out||!name)return EINVAL;
	*out=NULL;
	if((r=f2fs_file_parent_ino(parent,&directory,&ino)))return r;
	f2fs_volume*volume=f2fs_volume_of(directory->super);
	if(!volume||!volume->write_claim){
		if(flags&FILE_WRITE)return EROFS;
		return optical_lookup(parent,directory,out,name);
	}
	if((r=f2fs_file_namespace_bind(directory->super,&store,&ops)))return r;
	if((r=f2fs_ns_lookup(&ops,ino,(const uint8_t*)name,strlen(name),&entry)))return r;
	return f2fs_file_attach_inode(parent,name,entry.ino,out);
}

int f2fs_file_create(file*parent,file**out,const char*name,file_flag flags,mode_t mode){
	optical_node*directory;
	f2fs_ns_store store;
	f2fs_ns_store_ops ops={0};
	f2fs_ns_inode created;
	uint32_t ino;
	int r;
	if(!out||!name)return EINVAL;
	*out=NULL;
	if((r=f2fs_file_parent_ino(parent,&directory,&ino)))return r;
	f2fs_volume*volume=f2fs_volume_of(directory->super);
	if(!volume||!volume->write_claim)return EROFS;
	if((r=f2fs_file_namespace_bind(directory->super,&store,&ops)))return r;
	r=f2fs_ns_create(&ops,ino,(const uint8_t*)name,strlen(name),mode,
		(flags&FILE_DIR)?F2FS_NS_CREATE_DIRECTORY:0,&created);
	if(r)return r;
	return f2fs_file_attach_inode(parent,name,created.ino,out);
}

int f2fs_file_symlink(file*parent,file**out,const char*name,const char*target){
	optical_node*directory;
	f2fs_ns_store store;
	f2fs_ns_store_ops ops={0};
	f2fs_ns_inode created;
	uint32_t ino;
	int r;
	if(!out||!name||!target)return EINVAL;
	*out=NULL;
	if((r=f2fs_file_parent_ino(parent,&directory,&ino)))return r;
	f2fs_volume*volume=f2fs_volume_of(directory->super);
	if(!volume||!volume->write_claim)return EROFS;
	if((r=f2fs_file_namespace_bind(directory->super,&store,&ops)))return r;
	r=f2fs_ns_symlink(&ops,ino,(const uint8_t*)name,strlen(name),
		(const uint8_t*)target,strlen(target),&created);
	if(r)return r;
	return f2fs_file_attach_inode(parent,name,created.ino,out);
}

int f2fs_file_link(file*source,file*parent,const char*name){
	optical_node*source_node=source?source->userdata:NULL;
	optical_node*directory;
	f2fs_ns_store store;
	f2fs_ns_store_ops ops={0};
	uint32_t parent_ino;
	int r;
	if(!source_node||!name)return EINVAL;
	if(source->type==FILE_FOLDER)return EPERM;
	if((r=f2fs_file_parent_ino(parent,&directory,&parent_ino)))return r;
	if(source_node->super!=directory->super)return EXDEV;
	if(source_node->location>UINT32_MAX)return EOVERFLOW;
	f2fs_volume*volume=f2fs_volume_of(directory->super);
	if(!volume||!volume->write_claim)return EROFS;
	if((r=f2fs_file_namespace_bind(directory->super,&store,&ops)))return r;
	return f2fs_ns_link(&ops,parent_ino,(const uint8_t*)name,strlen(name),
		(uint32_t)source_node->location);
}

int f2fs_file_remove(file*fo){
	optical_node*parent_node;
	optical_node*node;
	f2fs_ns_store store;
	f2fs_ns_store_ops ops={0};
	int r;
	if(!fo||!fo->userdata||!fo->parent||!fo->parent->userdata)return EINVAL;
	parent_node=fo->parent->userdata;
	node=fo->userdata;
	if(node->location>UINT32_MAX||parent_node->location>UINT32_MAX)return EOVERFLOW;
	if((r=f2fs_file_namespace_bind(node->super,&store,&ops)))return r;
	return f2fs_ns_unlink_expected(&ops,(uint32_t)parent_node->location,
		(const uint8_t*)fo->name,strlen(fo->name),(uint32_t)node->location,
		fo->type==FILE_FOLDER);
}

int f2fs_file_get_nlink(file*fo,unsigned*links){
	f2fs_view view;
	int r;
	if(!links)return EINVAL;
	if((r=view_open(fo,&view)))return r;
	f2fs_inode*inode=((optical_node*)view.handle.userdata)->private;
	*links=optical_le32(inode->raw+12U);
	view_close(&view);
	return 0;
}

static int f2fs_file_rename_to(file*fo,file*folder,const char*name,bool no_replace){
	optical_node*source,*old_parent,*new_parent;
	file*target=NULL;
	f2fs_ns_store store;
	f2fs_ns_store_ops ops={0};
	uint32_t target_ino=0;
	bool target_present=false;
	int r;
	if(!fo||!fo->userdata||!fo->parent||!fo->parent->userdata||
		!folder||!folder->userdata||!name)return EINVAL;
	source=fo->userdata;
	old_parent=fo->parent->userdata;
	new_parent=folder->userdata;
	if(source->super!=old_parent->super||source->super!=new_parent->super)return EXDEV;
	if(source->location>UINT32_MAX||old_parent->location>UINT32_MAX||
		new_parent->location>UINT32_MAX)return EOVERFLOW;
	r=f2fs_file_open(folder,&target,name,FILE_READ);
	if(!r){
		if(no_replace){r=EEXIST;goto out;}
		if(!target||!target->userdata){r=EIO;goto out;}
		if(((optical_node*)target->userdata)->location>UINT32_MAX){r=EOVERFLOW;goto out;}
		target_present=true;
		target_ino=(uint32_t)((optical_node*)target->userdata)->location;
		file_unref(target);
		target=NULL;
	}else if(r!=ENOENT)goto out;
	if((r=f2fs_file_namespace_bind(source->super,&store,&ops)))goto out;
	r=f2fs_ns_rename_expected_target(&ops,(uint32_t)old_parent->location,
		(const uint8_t*)fo->name,strlen(fo->name),(uint32_t)source->location,
		target_present,target_ino,(uint32_t)new_parent->location,
		(const uint8_t*)name,strlen(name));
	/* a replaced name nobody had open sees no close */
	if(!r&&target_present)(void)f2fs_reclaim_orphan(source->super,target_ino);
	/* the caller's handle follows its name; renaming onto a hard link moves nothing */
	if(!r&&(!target_present||target_ino!=(uint32_t)source->location)){
		if(name!=fo->name)strlcpy(fo->name,name,sizeof(fo->name));
		if(old_parent!=new_parent){
			file*previous=fo->parent;
			fo->parent=file_ref(folder);
			file_unref(previous);
		}
	}
out:
	if(target)file_unref(target);
	return r;
}

int f2fs_file_move(file*fo,file*folder){
	return fo?f2fs_file_rename_to(fo,folder,fo->name,false):EINVAL;
}

int f2fs_file_rename(file*fo,file*folder,const char*name,file*target,unsigned flags){
	if(flags&~FILE_RENAME_NOREPLACE)return ENOTSUP;
	if(target&&(flags&FILE_RENAME_NOREPLACE))return EEXIST;
	return f2fs_file_rename_to(fo,folder,name,flags&FILE_RENAME_NOREPLACE);
}

int f2fs_file_truncate(file*fo,uint64_t size){
	optical_node*node;
	f2fs_ns_store store;
	f2fs_ns_store_ops ops={0};
	int r;
	if(!fo||!fo->userdata)return EINVAL;
	node=fo->userdata;
	if(node->location>UINT32_MAX)return EOVERFLOW;
	if((r=f2fs_file_namespace_bind(node->super,&store,&ops)))return r;
	return f2fs_ns_truncate(&ops,(uint32_t)node->location,size);
}

int f2fs_file_readlink(file*fo,char*target,size_t capacity,size_t*used){
	if(!fo||!target||!used||fo->type!=FILE_SYMLINK)return EINVAL;
	*used=0;
	f2fs_view view;
	int r=view_open(fo,&view);
	if(r)return r;
	optical_node*node=view.handle.userdata;
	f2fs_inode*inode=node->private;
	if(!inode->encrypted){
		r=optical_readlink(&view.handle,target,capacity,used);
		goto out;
	}
	if(inode->size<18U||inode->size>=F2FS_BLOCK_SIZE){r=EUCLEAN;goto out;}
	uint8_t*payload=malloc(inode->size);
	if(!payload){r=ENOMEM;goto out;}
	f2fs_inode_crypt_ref*ref=NULL;
	r=f2fs_inode_crypt_from_node(node->super,NULL,(uint32_t)inode->ino,
		inode->raw,&ref);
	if(!r&&(inode->inline_flags&F2FS_INLINE_DATA)){
		size_t offset=F2FS_INODE_ADDR_OFFSET+inode->extra_bytes+4U;
		size_t end=F2FS_INODE_NID_OFFSET-inode->inline_xattr*4U;
		if(offset>end||inode->size>end-offset)r=EUCLEAN;
		else memcpy(payload,inode->raw+offset,inode->size);
	}else if(!r)r=f2fs_plain_read(inode,0,payload,inode->size);
	if(!r)r=f2fs_ns_decrypt_symlink_target(ref->info,payload,inode->size,
		target,capacity,used);
	f2fs_inode_crypt_put(ref);
	f2fs_free(payload,inode->size);
out:
	view_close(&view);
	return r;
}

int f2fs_file_read(file*fo,void*data,size_t len,size_t*done,off_t*pos){
	f2fs_view view;
	if(!done)return EINVAL;
	*done=0;
	int r=view_open(fo,&view);
	if(r)return r;
	off_t off=file_io_offset(fo,pos);
	optical_node*n=view.handle.userdata;
	f2fs_inode*inode=n->private;
	if(n->type==FILE_NORMAL&&inode->encrypted){
		if(off<0||(!data&&len))r=EINVAL;
		else if((uint64_t)off<inode->size&&len){
			size_t want=MIN(len,inode->size-(uint64_t)off);
			/* Bypass the optical plaintext cache so key removal applies
			 * immediately, including on an existing read-only handle. */
			f2fs_volume*v=f2fs_volume_of(n->super);
			if(view.locked||!(r=mutex_lock(&v->write_lock))){
				r=f2fs_crypt_read(inode,off,data,want);
				if(!view.locked)mutex_unlock(&v->write_lock);
				if(!r)*done=want;
			}
		}
	}else if(view.locked){
		if(off<0)r=EINVAL;
		else if(n->type==FILE_FOLDER)r=EISDIR;
		else if(n->type!=FILE_NORMAL)r=EINVAL;
		else r=optical_node_read(n,off,data,len,done);
	}else r=optical_file_read(fo,data,len,done,&off);
	file_io_advance(fo,pos,*done);
	view_close(&view);
	return r;
}

int f2fs_file_fiemap(file*fo,fiemap_ctx*ctx){
	f2fs_view view;
	int r=view_open(fo,&view);
	if(r)return r;
	optical_node*n=view.handle.userdata;
	f2fs_inode*inode=n?n->private:NULL;
	if(!inode||n->type!=FILE_NORMAL)r=EINVAL;
	else r=f2fs_inode_fiemap(inode,ctx);
	view_close(&view);
	return r;
}

int f2fs_file_size(file*fo,size_t*size){
	f2fs_view view;
	int r=view_open(fo,&view);
	if(r)return r;
	r=optical_file_size(&view.handle,size);
	view_close(&view);
	return r;
}

int f2fs_file_readdir(file*fo,size_t i,char*name,size_t size,file_dirent_info*info){
	if(!fo||!fo->userdata||!name||!size)return EINVAL;
	optical_node*node=fo->userdata;
	f2fs_volume*volume=f2fs_volume_of(node->super);
	if(!volume||!volume->write_claim)return optical_readdir(fo,i,name,size,info);
	if(node->location>UINT32_MAX)return EOVERFLOW;
	f2fs_ns_store store;
	f2fs_ns_store_ops ops={0};
	int r=f2fs_file_namespace_bind(node->super,&store,&ops);
	if(r)return r;
	return f2fs_ns_readdir(&ops,(uint32_t)node->location,i,name,size,info);
}

int f2fs_file_metadata(file*fo,file_metadata*metadata){
	f2fs_view view;
	int r=view_open(fo,&view);
	if(r)return r;
	r=optical_metadata(&view.handle,metadata);
	if(!r&&view.locked)metadata->attributes&=~FILE_ATTRIBUTE_READ_ONLY;
	view_close(&view);
	return r;
}

int f2fs_file_times(file*fo,file_times*times){
	f2fs_view view;
	int r=view_open(fo,&view);
	if(r)return r;
	r=optical_times(&view.handle,times);
	view_close(&view);
	return r;
}

int f2fs_file_perm(file*fo,file_perm*perm){
	f2fs_view view;
	int r=view_open(fo,&view);
	if(r)return r;
	r=optical_get_perm(&view.handle,perm);
	view_close(&view);
	return r;
}

int f2fs_file_statfs(filesystem*fs,struct statfs*st){
	optical_super*super=fs->userdata;
	f2fs_volume*v=f2fs_volume_of(super);
	if(!v||!v->write_claim)return optical_statfs(fs,st);
	int r=mutex_lock(&v->write_lock);
	if(r)return r;
	r=optical_statfs(fs,st);
	if(!r){
		st->f_flags&=~ST_RDONLY;
		st->f_bavail=st->f_bfree-MIN(st->f_bfree,v->root_reserved);
	}
	mutex_unlock(&v->write_lock);
	return r;
}

int f2fs_sync_volume(filesystem*fs){
	return fs?f2fs_writer_sync(fs->userdata):EINVAL;
}

int f2fs_file_write(file*fo,const void*data,size_t len,size_t*done,off_t*pos){
	if(!fo||!fo->userdata||!done||(!data&&len))return EINVAL;
	*done=0;
	if(fo->type!=FILE_NORMAL)return EISDIR;
	if(!len)return 0;
	optical_node*n=fo->userdata;
	off_t start=file_io_offset(fo,pos);
	if(start<0||len>INT64_MAX-(uint64_t)start)return EFBIG;
	f2fs_tx*tx;
	int r=f2fs_tx_begin(n->super,0,&tx);
	if(r)return r;
	uint8_t*raw,*page=NULL;
	f2fs_inode_crypt_ref*ref=NULL;
	blk_crypto_key key={0};
	if((r=f2fs_tx_node(tx,n->location,&raw)))goto abort;
	if(!S_ISREG(optical_le16(raw))){r=EINVAL;goto abort;}
	if((r=f2fs_prepare_contents(tx->super,tx,raw,n->location,&ref,&key)))goto abort;
	tx->crypt=ref;
	if(optical_le32(raw+80)&F2FS_COMPR_FL){r=EOPNOTSUPP;goto abort;}
	uint64_t size=optical_le64(raw+16),end=(uint64_t)start+len;
	if((end-1)/F2FS_BLOCK_SIZE>UINT32_MAX){r=EFBIG;goto abort;}
	if(!(page=malloc(F2FS_BLOCK_SIZE))){r=ENOMEM;goto abort;}
	if(raw[3]&F2FS_INLINE_DATA){
		unsigned extra=(raw[3]&F2FS_EXTRA_ATTR)?optical_le16(raw+360):0;
		unsigned xattr=tx->v->feature&F2FS_FEATURE_FLEXIBLE_INLINE_XATTR?
			(extra?optical_le16(raw+362):0):(raw[3]&F2FS_INLINE_XATTR?50U:0);
		if(extra>36||extra%4||extra/4+xattr+1>=F2FS_DEF_ADDRS_PER_INODE){r=EUCLEAN;goto abort;}
		uint8_t*inline_data=raw+F2FS_INODE_ADDR_OFFSET+extra+4;
		size_t capacity=(F2FS_DEF_ADDRS_PER_INODE-extra/4-xattr-1)*4;
		if(size>capacity){r=EUCLEAN;goto abort;}
		if(end<=capacity){
			if((uint64_t)start>size)memzero(inline_data+size,start-size);
			memcpy(inline_data+start,data,len);
			raw[3]|=8; /* DATA_EXIST */
			goto update;
		}
		memzero(page,F2FS_BLOCK_SIZE);memcpy(page,inline_data,size);
		memzero(inline_data,capacity);raw[3]&=~(F2FS_INLINE_DATA|8U);
		if(size&&(r=f2fs_tx_write_data(tx,n->location,0,NULL,page)))goto abort;
	}
	/* What the last block holds past the end must read as zeros once skipped. */
	if((uint64_t)start>size&&size%F2FS_BLOCK_SIZE){
		unsigned logical=size/F2FS_BLOCK_SIZE,end=size%F2FS_BLOCK_SIZE;
		bio_crypt_ctx ctx;
		if(ref&&(r=f2fs_contents_ctx(ref->info,&key,logical,&ctx)))goto abort;
		if((r=f2fs_tx_read_data(tx,n->location,logical,ref?&ctx:NULL,page)))goto abort;
		for(unsigned i=end;i<F2FS_BLOCK_SIZE;i++)if(page[i]){
			memzero(page+end,F2FS_BLOCK_SIZE-end);
			if((r=f2fs_tx_write_data(tx,n->location,logical,ref?&ctx:NULL,page)))goto abort;
			break;
		}
	}
	for(size_t written=0;written<len;){
		uint64_t at=start+written;
		unsigned logical=at/F2FS_BLOCK_SIZE,inside=at%F2FS_BLOCK_SIZE;
		size_t count=MIN(len-written,F2FS_BLOCK_SIZE-inside);
		bio_crypt_ctx ctx;
		if(ref&&(r=f2fs_contents_ctx(ref->info,&key,logical,&ctx)))goto abort;
		if(count<F2FS_BLOCK_SIZE&&(r=f2fs_tx_read_data(tx,n->location,logical,ref?&ctx:NULL,page)))goto abort;
		memcpy(page+inside,(const uint8_t*)data+written,count);
		if((r=f2fs_tx_write_data(tx,n->location,logical,ref?&ctx:NULL,page)))goto abort;
		written+=count;
	}
update:
	f2fs_put64(raw+16,MAX(size,end));
	struct timespec now;
	if(!kernel_clock_gettime(CLOCK_REALTIME,&now)){
		f2fs_put64(raw+40,now.tv_sec);f2fs_put64(raw+48,now.tv_sec);
		f2fs_put32(raw+60,now.tv_nsec);f2fs_put32(raw+64,now.tv_nsec);
	}
	f2fs_free(page,F2FS_BLOCK_SIZE);
	f2fs_wipe(&key,sizeof(key));
	r=f2fs_tx_commit(tx);
	if(!r){*done=len;file_io_advance(fo,pos,len);}
	return r;
abort:
	f2fs_wipe(&key,sizeof(key));
	f2fs_free(page,F2FS_BLOCK_SIZE);
	f2fs_tx_abort(tx);
	return r;
}
