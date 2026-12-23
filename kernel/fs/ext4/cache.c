/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"ext4.h"
#include<kernel/fs/inode.h>

void ext_nodes_destroy(ext_super*sb){
	ext_node*node;
	while((node=fs_node_first(&sb->nodes))){
		fs_node_erase(&sb->nodes,&node->index);
		if(S_ISREG(node->mode))filemap_destroy(&node->mapping);
		free(node);
	}
	fs_node_index_destroy(&sb->nodes);
}

void*ext_inode_get(file*fo){
	ext_node*node=fo->userdata;
	mutex_lock_uninterruptible(&node->sb->lock);
	ext_node_ref(node);
	mutex_unlock(&node->sb->lock);
	return node;
}

void ext_inode_put(void*data){
	ext_node*node=data;
	ext_super*sb=node->sb;
	mutex_lock_uninterruptible(&sb->lock);
	ext_node_unref_locked(node);
	mutex_unlock(&sb->lock);
}

bool ext_d_revalidate(file*parent,struct inode*inode,uint64_t time){
	(void)inode;(void)time;
	return ext_check_media(parent->fs->userdata)==0;
}

int ext_open_inode(file*parent,file**out,const char*name,struct inode*inode,file_flag flags){
	ext_node*node=inode->i_private;
	ext_node*dir=ext_file_node(parent);
	ext_super*sb=node->sb;
	file*fo;
	int r;
	mutex_lock_uninterruptible(&sb->lock);
	if((r=ext_crypt_check_dir_key(dir,name,flags))!=0)goto unlock;
	if((r=ext_crypt_check_child(dir,node))!=0)goto unlock;
	if(S_ISREG(node->mode)&&(flags&FILE_ACCESS)&&
	   (node->flags&EXT_ENCRYPT_FL)&&
	   !fscrypt_keyring_contains(&sb->keys,node->crypt.policy.key_reference)){
		r=ENOKEY;
		goto unlock;
	}
	file_type type=ext_node_is_dir(node)?FILE_FOLDER:
		ext_node_is_symlink(node)?FILE_SYMLINK:FILE_NORMAL;
	fo=file_new_child(parent,name,type);
	if(!fo){r=ENOMEM;goto unlock;}
	ext_attach(fo,node);
	r=0;
	unlock:
	mutex_unlock(&sb->lock);
	if(r)return r;
	*out=fo;
	return 0;
}
