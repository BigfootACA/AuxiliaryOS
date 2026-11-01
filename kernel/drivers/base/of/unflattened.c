/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"tree-private.h"
#include<kernel/core/cmdline.h>

static bool unflattened_fail_test;
REGISTER_EARLY_CMDLINE(of_unflattened_fail){
	.key="of.unflattened_fail",
	.type=cmd_cb_bool,
	.target.boolean=&unflattened_fail_test,
	.val_len=sizeof(unflattened_fail_test),
};

typedef struct tree_property{
	struct tree_property*next;
	const void*value;
	uint32_t key;
	int length;
}tree_property;

typedef struct tree_node{
	struct tree_node*parent,*child,*sibling;
	tree_property*properties;
	const char*name;
	struct device*device;
	uint32_t id,nid,nr_props;
	int offset,ac,sc,numa_error;
}tree_node;

typedef struct tree_compatible{
	const char*name;
	uint32_t id;
}tree_compatible;

typedef struct tree_phandle{
	uint32_t value,id;
}tree_phandle;

typedef struct unflattened_tree{
	tree_node*nodes;
	tree_property*properties;
	const char**keys;
	tree_compatible*compatible;
	tree_phandle*phandles;
	char*storage;
	uint32_t key_mask,phandle_mask;
	size_t nr_compatible;
}unflattened_tree;

static uint32_t table_capacity(size_t count){
	uint32_t capacity=2;
	if(count>UINT32_MAX/2)return 0;
	while(capacity<count*2){
		if(capacity>UINT32_MAX/2)return 0;
		capacity*=2;
	}
	return capacity;
}

static uint32_t property_key(of_tree*tree,const char*name,bool insert){
	unflattened_tree*data=tree->data;
	uint32_t hash=2166136261U;
	for(const char*p=name;*p;p++)hash=(hash^(uint8_t)*p)*16777619U;
	uint32_t slot=hash&data->key_mask;
	for(uint32_t i=0;i<=data->key_mask;i++,slot=(slot+1)&data->key_mask){
		if(insert)tree->stats.build_steps++;
		if(data->keys[slot]){
			if(!strcmp(data->keys[slot],name))return slot+1;
		}else{
			if(insert)data->keys[slot]=name;
			return insert?slot+1:0;
		}
	}
	return 0;
}

static uint32_t tree_lookup(of_tree*tree,int offset){
	unflattened_tree*data=tree->data;
	size_t lo=0,hi=tree->stats.nodes;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		if(data->nodes[mid].offset<offset)lo=mid+1;
		else hi=mid;
	}
	return lo<tree->stats.nodes&&data->nodes[lo].offset==offset?(uint32_t)lo+1:0;
}

static int tree_offset(of_tree*tree,uint32_t id){
	unflattened_tree*data=tree->data;
	return id&&id<=tree->stats.nodes?data->nodes[id-1].offset:-FDT_ERR_NOTFOUND;
}

static uint32_t tree_next_node(of_tree*tree,uint32_t previous){
	return previous<tree->stats.nodes?previous+1:0;
}

static uint32_t tree_parent(of_tree*tree,uint32_t id){
	unflattened_tree*data=tree->data;
	tree_node*node=data->nodes[id-1].parent;
	return node?node->id:0;
}

static uint32_t tree_child(of_tree*tree,uint32_t id){
	unflattened_tree*data=tree->data;
	tree_node*node=data->nodes[id-1].child;
	return node?node->id:0;
}

static uint32_t tree_sibling(of_tree*tree,uint32_t id){
	unflattened_tree*data=tree->data;
	tree_node*node=data->nodes[id-1].sibling;
	return node?node->id:0;
}

static uint32_t tree_phandle_find(of_tree*tree,uint32_t value){
	unflattened_tree*data=tree->data;
	uint32_t slot=value&data->phandle_mask;
	if(!value||value==UINT32_MAX)return 0;
	for(uint32_t i=0;i<=data->phandle_mask;i++,slot=(slot+1)&data->phandle_mask){
		tree_phandle*entry=&data->phandles[slot];
		if(!entry->value)return 0;
		if(entry->value==value)return entry->id;
	}
	return 0;
}

static int compatible_compare(const tree_compatible*a,const tree_compatible*b){
	int order=strcmp(a->name,b->name);
	return order?order:(a->id>b->id)-(a->id<b->id);
}

static void compatible_sift(of_tree*tree,size_t root,size_t count){
	unflattened_tree*data=tree->data;
	tree_compatible*entries=data->compatible;
	while(root<count/2){
		size_t child=root*2+1;
		tree->stats.build_steps++;
		if(child+1<count&&compatible_compare(&entries[child],&entries[child+1])<0)child++;
		if(compatible_compare(&entries[root],&entries[child])>=0)return;
		tree_compatible tmp=entries[root];entries[root]=entries[child];entries[child]=tmp;
		root=child;
	}
}

