/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_OF_TREE_H
#define _KERNEL_OF_TREE_H
#include<kernel/core/of.h>

typedef struct of_tree of_tree;
typedef enum of_backend{
	OF_BACKEND_BLOB,
	OF_BACKEND_INDEX,
	OF_BACKEND_UNFLATTENED,
}of_backend;

typedef struct of_tree_stats{
	size_t nodes,properties,bytes;
	uint64_t build_steps;
}of_tree_stats;

typedef struct of_prop_iter{
	unsigned position;
	const char*name;
	const void*value;
	int length;
}of_prop_iter;

extern of_tree*of_tree_create(fdt blob,of_backend backend);
extern void of_tree_destroy(of_tree*tree);
extern void of_tree_get_stats(of_tree*tree,of_tree_stats*stats);
extern void of_tree_init_default(void);
extern int of_get_root(of_node*out);
extern int of_tree_get_root(of_tree*tree,of_node*out);
extern int of_tree_get_node(of_tree*tree,int offset,of_node*out);
extern of_tree*of_node_tree(of_node*node);
extern int of_node_legacy_offset(of_node*node);
extern int of_parent_offset(const void*blob,int offset);
extern int of_path_offset(const void*blob,const char*path);
extern int of_subnode_offset(const void*blob,int parent,const char*name);
extern int of_node_offset_by_compatible(const void*blob,int startoffset,const char*compatible);
extern int of_node_offset_by_phandle(const void*blob,uint32_t phandle);
extern bool of_node_is_valid(of_node*node);
extern bool of_node_equal(const of_node*a,const of_node*b);
extern bool of_node_same_tree(const of_node*a,const of_node*b);
extern uint64_t of_node_hash(const of_node*node);
extern const char*of_node_name(of_node*node,int*length);
extern const void*of_get_property(of_node*node,const char*name,int*length);
extern const char*of_property_string(of_node*node,const char*name,int index,int*length);
extern int of_next_property(of_node*node,of_prop_iter*iter);
extern int of_get_parent(of_node*node,of_node*out);
extern int of_get_next_node(of_node*from,const of_node*previous,of_node*out);
extern int of_get_next_child(of_node*node,const of_node*previous,of_node*out);
extern int of_get_child_by_name(of_node*node,const char*name,of_node*out);
extern int of_find_node_by_path(of_node*from,const char*path,of_node*out);
extern int of_find_compatible_node(of_node*from,const of_node*previous,const char*name,of_node*out);
extern int of_node_full_name(of_node*node,char*buffer,size_t size);
extern int of_get_numa_id(of_node*node,uint32_t*id);
extern int of_node_to_nid(of_node*node);
struct device;
/* Registry callers serialize slot access with the device registry lock. */
extern struct device**of_node_device_slot(of_node*node);
#endif
