/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"tree-private.h"
#include<kernel/core/cmdline.h>

static bool index_fail_test;
REGISTER_EARLY_CMDLINE(of_index_fail){
	.key="of.index_fail",
	.type=cmd_cb_bool,
	.target.boolean=&index_fail_test,
	.val_len=sizeof(index_fail_test),
};

typedef struct index_node{
	int offset,ac,sc,numa_error;
	uint32_t parent,child,sibling,first_prop,nr_props,phandle,nid;
	struct device*device;
}index_node;

typedef struct index_prop{
	uint32_t key;
	int offset;
}index_prop;

typedef struct index_key{
	const char*name;
	uint32_t seen_node;
	unsigned kind;
}index_key;

enum{KEY_GENERAL,KEY_ADDRESS,KEY_SIZE,KEY_NUMA,KEY_PHANDLE,KEY_LINUX_PHANDLE,KEY_COMPATIBLE};

static unsigned property_kind(const char*name){
	if(!strcmp(name,"#address-cells"))return KEY_ADDRESS;
	if(!strcmp(name,"#size-cells"))return KEY_SIZE;
	if(!strcmp(name,"numa-node-id"))return KEY_NUMA;
	if(!strcmp(name,"phandle"))return KEY_PHANDLE;
	if(!strcmp(name,"linux,phandle"))return KEY_LINUX_PHANDLE;
	if(!strcmp(name,"compatible"))return KEY_COMPATIBLE;
	return KEY_GENERAL;
}

typedef struct index_compat{
	const char*name;
	uint32_t node;
}index_compat;

typedef struct index_phandle{
	uint32_t value,node;
}index_phandle;

typedef struct blob_index{
	index_node*nodes;
	index_prop*props;
	index_key*keys;
	index_compat*compat;
	index_phandle*phandles;
	uint32_t key_mask,phandle_mask,nr_compat;
}blob_index;

static uint32_t string_hash(const char*name){
	uint32_t hash=2166136261U;
	while(*name)hash=(hash^(uint8_t)*name++)*16777619U;
	return hash;
}

static uint32_t table_size(size_t count){
	uint32_t size=2;
	while(size<count*2&&size<(1U<<30))size*=2;
	return size;
}

static uint32_t index_key_get(of_tree*tree,const char*name,bool insert){
	blob_index*index=tree->data;
	uint32_t slot=string_hash(name)&index->key_mask;
	for(uint32_t i=0;i<=index->key_mask;i++,slot=(slot+1)&index->key_mask){
		index_key*key=&index->keys[slot];
		if(insert)tree->stats.build_steps++;
		if(key->name){if(!strcmp(key->name,name))return slot+1;}
		else{
			if(insert){key->name=name;key->kind=property_kind(name);}
			return insert?slot+1:0;
		}
	}
	return 0;
}

static uint32_t index_lookup(of_tree*tree,int offset){
	blob_index*index=tree->data;
	size_t lo=0,hi=tree->stats.nodes;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		if(index->nodes[mid].offset<offset)lo=mid+1;
		else hi=mid;
	}
	return lo<tree->stats.nodes&&index->nodes[lo].offset==offset?(uint32_t)lo+1:0;
}

static int index_offset(of_tree*tree,uint32_t id){
	blob_index*index=tree->data;
	return id&&id<=tree->stats.nodes?index->nodes[id-1].offset:-FDT_ERR_NOTFOUND;
}

static uint32_t index_next_node(of_tree*tree,uint32_t previous){
	return previous<tree->stats.nodes?previous+1:0;
}

static uint32_t index_parent(of_tree*tree,uint32_t id){
	blob_index*index=tree->data;
	return index->nodes[id-1].parent;
}

static uint32_t index_child(of_tree*tree,uint32_t id){
	blob_index*index=tree->data;
	return index->nodes[id-1].child;
}

static uint32_t index_sibling(of_tree*tree,uint32_t id){
	blob_index*index=tree->data;
	return index->nodes[id-1].sibling;
}

