/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/storage/mtd.h>

static bool fixed_compatible(fdt tree,int node){
	int len;
	const char*compat=fdt_getprop(tree,node,"compatible",&len);
	return compat&&len>0&&!strcmp(compat,"fixed-partitions");
}

int mtd_parse_fixed_partitions(mtd_info*parent,of_node*node){
	fdt tree;
	uint64_t offset,size;
	int parts,child,r=0;
	const char*label;
	if(unlikely(!parent||!node||!(tree=of_node_get_fdt(node))))RET(EINVAL);
	parts=fdt_first_subnode(tree,node->node);
	if(parts<0)return 0;
	if(!fixed_compatible(tree,parts))parts=node->node;
	child=fdt_first_subnode(tree,parts);
	if(child<0)return 0;
	do{
		of_node part={.fdt=node->fdt,.node=child};
		if(!of_is_enabled(&part)||!of_get_reg(&part,0,&offset,&size))continue;
		label=fdt_getprop(tree,child,"label",NULL);
		if(!label)label=fdt_get_name(tree,child,NULL);
		if(unlikely(!label||!label[0]))RET(EINVAL);
		r=mtd_add_partition(parent,label,offset,size,fdt_getprop(tree,child,"read-only",NULL)!=NULL,NULL);
		if(unlikely(r!=0))return r;
	}while((child=fdt_next_subnode(tree,child))>=0);
	return 0;
}
