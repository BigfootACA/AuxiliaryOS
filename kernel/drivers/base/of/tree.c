/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "of-tree"
#include"tree-private.h"
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/time/timer.h>
#include<list.h>
#include<kernel/core/driver.h>
#include<kernel/core/cmdline.h>

static of_tree*trees,*default_tree;
static spinlock trees_lock=spinlock_initiator;
static bool index_fail_test;

REGISTER_EARLY_CMDLINE(of_index_fail){
	.key="of.index_fail",
	.type=cmd_cb_bool,
	.target.boolean=&index_fail_test,
	.val_len=sizeof(index_fail_test),
};

of_tree*of_tree_create(fdt blob,of_backend backend){
	of_tree*tree;
	if(!blob||fdt_check_header(blob))EPRET(EINVAL);
	if(backend!=OF_BACKEND_BLOB&&backend!=OF_BACKEND_INDEX)EPRET(EINVAL);
	if(backend==OF_BACKEND_BLOB&&fdt_check_full(blob,fdt_totalsize(blob)))EPRET(EINVAL);
	if(!(tree=zalloc(sizeof(*tree))))EPRET(ENOMEM);
	tree->blob=blob;tree->ops=&of_blob_ops;
	if(backend==OF_BACKEND_INDEX){
		int r;
		if(index_fail_test&&blob==fdt_address){index_fail_test=false;r=ENOMEM;}
		else r=of_index_build(tree);
		if(r){free(tree);EPRET(r);}
	}
	if(backend==OF_BACKEND_BLOB){
		size_t slots=(size_t)fdt_size_dt_struct(blob)/4+1;
		tree->stats.bytes=sizeof(*tree);
		if(slots<=SIZE_MAX/sizeof(struct device*)){
			size_t size=slots*sizeof(struct device*);
			tree->data=zalloc(size);
			if(tree->data)tree->stats.bytes+=size;
		}
		if(!tree->data)log_warn("blob device slots unavailable; using registry lookup");
		int offset=0,next;
		uint32_t tag;
		while((tag=fdt_next_tag(blob,offset,&next))!=FDT_END){
			if(tag==FDT_BEGIN_NODE)tree->stats.nodes++;
			if(tag==FDT_PROP)tree->stats.properties++;
			tree->stats.build_steps++;offset=next;
		}
	}
	spinlock_lock(&trees_lock);
	tree->next=trees;trees=tree;
	spinlock_unlock(&trees_lock);
	return tree;
}

void of_tree_destroy(of_tree*tree){
	of_tree**link;
	if(!tree||tree==default_tree)return;
	spinlock_lock(&trees_lock);
	for(link=&trees;*link&&*link!=tree;link=&(*link)->next);
	if(*link)*link=tree->next;
	spinlock_unlock(&trees_lock);
	if(tree->ops->destroy)tree->ops->destroy(tree);
	free(tree);
}

void of_tree_get_stats(of_tree*tree,of_tree_stats*stats){
	if(stats)*stats=tree?tree->stats:(of_tree_stats){0};
}

/* Legacy constructors live until the caller migration; only this layer resolves them. */
of_tree*of_node_tree(of_node*node){
	of_tree*result=NULL;
	fdt blob=of_node_get_fdt(node);
	if(!blob)return NULL;
	if(default_tree&&(node->fdt==&fdt_address||node->fdt==&default_tree->blob))return default_tree;
	spinlock_lock(&trees_lock);
	for(of_tree*tree=trees;tree;tree=tree->next)
		if(node->fdt==&tree->blob){result=tree;break;}
	spinlock_unlock(&trees_lock);
	if(!result&&default_tree&&default_tree->blob==blob)result=default_tree;
	return result;
}

of_tree*of_tree_resolve(of_node*node,of_tree*fallback){
	of_tree*tree=of_node_tree(node);
	if(tree)return tree;
	*fallback=(of_tree){.blob=of_node_get_fdt(node),.ops=&of_blob_ops};
	return fallback->blob?fallback:NULL;
}

uint32_t of_tree_id(of_tree*tree,of_node*node){
	return tree&&node?tree->ops->lookup(tree,node->node):0;
}