static uint32_t index_phandle_find(of_tree*tree,uint32_t value){
	blob_index*index=tree->data;
	uint32_t slot=value&index->phandle_mask;
	if(!value||value==UINT32_MAX)return 0;
	for(uint32_t i=0;i<=index->phandle_mask;i++,slot=(slot+1)&index->phandle_mask){
		index_phandle*entry=&index->phandles[slot];
		if(!entry->value)return 0;
		if(entry->value==value)return entry->node;
	}
	return 0;
}

static int compare_compat(const void*a,const void*b){
	const index_compat*x=a,*y=b;
	int order=strcmp(x->name,y->name);
	return order?order:(x->node>y->node)-(x->node<y->node);
}

static void compat_sift(index_compat*entries,size_t root,size_t count){
	while(root<count/2){
		size_t child=root*2+1;
		if(child+1<count&&compare_compat(&entries[child],&entries[child+1])<0)child++;
		if(compare_compat(&entries[root],&entries[child])>=0)return;
		index_compat tmp=entries[root];entries[root]=entries[child];entries[child]=tmp;
		root=child;
	}
}

static void compat_sort(index_compat*entries,size_t count){
	for(size_t i=count/2;i;i--)compat_sift(entries,i-1,count);
	for(size_t i=count;i>1;i--){
		index_compat tmp=entries[0];entries[0]=entries[i-1];entries[i-1]=tmp;
		compat_sift(entries,0,i-1);
	}
}

static uint32_t index_compatible(of_tree*tree,uint32_t previous,const char*name){
	blob_index*index=tree->data;
	size_t lo=0,hi=index->nr_compat;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		index_compat*entry=&index->compat[mid];
		int order=strcmp(entry->name,name);
		if(order<0||(!order&&entry->node<=previous))lo=mid+1;
		else hi=mid;
	}
	return lo<index->nr_compat&&!strcmp(index->compat[lo].name,name)?index->compat[lo].node:0;
}

static const void*index_property(of_tree*tree,uint32_t id,const char*name,int*length){
	blob_index*index=tree->data;
	index_node*node=&index->nodes[id-1];
	uint32_t key=index_key_get(tree,name,false);
	for(uint32_t i=0;key&&i<node->nr_props;i++){
		index_prop*prop=&index->props[node->first_prop+i];
		if(prop->key==key)return fdt_getprop_by_offset(tree->blob,prop->offset,NULL,length);
	}
	if(length)*length=-FDT_ERR_NOTFOUND;
	return NULL;
}

static int index_next_property(of_tree*tree,uint32_t id,of_prop_iter*iter){
	blob_index*index=tree->data;
	index_node*node=&index->nodes[id-1];
	if(iter->position>=node->nr_props)return ENOENT;
	index_prop*prop=&index->props[node->first_prop+iter->position++];
	iter->name=index->keys[prop->key-1].name;
	iter->value=fdt_getprop_by_offset(tree->blob,prop->offset,NULL,&iter->length);
	return iter->value?0:EINVAL;
}

static const char*index_name(of_tree*tree,uint32_t id,int*length){
	return fdt_get_name(tree->blob,index_offset(tree,id),length);
}

static int index_cells(of_tree*tree,uint32_t id,bool address){
	blob_index*index=tree->data;
	return address?index->nodes[id-1].ac:index->nodes[id-1].sc;
}

static int index_numa(of_tree*tree,uint32_t id,uint32_t*nid){
	blob_index*index=tree->data;
	index_node*node=&index->nodes[id-1];
	*nid=node->nid;
	return node->numa_error;
}

static struct device**index_device_slot(of_tree*tree,uint32_t id){
	blob_index*index=tree->data;
	return &index->nodes[id-1].device;
}

static void index_destroy(of_tree*tree){
	blob_index*index=tree->data;
	if(!index)return;
	free(index->nodes);free(index->props);free(index->keys);
	free(index->compat);free(index->phandles);free(index);
	tree->data=NULL;
}

