/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"tree-private.h"
#include<kernel/core/log.h>

static int blob_build(of_tree*tree,bool fail){
	(void)fail;
	fdt blob=tree->blob;
	if(fdt_check_full(blob,fdt_totalsize(blob)))return EINVAL;
	if(!of_blob_index_build(tree))return 0;
	tree->stats=(of_tree_stats){0};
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
	return 0;
}

static uint32_t blob_next_node(of_tree*tree,uint32_t previous){
	int offset=fdt_next_node(tree->blob,previous?(int)previous-1:-1,NULL);
	return offset>=0?(uint32_t)offset+1:0;
}

static uint32_t blob_lookup(of_tree*tree,int offset){
	return offset>=0&&fdt_get_name(tree->blob,offset,NULL)?(uint32_t)offset+1:0;
}

static int blob_offset(of_tree*tree,uint32_t id){
	(void)tree;
	return id?(int)(id-1):-FDT_ERR_NOTFOUND;
}

static uint32_t blob_parent(of_tree*tree,uint32_t id){
	return blob_lookup(tree,fdt_parent_offset(tree->blob,blob_offset(tree,id)));
}

static uint32_t blob_child(of_tree*tree,uint32_t id){
	return blob_lookup(tree,fdt_first_subnode(tree->blob,blob_offset(tree,id)));
}

static uint32_t blob_sibling(of_tree*tree,uint32_t id){
	return blob_lookup(tree,fdt_next_subnode(tree->blob,blob_offset(tree,id)));
}

static uint32_t blob_phandle(of_tree*tree,uint32_t value){
	return blob_lookup(tree,fdt_node_offset_by_phandle(tree->blob,value));
}

static uint32_t blob_compatible(of_tree*tree,uint32_t previous,const char*name){
	return blob_lookup(tree,fdt_node_offset_by_compatible(tree->blob,blob_offset(tree,previous),name));
}

static const void*blob_property(of_tree*tree,uint32_t id,const char*name,int*length){
	return fdt_getprop(tree->blob,blob_offset(tree,id),name,length);
}

static int blob_next_property(of_tree*tree,uint32_t id,of_prop_iter*iter){
	int offset=iter->position?fdt_next_property_offset(tree->blob,(int)iter->position-1):
		fdt_first_property_offset(tree->blob,blob_offset(tree,id));
	if(offset<0)return ENOENT;
	iter->value=fdt_getprop_by_offset(tree->blob,offset,&iter->name,&iter->length);
	if(!iter->value)return EINVAL;
	iter->position=(unsigned)offset+1;
	return 0;
}

static const char*blob_name(of_tree*tree,uint32_t id,int*length){
	return fdt_get_name(tree->blob,blob_offset(tree,id),length);
}

static int blob_path(of_tree*tree,uint32_t id,char*buffer,size_t size){
	return fdt_get_path(tree->blob,blob_offset(tree,id),buffer,size>INT_MAX?INT_MAX:(int)size);
}

static int blob_cells(of_tree*tree,uint32_t id,bool address){
	return address?fdt_get_address_cells(tree->blob,blob_offset(tree,id)):
		fdt_get_size_cells(tree->blob,blob_offset(tree,id));
}

static int blob_numa(of_tree*tree,uint32_t id,uint32_t*nid){
	int length;
	while(id){
		const fdt32_t*value=blob_property(tree,id,"numa-node-id",&length);
		if(value){
			if(length<4||length%4)return EINVAL;
			*nid=fdt32_to_cpu(*value);
			return 0;
		}
		if(length!=-FDT_ERR_NOTFOUND)return EINVAL;
		id=blob_parent(tree,id);
	}
	return ENOENT;
}

static struct device**blob_device_slot(of_tree*tree,uint32_t id){
	return tree->data?&((struct device**)tree->data)[id/4]:NULL;
}

static void blob_destroy(of_tree*tree){
	free(tree->data);
}

const of_tree_ops of_blob_ops={
	.next_node=blob_next_node,
	.lookup=blob_lookup,.offset=blob_offset,.parent=blob_parent,
	.child=blob_child,.sibling=blob_sibling,.phandle=blob_phandle,
	.compatible=blob_compatible,.property=blob_property,
	.next_property=blob_next_property,.name=blob_name,.path=blob_path,.cells=blob_cells,
	.numa=blob_numa,.device_slot=blob_device_slot,.destroy=blob_destroy,
};

static const of_backend_driver blob_backend={
	.backend=OF_BACKEND_BLOB,.name="blob",.build=blob_build,
};
REGISTER_OF_BACKEND(blob_backend);