int of_tree_output(of_tree*tree,uint32_t id,of_node*out){
	if(!out)return EINVAL;
	if(!tree||!id){*out=(of_node){0};return ENOENT;}
	*out=(of_node){.fdt=&tree->blob,.node=tree->ops->offset(tree,id)};
	return 0;
}

int of_tree_get_node(of_tree*tree,int offset,of_node*out){
	return of_tree_output(tree,tree?tree->ops->lookup(tree,offset):0,out);
}

int of_node_legacy_offset(of_node*node){
	return of_node_is_valid(node)?node->node:-FDT_ERR_NOTFOUND;
}

bool of_node_is_valid(of_node*node){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	return of_tree_id(tree,node)!=0;
}

bool of_node_equal(const of_node*a,const of_node*b){
	return a&&b&&a->fdt&&b->fdt&&*a->fdt==*b->fdt&&a->node==b->node;
}

uint64_t of_node_hash(const of_node*node){
	if(!node||!node->fdt)return 0;
	return ((uint64_t)(uintptr_t)*node->fdt>>3)^((uint64_t)(uint32_t)node->node*0x9e3779b97f4a7c15ULL);
}

const void*of_get_property(of_node*node,const char*name,int*length){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t id=of_tree_id(tree,node);
	if(!id||!name){if(length)*length=-FDT_ERR_NOTFOUND;return NULL;}
	return tree->ops->property(tree,id,name,length);
}

int of_next_property(of_node*node,of_prop_iter*iter){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t id=of_tree_id(tree,node);
	return id&&iter?tree->ops->next_property(tree,id,iter):EINVAL;
}

static int output_relative(of_node*from,of_tree*tree,uint32_t id,of_node*out){
	if(!id||!out)return ENOENT;
	*out=(of_node){.fdt=from->fdt,.node=tree->ops->offset(tree,id)};
	return 0;
}

int of_get_parent(of_node*node,of_node*out){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t id=of_tree_id(tree,node);
	return id?output_relative(node,tree,tree->ops->parent(tree,id),out):EINVAL;
}

int of_parent_offset(fdt blob,int offset){
	of_node node={.fdt=&blob,.node=offset},parent;
	int r=of_get_parent(&node,&parent);
	return r?-FDT_ERR_NOTFOUND:of_node_legacy_offset(&parent);
}

int of_get_next_child(of_node*node,const of_node*previous,of_node*out){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t id=of_tree_id(tree,node),child;
	if(!id||!out)return EINVAL;
	if(previous){
		if(of_node_get_fdt(node)!=of_node_get_fdt((of_node*)previous))return EINVAL;
		child=of_tree_id(tree,(of_node*)previous);
		if(!child)return EINVAL;
		child=tree->ops->sibling(tree,child);
	}else child=tree->ops->child(tree,id);
	return output_relative(node,tree,child,out);
}

static bool child_name(const char*full,const char*name,size_t length){
	return !strncmp(full,name,length)&&(full[length]==0||(!memchr(name,'@',length)&&full[length]=='@'));
}

int of_get_child_by_name(of_node*node,const char*name,of_node*out){
	of_node child;
	if(!name)return EINVAL;
	for(int r=of_get_next_child(node,NULL,&child);!r;r=of_get_next_child(node,&child,&child)){
		of_tree temporary,*tree=of_tree_resolve(&child,&temporary);
		const char*full=tree->ops->name(tree,of_tree_id(tree,&child),NULL);
		if(full&&child_name(full,name,strlen(name))){*out=child;return 0;}
	}
	return ENOENT;
}

int of_find_node_by_path(of_node*from,const char*path,of_node*out){
	of_tree temporary,*tree=of_tree_resolve(from,&temporary);
	of_node current;
	char segment[256];
	if(!tree||!path||!out)return EINVAL;
	current=(of_node){.fdt=from->fdt,.node=0};
	if(*path!='/'){
		of_node aliases;
		size_t length=strcspn(path,"/:");
		if(length>=sizeof(segment))return ENAMETOOLONG;
		memcpy(segment,path,length);segment[length]=0;
		if(of_get_child_by_name(&current,"aliases",&aliases))return ENOENT;
		const char*alias=of_property_string(&aliases,segment,0,NULL);
		if(!alias||*alias!='/')return ENOENT;
		int r=of_find_node_by_path(from,alias,&current);
		if(r)return r;
		path+=length;
	}
	while(*path){
		while(*path=='/')path++;
		if(!*path||*path==':')break;
		size_t length=strcspn(path,"/:");
		if(length>=sizeof(segment))return ENAMETOOLONG;
		memcpy(segment,path,length);segment[length]=0;
		int r=of_get_child_by_name(&current,segment,&current);
		if(r)return r;
		path+=length;
	}
	*out=current;
	return 0;
}