static const of_tree_ops index_ops={
	.next_node=index_next_node,
	.lookup=index_lookup,.offset=index_offset,.parent=index_parent,
	.child=index_child,.sibling=index_sibling,.phandle=index_phandle_find,
	.compatible=index_compatible,.property=index_property,
	.next_property=index_next_property,.name=index_name,.cells=index_cells,
	.numa=index_numa,.device_slot=index_device_slot,.destroy=index_destroy,
};

static uint32_t flat_compatible(of_tree*tree,uint32_t previous,const char*name){
	int start=index_offset(tree,previous);
	int offset=fdt_node_offset_by_compatible(tree->blob,start<0?-1:start,name);
	return offset<0?0:index_lookup(tree,offset);
}

static const void*flat_property(of_tree*tree,uint32_t id,const char*name,int*length){
	return of_blob_ops.property(tree,(uint32_t)index_offset(tree,id)+1,name,length);
}

static int flat_next_property(of_tree*tree,uint32_t id,of_prop_iter*iter){
	return of_blob_ops.next_property(tree,(uint32_t)index_offset(tree,id)+1,iter);
}

static int flat_numa(of_tree*tree,uint32_t id,uint32_t*nid){
	blob_index*index=tree->data;
	index_node*node=&index->nodes[id-1];
	if(!node->numa_error)*nid=node->nid;
	return node->numa_error;
}

static const of_tree_ops flat_ops={
	.next_node=index_next_node,
	.lookup=index_lookup,.offset=index_offset,.parent=index_parent,
	.child=index_child,.sibling=index_sibling,.phandle=index_phandle_find,
	.compatible=flat_compatible,.property=flat_property,
	.next_property=flat_next_property,.name=index_name,.cells=index_cells,
	.numa=flat_numa,.device_slot=index_device_slot,.destroy=index_destroy,
};

static void flat_node_values(fdt blob,index_node*node){
	int length;
	const fdt32_t*value=fdt_getprop(blob,node->offset,"#address-cells",&length);
	if(value)node->ac=length==4?(int)fdt32_to_cpu(*value):-1;
	value=fdt_getprop(blob,node->offset,"#size-cells",&length);
	if(value)node->sc=length==4?(int)fdt32_to_cpu(*value):-1;
	value=fdt_getprop(blob,node->offset,"numa-node-id",&length);
	if(value){
		bool valid=length>=4&&!(length%4);
		node->nid=valid?fdt32_to_cpu(*value):0;
		node->numa_error=valid?0:EINVAL;
	}
	node->phandle=fdt_get_phandle(blob,node->offset);
}