static void compatible_sort(of_tree*tree){
	unflattened_tree*data=tree->data;
	size_t count=data->nr_compatible;
	for(size_t i=count/2;i;i--)compatible_sift(tree,i-1,count);
	for(size_t i=count;i>1;i--){
		tree_compatible tmp=data->compatible[0];
		data->compatible[0]=data->compatible[i-1];data->compatible[i-1]=tmp;
		compatible_sift(tree,0,i-1);
	}
}

static uint32_t tree_compatible_next(of_tree*tree,uint32_t previous,const char*name){
	unflattened_tree*data=tree->data;
	size_t lo=0,hi=data->nr_compatible;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		tree_compatible*entry=&data->compatible[mid];
		int order=strcmp(entry->name,name);
		if(order<0||(!order&&entry->id<=previous))lo=mid+1;
		else hi=mid;
	}
	return lo<data->nr_compatible&&!strcmp(data->compatible[lo].name,name)?data->compatible[lo].id:0;
}

static const void*tree_property_get(of_tree*tree,uint32_t id,const char*name,int*length){
	unflattened_tree*data=tree->data;
	uint32_t key=property_key(tree,name,false);
	for(tree_property*prop=key?data->nodes[id-1].properties:NULL;prop;prop=prop->next){
		if(prop->key!=key)continue;
		if(length)*length=prop->length;
		return prop->value;
	}
	if(length)*length=-FDT_ERR_NOTFOUND;
	return NULL;
}

static int tree_property_next(of_tree*tree,uint32_t id,of_prop_iter*iter){
	unflattened_tree*data=tree->data;
	tree_node*node=&data->nodes[id-1];
	if(iter->position>=node->nr_props)return ENOENT;
	size_t position=(size_t)(node->properties-data->properties)+iter->position;
	tree_property*prop=&data->properties[position];
	iter->position++;
	iter->name=data->keys[prop->key-1];iter->value=prop->value;iter->length=prop->length;
	return 0;
}

static const char*tree_name(of_tree*tree,uint32_t id,int*length){
	unflattened_tree*data=tree->data;
	const char*name=data->nodes[id-1].name;
	if(length)*length=(int)strlen(name);
	return name;
}

static int tree_cells(of_tree*tree,uint32_t id,bool address){
	unflattened_tree*data=tree->data;
	return address?data->nodes[id-1].ac:data->nodes[id-1].sc;
}

static int tree_numa(of_tree*tree,uint32_t id,uint32_t*nid){
	unflattened_tree*data=tree->data;
	*nid=data->nodes[id-1].nid;
	return data->nodes[id-1].numa_error;
}

static struct device**tree_device_slot(of_tree*tree,uint32_t id){
	unflattened_tree*data=tree->data;
	return &data->nodes[id-1].device;
}

static void tree_destroy(of_tree*tree){
	unflattened_tree*data=tree->data;
	if(!data)return;
	free(data->nodes);free(data->properties);free(data->keys);
	free(data->compatible);free(data->phandles);free(data->storage);free(data);
	tree->data=NULL;
}

static const of_tree_ops unflattened_ops={
	.next_node=tree_next_node,
	.lookup=tree_lookup,.offset=tree_offset,.parent=tree_parent,
	.child=tree_child,.sibling=tree_sibling,.phandle=tree_phandle_find,
	.compatible=tree_compatible_next,.property=tree_property_get,
	.next_property=tree_property_next,.name=tree_name,.cells=tree_cells,
	.numa=tree_numa,.device_slot=tree_device_slot,.destroy=tree_destroy,
};

static void*tree_array(of_tree*tree,size_t count,size_t size){
	if(!count)count=1;
	if(count>SIZE_MAX/size||tree->stats.bytes>SIZE_MAX-count*size)return NULL;
	void*memory=zalloc(count*size);
	if(memory)tree->stats.bytes+=count*size;
	return memory;
}

static bool storage_add(size_t*size,size_t length){
	length=MAX(length,1);
	if(length>SIZE_MAX-7)return false;
	length=(length+7)&~(size_t)7;
	if(*size>SIZE_MAX-length)return false;
	*size+=length;
	return true;
}

static void*storage_copy(char**cursor,const void*source,size_t length){
	char*result=*cursor;
	memcpy(result,source,length);
	*cursor+=(MAX(length,1)+7)&~(size_t)7;
	return result;
}

static uint32_t source_phandle(of_tree*source,uint32_t id){
	int length;
	const fdt32_t*value=source->ops->property(source,id,"phandle",&length);
	if(!value||length!=4)value=source->ops->property(source,id,"linux,phandle",&length);
	return value&&length==4?fdt32_to_cpu(*value):0;
}

