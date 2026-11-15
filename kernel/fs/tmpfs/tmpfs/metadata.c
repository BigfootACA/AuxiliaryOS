/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"tmpfs-private.h"

int tmpfs_get_metadata(file*fo,file_metadata*metadata){
	tmpfs_super*sb=tmpfs_file_super(fo);
	tmpfs_node*n=tmpfs_file_node(fo);
	if(unlikely(!sb||!n||!metadata))RET(EINVAL);
	spinlock_lock(&sb->lock);
	memzero(metadata,sizeof(*metadata));
	metadata->fields=FILE_METADATA_ALL;
	metadata->settable=FILE_METADATA_ALL&~FILE_METADATA_ALLOCATION;
	metadata->mode=n->mode&07777;
	metadata->times=n->times;
	metadata->birth=n->birth;
	metadata->birth_nsec=n->birth_nsec;
	metadata->attributes=n->attributes;
	metadata->settable_attributes=FILE_ATTRIBUTE_ALL;
	if(!(n->mode&0222))metadata->attributes|=FILE_ATTRIBUTE_READ_ONLY;
	for(size_t index=0;index<n->page_slots;index++)
		if(n->pages[index])metadata->allocated_size+=PAGE_SIZE;
	spinlock_unlock(&sb->lock);
	return 0;
}

int tmpfs_set_metadata(file*fo,const file_metadata*metadata){
	tmpfs_super*sb=tmpfs_file_super(fo);
	tmpfs_node*n=tmpfs_file_node(fo);
	mode_t mode;
	if(unlikely(!sb||!n||!metadata))RET(EINVAL);
	spinlock_lock(&sb->lock);
	mode=n->mode;
	if(metadata->fields&FILE_METADATA_MODE)mode=metadata->mode&07777;
	if(metadata->fields&FILE_METADATA_ATTRIBUTES){
		n->attributes=metadata->attributes&~FILE_ATTRIBUTE_READ_ONLY;
		if(metadata->attributes&FILE_ATTRIBUTE_READ_ONLY)mode&=~0222;
		else if(!(mode&0222))mode|=S_IWUSR;
	}
	n->mode=mode;
	fo->mode=mode;
	if(metadata->fields&FILE_METADATA_ACCESS){
		n->times.access=metadata->times.access;
		n->times.access_nsec=metadata->times.access_nsec;
	}
	if(metadata->fields&FILE_METADATA_MODIFY){
		n->times.modify=metadata->times.modify;
		n->times.modify_nsec=metadata->times.modify_nsec;
	}
	if(metadata->fields&FILE_METADATA_BIRTH){
		n->birth=metadata->birth;
		n->birth_nsec=metadata->birth_nsec;
	}
	tmpfs_node_touch(n,TMPFS_TIME_CHANGE);
	spinlock_unlock(&sb->lock);
	return 0;
}

int tmpfs_get_perm(file*fo,file_perm*perm){
	tmpfs_super*sb=tmpfs_file_super(fo);
	tmpfs_node*n=tmpfs_file_node(fo);
	if(unlikely(!fo||!perm))RET(EINVAL);
	memzero(perm,sizeof(*perm));
	// a device bound to its driver keeps its node, but be safe without one
	if(!sb||!n){
		perm->mode=fo->mode&07777;
		return 0;
	}
	spinlock_lock(&sb->lock);
	perm->uid=n->uid;
	perm->gid=n->gid;
	perm->mode=n->mode&07777;
	perm->acl=perm_acl_get(n->acl);
	spinlock_unlock(&sb->lock);
	return 0;
}

void *tmpfs_get_security(file *fo){
	tmpfs_node *node=tmpfs_file_node(fo);
	return node?__atomic_load_n(&node->security,__ATOMIC_ACQUIRE):NULL;
}

int tmpfs_set_security(file *fo,void *blob){
	tmpfs_node *node=tmpfs_file_node(fo);
	if(!node)return EINVAL;
	void *expected=NULL;
	return __atomic_compare_exchange_n(&node->security,&expected,blob,false,
		__ATOMIC_RELEASE,__ATOMIC_ACQUIRE)?0:EEXIST;
}

int tmpfs_set_perm(file*fo,unsigned what,const file_perm*perm){
	tmpfs_super*sb=tmpfs_file_super(fo);
	tmpfs_node*n=tmpfs_file_node(fo);
	perm_acl*old=NULL;
	if(unlikely(!sb||!n||!perm))RET(EINVAL);
	spinlock_lock(&sb->lock);
	if(what&FILE_PERM_OWNER)n->uid=perm->uid;
	if(what&FILE_PERM_GROUP)n->gid=perm->gid;
	if(what&FILE_PERM_MODE){
		n->mode=perm->mode&07777;
		fo->mode=n->mode;
	}
	if(what&FILE_PERM_ACL){
		old=n->acl;
		n->acl=perm_acl_get(perm->acl);
	}
	tmpfs_node_touch(n,TMPFS_TIME_CHANGE);
	spinlock_unlock(&sb->lock);
	perm_acl_put(old);
	return 0;
}

int tmpfs_get_default_acl(file*fo,perm_acl**acl){
	tmpfs_super*sb=tmpfs_file_super(fo);
	tmpfs_node*n=tmpfs_file_node(fo);
	if(unlikely(!acl))RET(EINVAL);
	*acl=NULL;
	if(!sb||!n)return 0;
	spinlock_lock(&sb->lock);
	*acl=perm_acl_get(n->dflt);
	spinlock_unlock(&sb->lock);
	return 0;
}

int tmpfs_set_default_acl(file*fo,perm_acl*acl){
	tmpfs_super*sb=tmpfs_file_super(fo);
	tmpfs_node*n=tmpfs_file_node(fo);
	perm_acl*old;
	if(unlikely(!sb||!n))RET(EINVAL);
	if(unlikely(n->type!=FILE_FOLDER))RET(ENOTDIR);
	spinlock_lock(&sb->lock);
	old=n->dflt;
	n->dflt=perm_acl_get(acl);
	tmpfs_node_touch(n,TMPFS_TIME_CHANGE);
	spinlock_unlock(&sb->lock);
	perm_acl_put(old);
	return 0;
}

int tmpfs_get_label(filesystem*fs,char*label,size_t capacity){
	tmpfs_super*sb=fs?fs->userdata:NULL;
	int r=0;
	if(unlikely(!sb||!label||!capacity))RET(EINVAL);
	spinlock_lock(&sb->lock);
	if(strlen(sb->label)>=capacity)r=ENOSPC;
	else strlcpy(label,sb->label,capacity);
	spinlock_unlock(&sb->lock);
	return r;
}

int tmpfs_set_label(filesystem*fs,const char*label){
	tmpfs_super*sb=fs?fs->userdata:NULL;
	if(unlikely(!sb||!label))RET(EINVAL);
	if(unlikely(strlen(label)>=sizeof(sb->label)))RET(ENAMETOOLONG);
	spinlock_lock(&sb->lock);
	strlcpy(sb->label,label,sizeof(sb->label));
	spinlock_unlock(&sb->lock);
	return 0;
}
