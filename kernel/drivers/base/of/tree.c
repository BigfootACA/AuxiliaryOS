/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "of-tree"
#include"tree-private.h"
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/atomic.h>
#include<kernel/time/timer.h>
#include<list.h>
#include<kernel/core/driver.h>
#include<kernel/core/cmdline.h>
#include<kernel/mm/memory.h>
#include"policy-private.h"

static of_tree*trees,*default_tree;
static spinlock trees_lock=spinlock_initiator;
static atomic32 live_trees=ATOMIC32_VALUE(0);
static char backend_option[32];
static bool initializing_default;

REGISTER_EARLY_CMDLINE(of_backend){
	.key="of.backend=",
	.type=cmd_cb_str,
	.target.ptr=backend_option,
	.val_len=sizeof(backend_option),
};

of_tree*of_tree_create(fdt blob,of_backend backend){
	of_tree*tree;
	if(!blob||fdt_check_header(blob))EPRET(EINVAL);
	const of_backend_driver*implementation=of_backend_find(backend);
	if(!implementation)EPRET(EINVAL);
	if(!(tree=zalloc(sizeof(*tree))))EPRET(ENOMEM);
	atomic32_inc(&live_trees);
	tree->blob=blob;tree->ops=&of_blob_ops;
	tree->implementation=implementation;
	bool fail=initializing_default&&implementation->fail_test&&*implementation->fail_test;
	if(fail)*implementation->fail_test=false;
	int r=implementation->build(tree,fail);
	if(r){free(tree);atomic32_dec(&live_trees);EPRET(r);}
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
	atomic32_dec(&live_trees);
}

unsigned of_tree_live_count(void){
	return atomic32_read(&live_trees);
}