int of_find_compatible_node(of_node*from,const of_node*previous,const char*name,of_node*out){
	of_tree temporary,*tree=of_tree_resolve(from,&temporary);
	uint32_t id=0;
	if(!tree||!name||!out)return EINVAL;
	if(previous){
		if(of_node_get_fdt(from)!=of_node_get_fdt((of_node*)previous))return EINVAL;
		if(!(id=of_tree_id(tree,(of_node*)previous)))return EINVAL;
	}
	return output_relative(from,tree,tree->ops->compatible(tree,id,name),out);
}

int of_node_full_name(of_node*node,char*buffer,size_t size){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t id=of_tree_id(tree,node);
	size_t used=0;
	if(!id||!buffer||size<2)return -FDT_ERR_NOSPACE;
	buffer[0]=0;
	if(tree->ops->path)return tree->ops->path(tree,id,buffer,size);
	while(id){
		int length;
		const char*name=tree->ops->name(tree,id,&length);
		uint32_t parent=tree->ops->parent(tree,id);
		if(!name||length<0)return -FDT_ERR_BADOFFSET;
		if(parent){
			if(used+(size_t)length+2>size)return -FDT_ERR_NOSPACE;
			memmove(buffer+length+1,buffer,used+1);
			buffer[0]='/';memcpy(buffer+1,name,(size_t)length);
			used+=(size_t)length+1;
		}
		id=parent;
	}
	if(!used){buffer[0]='/';buffer[1]=0;}
	return 0;
}

int of_get_numa_id(of_node*node,uint32_t*id){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t key=of_tree_id(tree,node);
	return key&&id?tree->ops->numa(tree,key,id):EINVAL;
}

struct device**of_node_device_slot(of_node*node){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t id=of_tree_id(tree,node);
	return id?tree->ops->device_slot(tree,id):NULL;
}

int of_find_node_offset_by_phandle(fdt blob,uint32_t phandle,int*out){
	if(!blob||!out||!phandle)return EINVAL;
	of_node from={.fdt=&blob,.node=0},found;
	int r=of_find_node_by_phandle(&from,phandle,&found);
	if(!r&&out)*out=found.node;
	return r;
}

int of_find_node_by_phandle(of_node*from,uint32_t phandle,of_node*out){
	of_tree temporary,*tree=of_tree_resolve(from,&temporary);
	if(!from||!out||!phandle)return EINVAL;
	if(!tree)return ENODEV;
	return output_relative(from,tree,tree->ops->phandle(tree,phandle),out);
}

void of_tree_init_default(void){
	if(default_tree||!fdt_address)return;
	uint64_t start=timer_read_tick();
	const char*backend="index";
	default_tree=of_tree_create(fdt_address,OF_BACKEND_INDEX);
	if(!default_tree){
		int r=errno;
		log_warn("index creation failed: %s (%d); using blob backend",strerror(r),r);
		default_tree=of_tree_create(fdt_address,OF_BACKEND_BLOB);
		if(!default_tree)panic("cannot create firmware device tree: %s (%d)",strerror(errno),errno);
		backend="blob";
	}
	/* The root and early devices were registered before the heap was available. */
	for(list_ext*entry=list_last_ext(drv_devices);entry;entry=list_prev_ext(entry)){
		device*dev=entry->data;
		device**slot=dev?of_node_device_slot(&dev->of):NULL;
		if(slot){dev->of_hash_next=*slot;*slot=dev;}
	}
	log_info("%s: %zu nodes, %zu properties, %zu bytes, %llu ticks",
		backend,default_tree->stats.nodes,default_tree->stats.properties,
		default_tree->stats.bytes,(unsigned long long)(timer_read_tick()-start));
}
