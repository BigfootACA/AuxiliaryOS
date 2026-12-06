/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "writer-private.h"
#include <kernel/time/timer.h>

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

int f2fs_file_open(file*parent,file**out,const char*name,file_flag flags){
	f2fs_view view;
	if(!out||!name)return EINVAL;
	*out=NULL;
	int r=view_open(parent,&view);
	if(r)return r;
	if(!view.locked&&(flags&FILE_WRITE))r=EROFS;
	else r=optical_lookup(parent,view.handle.userdata,out,name);
	view_close(&view);
	return r;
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
	if(inode->size<18||inode->size>=F2FS_BLOCK_SIZE){r=EUCLEAN;goto out;}
	uint8_t*payload=malloc(inode->size);
	if(!payload){r=ENOMEM;goto out;}
	f2fs_inode_crypt_ref*ref=NULL;
	r=f2fs_inode_crypt_from_node(node->super,NULL,inode->ino,inode->raw,&ref);
	if(!r&&(inode->inline_flags&F2FS_INLINE_DATA)){
		size_t offset=F2FS_INODE_ADDR_OFFSET+inode->extra_bytes+4;
		size_t end=F2FS_INODE_NID_OFFSET-inode->inline_xattr*4;
		if(offset>end||inode->size>end-offset)r=EUCLEAN;
		else memcpy(payload,inode->raw+offset,inode->size);
	}else if(!r)r=f2fs_plain_read(inode,0,payload,inode->size);
	if(!r&&optical_le16(payload)!=inode->size-2)r=EUCLEAN;
	if(!r){
		size_t length=0;
		r=fscrypt_fname_decrypt(ref->info,payload+2,inode->size-2,payload,inode->size,&length);
		if(!r){*used=MIN(length,capacity);memcpy(target,payload,*used);}
	}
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
	}else r=optical_file_read(&view.handle,data,len,done,&off);
	file_io_advance(fo,pos,*done);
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
	f2fs_view view;
	int r=view_open(fo,&view);
	if(r)return r;
	r=optical_readdir(&view.handle,i,name,size,info);
	view_close(&view);
	return r;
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
	f2fs_inode_crypt_put(ref);
	f2fs_wipe(&key,sizeof(key));
	r=f2fs_tx_commit(tx);
	if(!r){*done=len;file_io_advance(fo,pos,len);}
	return r;
abort:
	f2fs_inode_crypt_put(ref);
	f2fs_wipe(&key,sizeof(key));
	f2fs_free(page,F2FS_BLOCK_SIZE);
	f2fs_tx_abort(tx);
	return r;
}
