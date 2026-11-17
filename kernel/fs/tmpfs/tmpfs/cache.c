/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"tmpfs-private.h"
#include<kernel/fs/inode.h>

void*tmpfs_inode_get(file*fo){
	tmpfs_node*node=fo->userdata;
	return tmpfs_node_ref(node);
}

void tmpfs_inode_put(void*data){
	tmpfs_node_unref(data);
}

int tmpfs_open_inode(file*parent,file**out,const char*name,struct inode*inode,file_flag flags){
	(void)flags;
	tmpfs_node*node=inode->i_private;
	file*fo=file_new_child(parent,name,FILE_NORMAL);
	if(!fo)return ENOMEM;
	tmpfs_super*sb=tmpfs_file_super(parent);
	spinlock_lock(&sb->lock);
	tmpfs_node_ref(node);
	fo->userdata=node;
	fo->type=node->type;fo->f_mapping=node->type==FILE_NORMAL?&node->mapping:NULL;
	fo->mode=node->mode;fo->rdev=node->rdev;fo->ino=node->ino;
	spinlock_unlock(&sb->lock);
	*out=fo;
	return 0;
}