bool of_tree_registered(fdt blob){
	of_tree*tree;
	bool found=false;
	if(!blob)return false;
	spinlock_lock(&trees_lock);
	for(tree=trees;tree;tree=tree->next)
		if(tree->blob==blob){found=true;break;}
	spinlock_unlock(&trees_lock);
	return found;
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

int of_tree_get_root(of_tree*tree,of_node*out){
	return of_tree_get_node(tree,0,out);
}

int of_get_root(of_node*out){
	of_node root={.fdt=&fdt_address,.node=0};
	if(!out)return EINVAL;
	if(!of_node_is_valid(&root))return ENODEV;
	*out=root;
	return 0;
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

bool of_node_same_tree(const of_node*a,const of_node*b){
	if(!a||!b)return false;
	of_tree*left=of_node_tree((of_node*)a),*right=of_node_tree((of_node*)b);
	if(left&&right)return left==right;
	fdt blob=of_node_get_fdt((of_node*)a);
	return blob&&blob==of_node_get_fdt((of_node*)b);
}

uint64_t of_node_hash(const of_node*node){
	if(!node||!node->fdt)return 0;
	return ((uint64_t)(uintptr_t)*node->fdt>>3)^((uint64_t)(uint32_t)node->node*0x9e3779b97f4a7c15ULL);
}

const char*of_node_name(of_node*node,int*length){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t id=of_tree_id(tree,node);
	if(!id){if(length)*length=-FDT_ERR_NOTFOUND;return NULL;}
	return tree->ops->name(tree,id,length);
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

static int offset_query(of_tree*tree,int offset,uint32_t phandle){
	const of_tree_ops*ops=tree->ops;
	uint32_t id=phandle?0:ops->lookup(tree,offset);
	id=phandle?ops->phandle(tree,phandle):id?ops->parent(tree,id):0;
	return id?ops->offset(tree,id):-FDT_ERR_NOTFOUND;
}

static int query_blob_offset(fdt blob,int offset,uint32_t phandle){
	if(!blob)return -FDT_ERR_NOTFOUND;
	if(default_tree&&default_tree->blob==blob)return offset_query(default_tree,offset,phandle);
	/* A registered flat wrapper lends its metadata only for this query. */
	spinlock_lock(&trees_lock);
	for(of_tree*tree=trees;tree;tree=tree->next){
		if(tree->blob!=blob||tree->implementation->backend!=OF_BACKEND_BLOB||
		   tree->ops==&of_blob_ops)continue;
		int result=offset_query(tree,offset,phandle);
		spinlock_unlock(&trees_lock);
		return result;
	}
	spinlock_unlock(&trees_lock);
	int result=phandle?fdt_node_offset_by_phandle(blob,phandle):fdt_parent_offset(blob,offset);
	return result<0?-FDT_ERR_NOTFOUND:result;
}

int of_parent_offset(const void*blob,int offset){
	return query_blob_offset((fdt)blob,offset,0);
}

int of_path_offset(const void*blob,const char*path){
	fdt tree=(fdt)(void*)blob;
	of_node from={.fdt=&tree,.node=0},found;
	int r;
	if(!blob||!path)return -FDT_ERR_BADPATH;
	r=of_find_node_by_path(&from,path,&found);
	return r?-FDT_ERR_NOTFOUND:of_node_legacy_offset(&found);
}

int of_subnode_offset(const void*blob,int parent,const char*name){
	fdt tree=(fdt)(void*)blob;
	of_node node={.fdt=&tree,.node=parent},child;
	int r;
	if(!blob||!name)return -FDT_ERR_BADVALUE;
	r=of_get_child_by_name(&node,name,&child);
	return r?-FDT_ERR_NOTFOUND:of_node_legacy_offset(&child);
}

int of_node_offset_by_compatible(const void*blob,int startoffset,const char*compatible){
	fdt tree=(fdt)(void*)blob;
	of_node from={.fdt=&tree,.node=0},previous,found;
	int r;
	if(!blob||!compatible)return -FDT_ERR_NOTFOUND;
	if(startoffset>=0){
		previous=(of_node){.fdt=&tree,.node=startoffset};
		r=of_find_compatible_node(&from,&previous,compatible,&found);
	}else r=of_find_compatible_node(&from,NULL,compatible,&found);
	return r?-FDT_ERR_NOTFOUND:of_node_legacy_offset(&found);
}

int of_node_offset_by_phandle(const void*blob,uint32_t phandle){
	int offset;
	return of_find_node_offset_by_phandle((fdt)(void*)blob,phandle,&offset)?-FDT_ERR_NOTFOUND:offset;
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

int of_get_next_node(of_node*from,const of_node*previous,of_node*out){
	of_tree temporary,*tree=of_tree_resolve(from,&temporary);
	uint32_t id=0;
	if(!out||!of_tree_id(tree,from))return EINVAL;
	if(previous){
		if(!of_node_same_tree(from,previous))return EINVAL;
		if(!(id=of_tree_id(tree,(of_node*)previous)))return EINVAL;
	}
	return output_relative(from,tree,tree->ops->next_node(tree,id),out);
}

static bool child_name(const char*full,const char*name,size_t length){
	return !strncmp(full,name,length)&&(full[length]==0||(!memchr(name,'@',length)&&full[length]=='@'));
}

int of_get_child_by_name(of_node*node,const char*name,of_node*out){
	of_tree temporary,*tree=of_tree_resolve(node,&temporary);
	uint32_t id=of_tree_id(tree,node);
	if(!name||!out)return EINVAL;
	if(!id)return ENOENT;
	const of_tree_ops*ops=tree->ops;
	size_t length=strlen(name);
	for(id=ops->child(tree,id);id;id=ops->sibling(tree,id)){
		const char*full=ops->name(tree,id,NULL);
		if(full&&child_name(full,name,length))return output_relative(node,tree,id,out);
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
	int offset=query_blob_offset(blob,0,phandle);
	if(offset<0)return ENOENT;
	*out=offset;
	return 0;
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
	uint64_t ram=0;
	memory_map map;
	for(size_t id=0;mm_get_phy_map_item(&map,MEM_UNKNOWN,id);id++){
		if(map.type!=MEM_AVAILABLE&&map.type!=MEM_HEAP&&map.type!=MEM_KERNEL)continue;
		ram=map.size>UINT64_MAX-ram?UINT64_MAX:ram+map.size;
	}
	of_backend selected=OF_BACKEND_INDEX,next;
	bool forced=backend_option[0]&&strcmp(backend_option,"auto");
	if(of_tree_policy(ram,backend_option,&selected)){
		log_warn("unknown of.backend=%s; selecting by RAM",backend_option);
		of_tree_policy(ram,NULL,&selected);
		forced=false;
	}
	const char*reason=forced?"cmdline":"RAM";
	bool fallback=false;
	initializing_default=true;
	for(;;){
		default_tree=of_tree_create(fdt_address,selected);
		if(default_tree)break;
		int r=errno;
		if(of_tree_fallback(selected,&next))
			panic("cannot create firmware device tree: %s (%d)",strerror(r),r);
		const of_backend_driver*failed=of_backend_find(selected),*replacement=of_backend_find(next);
		log_warn("%s creation failed: %s (%d); using %s backend",
			failed?failed->name:"unavailable",strerror(r),r,replacement?replacement->name:"unavailable");
		selected=next;fallback=true;
	}
	initializing_default=false;
	/* The root and early devices were registered before the heap was available. */
	for(list_ext*entry=list_last_ext(drv_devices);entry;entry=list_prev_ext(entry)){
		device*dev=entry->data;
		device**slot=dev?of_node_device_slot(&dev->of):NULL;
		if(slot){dev->of_hash_next=*slot;*slot=dev;}
	}
	log_info("%s: %zu nodes, %zu properties, %zu bytes, %llu ticks (%s%s, RAM=%llu MiB)",
		default_tree->implementation->name,default_tree->stats.nodes,default_tree->stats.properties,
		default_tree->stats.bytes,(unsigned long long)(timer_read_tick()-start),reason,
		fallback?" fallback":"",(unsigned long long)(ram/(1024*1024)));
}
