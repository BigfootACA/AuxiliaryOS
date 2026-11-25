/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _OF_TREE_PRIVATE_H
#define _OF_TREE_PRIVATE_H
#include"of-private.h"
#include<kernel/core/of-tree.h>
#include"backend-private.h"
#include<stdlib.h>

typedef struct of_tree_ops{
	uint32_t(*lookup)(of_tree*tree,int offset);
	int(*offset)(of_tree*tree,uint32_t id);
	uint32_t(*next_node)(of_tree*tree,uint32_t previous);
	uint32_t(*parent)(of_tree*tree,uint32_t id);
	uint32_t(*child)(of_tree*tree,uint32_t id);
	uint32_t(*sibling)(of_tree*tree,uint32_t id);
	uint32_t(*phandle)(of_tree*tree,uint32_t value);
	uint32_t(*compatible)(of_tree*tree,uint32_t previous,const char*name);
	const void*(*property)(of_tree*tree,uint32_t id,const char*name,int*length);
	int(*next_property)(of_tree*tree,uint32_t id,of_prop_iter*iter);
	const char*(*name)(of_tree*tree,uint32_t id,int*length);
	int(*path)(of_tree*tree,uint32_t id,char*buffer,size_t size);
	int(*cells)(of_tree*tree,uint32_t id,bool address);
	int(*numa)(of_tree*tree,uint32_t id,uint32_t*nid);
	struct device**(*device_slot)(of_tree*tree,uint32_t id);
	void(*destroy)(of_tree*tree);
}of_tree_ops;

struct of_tree{
	fdt blob;
	const of_backend_driver*implementation;
	const of_tree_ops*ops;
	void*data;
	of_tree_stats stats;
	of_tree*next;
};

extern const of_tree_ops of_blob_ops;
extern int of_index_build(of_tree*tree);
extern int of_blob_index_build(of_tree*tree);
extern unsigned of_tree_live_count(void);
extern bool of_tree_registered(fdt blob);
extern of_tree*of_tree_resolve(of_node*node,of_tree*fallback);
extern uint32_t of_tree_id(of_tree*tree,of_node*node);
extern int of_tree_output(of_tree*tree,uint32_t id,of_node*out);
#endif
