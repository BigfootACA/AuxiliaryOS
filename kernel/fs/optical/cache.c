/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"optical.h"
#include<kernel/fs/inode.h>

void*optical_inode_get(file*fo){
	return optical_node_get(fo->userdata);
}

void optical_inode_put(void*data){
	optical_node_put(data);
}

bool optical_d_revalidate(file*parent,struct inode*inode,uint64_t time){
	(void)inode;(void)time;
	optical_node*directory=parent->userdata;
	return optical_check_media(directory->super)==0;
}

int optical_open_inode(file*parent,file**out,const char*name,struct inode*inode,file_flag flags){
	if(flags&FILE_WRITE)return EROFS;
	optical_node*node=inode->i_private;
	int r=optical_check_media(node->super);
	if(r)return r;
	if((r=optical_lookup_check(parent,node)))return r;
	file*fo=file_new_child(parent,name,node->type);
	if(!fo)return ENOMEM;
	fo->userdata=optical_node_get(node);
	fo->f_mapping=node->type==FILE_NORMAL?&node->mapping:NULL;
	fo->mode=node->mode;fo->rdev=node->rdev;fo->ino=node->ino;
	*out=fo;
	return 0;
}
