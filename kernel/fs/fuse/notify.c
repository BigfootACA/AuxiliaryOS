/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"cache-private.h"
#include<string.h>

int fuse_cache_notify(fuse_super*super,const fuse_out_header*header,size_t size){
	if(!header||size<sizeof(*header))return EINVAL;
	const void*body=header+1;
	const fuse_notify_inval_inode_out*inode=NULL;
	if(!super||!super->fs)return ENODEV;
	if(header->unique||header->len!=size)return EINVAL;
	size-=sizeof(*header);
	switch(header->error){
		case FUSE_NOTIFY_INVAL_INODE:
			if(size!=sizeof(fuse_notify_inval_inode_out))return EINVAL;
			inode=body;
			break;
		case FUSE_NOTIFY_INVAL_ENTRY:{
			if(size<sizeof(fuse_notify_inval_entry_out))return EINVAL;
			const fuse_notify_inval_entry_out*entry=body;
			if(entry->namelen>=FILE_NAME_MAX)return ENAMETOOLONG;
			if(!entry->namelen||size!=sizeof(*entry)+entry->namelen+1)return EINVAL;
			const char*name=(const char*)(entry+1);
			if(memchr(name,0,entry->namelen)||memchr(name,'/',entry->namelen))return EINVAL;
			break;
		}
		default:return ENOSYS;
	}
	if(inode)fuse_cache_invalidate_inode(super,inode->ino,inode->off,inode->len);
	else fuse_cache_invalidate(super);
	return 0;
}