static int build_index(of_tree*tree,bool flat){
	blob_index*index;
	int depth=-1,offset=0,next,max_depth=0;
	size_t nr_phandles=0,nr_compat=0;
	uint32_t id=0,position=0,*stack=NULL,*last=NULL,*name_keys=NULL;
	const char*structure=(const char*)tree->blob+fdt_off_dt_struct(tree->blob);
	const char*strings=(const char*)tree->blob+fdt_off_dt_strings(tree->blob);
	uint32_t tag;
	bool ended=false;
	if(fdt_num_mem_rsv(tree->blob)<0)return EINVAL;
	/* Validate and count together instead of walking the blob a third time. */
	for(;;){
		tag=fdt_next_tag(tree->blob,offset,&next);
		if(next<0||(ended&&tag!=FDT_END))return EINVAL;
		if(tag==FDT_END){if(depth!=-1||!tree->stats.nodes)return EINVAL;break;}
		tree->stats.build_steps++;
		if(tag==FDT_BEGIN_NODE){
			depth++;tree->stats.nodes++;
			if(!depth){
				int length;
				const char*name=fdt_get_name(tree->blob,offset,&length);
				if(offset||!name||length)return EINVAL;
			}
			if(depth>max_depth)max_depth=depth;
		}else if(tag==FDT_END_NODE){
			if(depth<0)return EINVAL;
			if(--depth<0)ended=true;
		}
		else if(tag==FDT_PROP){
			if(depth<0)return EINVAL;
			const struct fdt_property*prop=(const void*)(structure+offset);
			int length=(int)fdt32_to_cpu(prop->len);
			const char*name=fdt_get_string(tree->blob,(int)fdt32_to_cpu(prop->nameoff),NULL);
			const char*value=prop->data;
			if(!name)return EINVAL;
			tree->stats.properties++;
			if((name[0]=='p'&&!strcmp(name,"phandle"))||
				(name[0]=='l'&&!strcmp(name,"linux,phandle")))nr_phandles++;
			if(!flat&&name[0]=='c'&&!strcmp(name,"compatible")){
				while(length>0){
					const char*end=memchr(value,0,(size_t)length);
					if(!end)break;
					nr_compat++;length-=(int)(end-value)+1;value=end+1;
				}
			}
		}else if(tag!=FDT_NOP)return EINVAL;
		offset=next;
	}
	if(!tree->stats.nodes)return EINVAL;
	index=zalloc(sizeof(*index));
	if(!index)return ENOMEM;
	tree->data=index;
	index->key_mask=table_size(MIN(tree->stats.properties,(size_t)fdt_size_dt_strings(tree->blob)))-1;
	index->phandle_mask=table_size(nr_phandles)-1;
	if(tree->stats.nodes>SIZE_MAX/sizeof(*index->nodes)||
		tree->stats.properties>SIZE_MAX/sizeof(*index->props)||
		(size_t)index->key_mask+1>SIZE_MAX/sizeof(*index->keys)||
		(size_t)index->phandle_mask+1>SIZE_MAX/sizeof(*index->phandles)||
		nr_compat>SIZE_MAX/sizeof(*index->compat))goto nomem;
	index->nodes=zalloc(tree->stats.nodes*sizeof(*index->nodes));
	index->phandles=zalloc(((size_t)index->phandle_mask+1)*sizeof(*index->phandles));
	stack=zalloc(((size_t)max_depth+1)*sizeof(*stack));
	last=zalloc(((size_t)max_depth+1)*sizeof(*last));
	if(!index->nodes||!index->phandles||!stack||!last)goto nomem;
	if(!flat){
		index->props=zalloc(MAX(tree->stats.properties,1)*sizeof(*index->props));
		index->keys=zalloc(((size_t)index->key_mask+1)*sizeof(*index->keys));
		index->compat=zalloc(MAX(nr_compat,1)*sizeof(*index->compat));
		if(!index->props||!index->keys||!index->compat)goto nomem;
		if(fdt_size_dt_strings(tree->blob)<=tree->stats.properties&&
			(size_t)fdt_size_dt_strings(tree->blob)<=SIZE_MAX/sizeof(*name_keys))
			name_keys=zalloc((size_t)fdt_size_dt_strings(tree->blob)*sizeof(*name_keys));
	}
	offset=0;depth=-1;
	bool primary=false;
	while((tag=fdt_next_tag(tree->blob,offset,&next))!=FDT_END){
		tree->stats.build_steps++;
		if(tag==FDT_BEGIN_NODE){
			index_node*node=&index->nodes[id++];
			depth++;primary=false;
			node->offset=offset;node->first_prop=position;
			node->parent=depth?stack[depth-1]:0;
			if(depth){
				index_node*parent=&index->nodes[node->parent-1];
				if(!parent->child)parent->child=id;
				else index->nodes[last[depth]-1].sibling=id;
				node->ac=parent->ac;node->sc=parent->sc;
				node->nid=parent->nid;node->numa_error=parent->numa_error;
			}else{node->ac=node->sc=-FDT_ERR_NOTFOUND;node->numa_error=ENOENT;}
			stack[depth]=last[depth]=id;
			if(flat)flat_node_values(tree->blob,node);
		}else if(tag==FDT_END_NODE)depth--;
		else if(tag==FDT_PROP&&!flat){
			index_node*node=&index->nodes[stack[depth]-1];
			if(node->child){offset=next;continue;}
			const struct fdt_property*prop=(const void*)(structure+offset);
			int length=(int)fdt32_to_cpu(prop->len);
			uint32_t nameoff=fdt32_to_cpu(prop->nameoff);
			const char*name=strings+nameoff;
			const fdt32_t*value=(const void*)prop->data;
			uint32_t key=name_keys?name_keys[nameoff]:0;
			if(!key){
				key=index_key_get(tree,name,true);
				if(name_keys)name_keys[nameoff]=key;
			}
			index->props[position++]=(index_prop){.key=key,.offset=offset};
			node->nr_props++;tree->stats.build_steps++;
			if(index->keys[key-1].seen_node==stack[depth]){offset=next;continue;}
			index->keys[key-1].seen_node=stack[depth];
			switch(index->keys[key-1].kind){
			case KEY_ADDRESS:node->ac=length==4?(int)fdt32_to_cpu(*value):-1;break;
			case KEY_SIZE:node->sc=length==4?(int)fdt32_to_cpu(*value):-1;break;
			case KEY_NUMA:{
				bool valid=length>=4&&!(length%4);
				node->nid=valid?fdt32_to_cpu(*value):0;node->numa_error=valid?0:EINVAL;
				break;
			}
			case KEY_PHANDLE:
				if(length==4){node->phandle=fdt32_to_cpu(*value);primary=true;}
				break;
			case KEY_LINUX_PHANDLE:
				if(length==4&&!primary)node->phandle=fdt32_to_cpu(*value);
				break;
			case KEY_COMPATIBLE:{
				const char*compatible=prop->data;
				while(length>0){
					const char*end=memchr(compatible,0,(size_t)length);
					if(!end)break;
					index->compat[index->nr_compat++]=(index_compat){compatible,stack[depth]};
					length-=(int)(end-compatible)+1;compatible=end+1;
				}
				break;
			}
			default:break;
			}
		}
		offset=next;
	}
	for(uint32_t i=0;i<tree->stats.nodes;i++){
		index_node*node=&index->nodes[i];
		if(node->phandle&&node->phandle!=UINT32_MAX){
			uint32_t slot=node->phandle&index->phandle_mask;
			while(index->phandles[slot].value&&index->phandles[slot].value!=node->phandle){
				slot=(slot+1)&index->phandle_mask;tree->stats.build_steps++;
			}
			if(!index->phandles[slot].value)
				index->phandles[slot]=(index_phandle){node->phandle,i+1};
		}
	}
	tree->stats.bytes=sizeof(*tree)+sizeof(*index)+tree->stats.nodes*sizeof(*index->nodes)+
		((size_t)index->phandle_mask+1)*sizeof(*index->phandles);
	if(!flat){
		compat_sort(index->compat,index->nr_compat);
		tree->stats.bytes+=tree->stats.properties*sizeof(*index->props)+
			((size_t)index->key_mask+1)*sizeof(*index->keys)+nr_compat*sizeof(*index->compat);
	}
	tree->ops=flat?&flat_ops:&index_ops;
	free(stack);free(last);free(name_keys);
	return 0;
nomem:
	free(stack);free(last);free(name_keys);index_destroy(tree);
	return ENOMEM;
}

int of_index_build(of_tree*tree){
	return build_index(tree,false);
}

int of_blob_index_build(of_tree*tree){
	return build_index(tree,true);
}

static int index_build(of_tree*tree,bool fail){
	return fail?ENOMEM:of_index_build(tree);
}

static const of_backend_driver index_backend={
	.backend=OF_BACKEND_INDEX,.name="index",.build=index_build,
	.fail_test=&index_fail_test,
};
REGISTER_OF_BACKEND(index_backend);