static int unflattened_build(of_tree*tree,bool fail){
	/* The validated index is staging metadata, never part of the resulting tree. */
	of_tree source={.blob=tree->blob};
	unflattened_tree*data=NULL;
	size_t storage=0,compatible_count=0,property_count=0;
	int error=of_index_build(&source);
	if(error)return error;
	tree->stats=source.stats;tree->stats.bytes=sizeof(*tree)+sizeof(*data);
	uint32_t key_capacity=table_capacity(MIN(source.stats.properties,(size_t)fdt_size_dt_strings(source.blob)));
	uint32_t phandle_capacity=table_capacity(source.stats.nodes);
	if(!key_capacity||!phandle_capacity){error=EOVERFLOW;goto done;}
	data=zalloc(sizeof(*data));
	if(!data){error=ENOMEM;goto done;}
	tree->data=data;
	data->key_mask=key_capacity-1;data->phandle_mask=phandle_capacity-1;
	data->nodes=tree_array(tree,source.stats.nodes,sizeof(*data->nodes));
	data->properties=tree_array(tree,source.stats.properties,sizeof(*data->properties));
	data->keys=tree_array(tree,key_capacity,sizeof(*data->keys));
	data->phandles=tree_array(tree,phandle_capacity,sizeof(*data->phandles));
	if(!data->nodes||!data->properties||!data->keys||!data->phandles){error=ENOMEM;goto done;}
	if(fail){error=ENOMEM;goto done;}
	for(uint32_t id=1;id<=source.stats.nodes;id++){
		tree->stats.build_steps++;
		const char*name=source.ops->name(&source,id,NULL);
		if(!storage_add(&storage,strlen(name)+1)){error=EOVERFLOW;goto done;}
		of_prop_iter iter={0};
		bool compatible_seen=false;
		while(!source.ops->next_property(&source,id,&iter)){
			tree->stats.build_steps++;
			if(!property_key(tree,iter.name,true)){error=EOVERFLOW;goto done;}
			if(!storage_add(&storage,(size_t)iter.length)){error=EOVERFLOW;goto done;}
			if(compatible_seen||strcmp(iter.name,"compatible"))continue;
			compatible_seen=true;
			const char*value=iter.value;
			int length=iter.length;
			while(length>0){
				const char*end=memchr(value,0,(size_t)length);
				if(!end)break;
				compatible_count++;length-=(int)(end-value)+1;value=end+1;
			}
		}
	}
	for(uint32_t key=0;key<key_capacity;key++){
		if(data->keys[key]&&!storage_add(&storage,strlen(data->keys[key])+1)){
			error=EOVERFLOW;goto done;
		}
	}
	data->storage=tree_array(tree,storage,1);
	data->compatible=tree_array(tree,compatible_count,sizeof(*data->compatible));
	if(!data->storage||!data->compatible){error=ENOMEM;goto done;}
	char*cursor=data->storage;
	for(uint32_t key=0;key<key_capacity;key++)
		if(data->keys[key])data->keys[key]=storage_copy(&cursor,data->keys[key],strlen(data->keys[key])+1);
	for(uint32_t id=1;id<=source.stats.nodes;id++){
		tree->stats.build_steps++;
		tree_node*node=&data->nodes[id-1];
		uint32_t parent=source.ops->parent(&source,id),child=source.ops->child(&source,id);
		uint32_t sibling=source.ops->sibling(&source,id),phandle=source_phandle(&source,id);
		const char*name=source.ops->name(&source,id,NULL);
		node->id=id;node->offset=source.ops->offset(&source,id);
		node->parent=parent?&data->nodes[parent-1]:NULL;
		node->child=child?&data->nodes[child-1]:NULL;
		node->sibling=sibling?&data->nodes[sibling-1]:NULL;
		node->ac=source.ops->cells(&source,id,true);node->sc=source.ops->cells(&source,id,false);
		node->numa_error=source.ops->numa(&source,id,&node->nid);
		node->name=storage_copy(&cursor,name,strlen(name)+1);
		if(phandle&&phandle!=UINT32_MAX){
			uint32_t slot=phandle&data->phandle_mask;
			while(data->phandles[slot].value&&data->phandles[slot].value!=phandle){
				slot=(slot+1)&data->phandle_mask;tree->stats.build_steps++;
			}
			if(!data->phandles[slot].value)data->phandles[slot]=(tree_phandle){phandle,id};
		}
		of_prop_iter iter={0};
		tree_property**tail=&node->properties;
		bool compatible_seen=false;
		while(!source.ops->next_property(&source,id,&iter)){
			tree->stats.build_steps++;
			tree_property*prop=&data->properties[property_count++];
			node->nr_props++;
			prop->key=property_key(tree,iter.name,false);prop->length=iter.length;
			prop->value=storage_copy(&cursor,iter.value,(size_t)iter.length);
			*tail=prop;tail=&prop->next;
			if(compatible_seen||strcmp(iter.name,"compatible"))continue;
			compatible_seen=true;
			const char*value=prop->value;
			int length=prop->length;
			while(length>0){
				const char*end=memchr(value,0,(size_t)length);
				if(!end)break;
				data->compatible[data->nr_compatible++]=(tree_compatible){value,id};
				length-=(int)(end-value)+1;value=end+1;
			}
		}
	}
	assert((size_t)(cursor-data->storage)==storage);
	compatible_sort(tree);
	tree->ops=&unflattened_ops;
done:
	source.ops->destroy(&source);
	if(error)tree_destroy(tree);
	return error;
}

static const of_backend_driver unflattened_backend={
	.backend=OF_BACKEND_UNFLATTENED,.name="unflattened",.build=unflattened_build,
	.fail_test=&unflattened_fail_test,
};
REGISTER_OF_BACKEND(unflattened_backend);
