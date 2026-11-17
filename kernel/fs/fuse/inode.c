/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"inode-private.h"
#include<stdlib.h>
#include<sys/stat.h>
#include<kernel/time/timer.h>

fuse_inode*fuse_inode_get(fuse_super*super,uint64_t nodeid){
	fuse_inode*spare=zalloc(sizeof(*spare)),*node;
	if(!spare)return NULL;
	mutex_init(&spare->change,"fuse-inode");
	mutex_init(&spare->busy_lock,"fuse-busy");
	mutex_init(&spare->mapping_lock,"fuse-map");
	uintn_t flags=spinlock_lock_irqsave(&super->attr_lock);
	node=fs_node_find(&super->nodes,nodeid);
	if(!node){
		node=spare;spare=NULL;node->super=super;node->nodeid=nodeid;
		filemap_init(&node->mapping,&fuse_filemap_aops,0);
		node->mapping.private=node;
		if(fs_node_insert(&super->nodes,&node->index,nodeid,node)){
			spinlock_unlock_irqrestore(&super->attr_lock,flags);free(node);return NULL;
		}
	}
	node->refs++;
	spinlock_unlock_irqrestore(&super->attr_lock,flags);
	free(spare);
	return node;
}

fuse_inode*fuse_inode_ref(fuse_inode*node){
	uintn_t flags=spinlock_lock_irqsave(&node->super->attr_lock);
	node->refs++;
	spinlock_unlock_irqrestore(&node->super->attr_lock,flags);
	return node;
}

void fuse_inode_put(fuse_inode*node){
	if(!node)return;
	fuse_super*super=node->super;
	uintn_t flags=spinlock_lock_irqsave(&super->attr_lock);
	bool idle=!--node->refs;
	if(idle){
		fs_node_erase(&super->nodes,&node->index);
	}
	spinlock_unlock_irqrestore(&super->attr_lock,flags);
	if(idle){
		fuse_inode_mapping_close(node);
		filemap_destroy(&node->mapping);
		free(node);
	}
}

uint64_t fuse_attr_version(fuse_super*super){
	uintn_t flags=spinlock_lock_irqsave(&super->attr_lock);
	uint64_t version=super->attr_version;
	spinlock_unlock_irqrestore(&super->attr_lock,flags);
	return version;
}

void fuse_inode_read(fuse_inode*node,fuse_attr*attr,uint64_t*until,bool*busy){
	uintn_t flags=spinlock_lock_irqsave(&node->super->attr_lock);
	*attr=node->attr;
	if(until)*until=node->until;
	if(busy)*busy=node->busy;
	spinlock_unlock_irqrestore(&node->super->attr_lock,flags);
}

int fuse_inode_apply(fuse_inode*node,const fuse_attr*attr,uint64_t seconds,
	uint32_t nsec,uint64_t version,bool force,bool*applied
){
	if(!(attr->mode&S_IFMT)||attr->size>INT64_MAX||attr->atimensec>=1000000000||
		attr->mtimensec>=1000000000||attr->ctimensec>=1000000000||nsec>=1000000000)return EPROTO;
	uint64_t now=timer_read_milliseconds();
	uint64_t until=seconds>(UINT64_MAX-now-1000)/1000?UINT64_MAX:now+seconds*1000+nsec/1000000;
	fuse_super*super=node->super;
	uintn_t flags=spinlock_lock_irqsave(&super->attr_lock);
	bool accept=version>=super->invalidate_version&&(force||(!node->busy&&node->version<=version));
	if(accept){
		node->attr=*attr;node->until=until;node->version=++super->attr_version;
	}
	spinlock_unlock_irqrestore(&super->attr_lock,flags);
	if(applied)*applied=accept;
	return 0;
}

void fuse_inode_sync_mapping(fuse_inode*node,bool locked){
	fuse_attr attr;
	if(!node)return;
	if(!locked)mutex_lock_uninterruptible(&node->mapping.size_lock);
	fuse_inode_read(node,&attr,NULL,NULL);
	(void)filemap_truncate(&node->mapping,attr.size);
	if(!locked)mutex_unlock(&node->mapping.size_lock);
}

void fuse_inode_invalidate(fuse_inode*node){
	uintn_t flags=spinlock_lock_irqsave(&node->super->attr_lock);
	node->until=0;node->version=++node->super->attr_version;
	spinlock_unlock_irqrestore(&node->super->attr_lock,flags);
}

void fuse_inode_publish_write(fuse_inode*node,uint64_t end){
	uintn_t flags;
	if(!node)return;
	flags=spinlock_lock_irqsave(&node->super->attr_lock);
	if(end>node->attr.size)node->attr.size=end;
	spinlock_unlock_irqrestore(&node->super->attr_lock,flags);
}

void fuse_inode_change(fuse_inode*node,bool begin){
	if(!node)return;
	if(begin)mutex_lock_uninterruptible(&node->busy_lock);
	uintn_t flags=spinlock_lock_irqsave(&node->super->attr_lock);
	node->busy=begin;
	if(begin){node->until=0;node->version=++node->super->attr_version;}
	spinlock_unlock_irqrestore(&node->super->attr_lock,flags);
	if(!begin)mutex_unlock(&node->busy_lock);
}
