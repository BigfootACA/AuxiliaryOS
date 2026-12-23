/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fat.h"
#include<kernel/fs/inode.h>

void fat_nodes_destroy(fat_super*sb){
	fat_node*node=sb->nodes;
	sb->nodes=NULL;
	sb->root=NULL;
	while(node){
		fat_node*next=node->next;
		free(node);
		node=next;
	}
}

void*fat_inode_get(file*fo){
	fat_node*node=fo->userdata;
	/* Owner callbacks cannot return an interrupted lock failure. */
	mutex_lock_uninterruptible(&node->sb->lock);
	fat_node_ref(node);
	mutex_unlock(&node->sb->lock);
	return node;
}

void fat_inode_put(void*data){
	fat_node*node=data;
	fat_super*sb=node->sb;
	/* Owner callbacks cannot return an interrupted lock failure. */
	mutex_lock_uninterruptible(&sb->lock);
	fat_node_unref_locked(node);
	mutex_unlock(&sb->lock);
}

bool fat_d_revalidate(file*parent,struct inode*inode,uint64_t time){
	(void)inode;(void)time;
	return fat_check_media(parent->fs->userdata)==0;
}

int fat_open_inode(file*parent,file**out,const char*name,struct inode*inode,file_flag flags){
	(void)flags;
	fat_node*node=inode->i_private;
	file*fo=file_new_child(parent,name,FILE_NORMAL);
	if(!fo)return ENOMEM;
	int r=mutex_lock(&node->sb->lock);
	if(r){
		file_unref(fo);
		return r;
	}
	fat_attach(fo,node);
	mutex_unlock(&node->sb->lock);
	*out=fo;
	return 0;
}
