/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"fs.h"
#include<kernel/fs/inode.h>
#include<kernel/task/workqueue.h>

#define INODE_BUCKETS 1024U
static struct inode*inode_hash[INODE_BUCKETS];
static spinlock inode_lock=spinlock_initiator;
static struct inode*retired;
static void inode_reap(work_struct*work);
static DECLARE_WORK(reaper,inode_reap);

uint64_t file_inode_number(const file*fo){
	if(!fo)return 0;
	if(fo->f_inode&&fo->f_inode->i_sb==fo->fs)return fo->f_inode->i_ino;
	fs_driver*drv=fo->fs?fo->fs->drv:NULL;
	return drv&&drv->fs_inode_number?drv->fs_inode_number((file*)fo):fo->ino;
}

bool file_same_inode(const file*left,const file*right){
	return left&&right&&left->fs==right->fs&&file_inode_number(left)==file_inode_number(right);
}

static unsigned inode_bucket(filesystem*sb,uint64_t ino){
	uint64_t key=ino^((uintptr_t)sb>>4);
	key^=key>>33;key*=UINT64_C(0xff51afd7ed558ccd);key^=key>>33;
	return key&(INODE_BUCKETS-1);
}

static struct inode*find_inode(filesystem*sb,uint64_t ino){
	for(struct inode*node=inode_hash[inode_bucket(sb,ino)];node;node=node->hash_next)
		if(node->i_sb==sb&&node->i_ino==ino)return node;
	return NULL;
}

struct inode*ilookup(filesystem*sb,uint64_t ino){
	spinlock_lock(&inode_lock);
	struct inode*node=find_inode(sb,ino);
	if(node)node->i_count++;
	spinlock_unlock(&inode_lock);
	return node;
}

struct inode*igrab(struct inode*node){
	if(!node)return NULL;
	spinlock_lock(&inode_lock);
	node->i_count++;
	spinlock_unlock(&inode_lock);
	return node;
}

static void unhash_inode(struct inode*node){
	struct inode**at=&inode_hash[inode_bucket(node->i_sb,node->i_ino)];
	while(*at!=node)at=&(*at)->hash_next;
	*at=node->hash_next;
}

int file_dir_removing(file*dir){
	return dir&&dir->type==FILE_FOLDER?file_attach_inode(dir):0;
}

/* The number may be handed out again at once: the next folder under it gets an inode of its own. */
void file_dir_removed(file*dir){
	if(!dir||dir->type!=FILE_FOLDER||!dir->f_inode)return;
	spinlock_lock(&inode_lock);
	if(!dir->f_inode->dead){
		unhash_inode(dir->f_inode);
		dir->f_inode->dead=true;
	}
	spinlock_unlock(&inode_lock);
}

void iput(struct inode*node){
	if(!node)return;
	spinlock_lock(&inode_lock);
	if(--node->i_count){spinlock_unlock(&inode_lock);return;}
	if(!node->dead)unhash_inode(node);
	spinlock_unlock(&inode_lock);
	if(node->i_private&&node->i_sb->drv->fs_inode_put)
		node->i_sb->drv->fs_inode_put(node->i_private);
	free(node);
}

static void inode_reap(work_struct*work){
	(void)work;
	for(;;){
		spinlock_lock(&inode_lock);
		struct inode*node=retired;
		unsigned count=node?node->deferred_puts:0;
		if(node){retired=node->reap_next;node->deferred_puts=0;}
		spinlock_unlock(&inode_lock);
		if(!node)break;
		filesystem*sb=node->i_sb;
		for(unsigned i=0;i<count;i++)iput(node);
		for(unsigned i=0;i<count;i++)filesystem_cache_unref(sb);
	}
}

void iput_deferred(struct inode*node){
	spinlock_lock(&inode_lock);
	if(!node->deferred_puts){node->reap_next=retired;retired=node;}
	node->deferred_puts++;
	spinlock_unlock(&inode_lock);
	schedule_work(&reaper);
}

int file_attach_inode(file*fo){
	if(!fo||!fo->fs||__atomic_load_n(&fo->f_inode,__ATOMIC_ACQUIRE))return 0;
	filesystem*sb=fo->fs;
	fs_driver*drv=sb->drv;
	uint64_t ino=drv&&drv->fs_inode_number?drv->fs_inode_number(fo):fo->ino;
	struct inode*node=ilookup(sb,ino);
	if(node)goto attach;
	struct inode*spare=zalloc(sizeof(*spare));
	if(!spare)return ENOMEM;
	spare->i_sb=sb;spare->i_ino=ino;spare->i_count=1;
	if(drv&&drv->fs_inode_get){
		spare->i_private=drv->fs_inode_get(fo);
		if(!spare->i_private){free(spare);return ENOMEM;}
	}
	spinlock_lock(&inode_lock);
	node=find_inode(sb,ino);
	if(node)node->i_count++;
	else{
		unsigned bucket=inode_bucket(sb,ino);
		spare->hash_next=inode_hash[bucket];inode_hash[bucket]=spare;
		node=spare;spare=NULL;
	}
	spinlock_unlock(&inode_lock);
	if(spare){
		if(spare->i_private&&drv->fs_inode_put)drv->fs_inode_put(spare->i_private);
		free(spare);
	}
	attach:;
	struct inode*expected=NULL;
	if(!__atomic_compare_exchange_n(&fo->f_inode,&expected,node,false,__ATOMIC_RELEASE,__ATOMIC_ACQUIRE))iput(node);
	return 0;
}
