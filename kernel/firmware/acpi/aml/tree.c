/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"aml-private.h"

static bool expression(aml_kind kind){
	return kind==AML_INTEGER||kind==AML_STRING||kind==AML_BUFFER||kind==AML_PACKAGE||kind==AML_REFERENCE;
}

static bool accepts(const aml_node*parent,aml_kind kind){
	if(!parent)return kind==AML_ROOT;
	switch(parent->kind){
		case AML_ROOT:
		case AML_SCOPE:
		case AML_DEVICE:return kind==AML_SCOPE||kind==AML_DEVICE||kind==AML_NAME||kind==AML_METHOD||kind==AML_RAW;
		case AML_METHOD:return kind==AML_RETURN||kind==AML_NAME;
		case AML_PACKAGE:return parent->children<UINT8_MAX&&expression(kind);
		case AML_NAME:
		case AML_RETURN:return !parent->children&&expression(kind);
		default:return false;
	}
}

static aml_node*new_node(aml_tree*tree,aml_node*parent,aml_kind kind,const void*payload,size_t size){
	if(!tree||!accepts(parent,kind)||(!payload&&size))EPRET(EINVAL);
	if(parent&&parent->depth>=AML_DEPTH_LIMIT)EPRET(E2BIG);
	if(tree->count==AML_NODE_LIMIT||size>SIZE_MAX-sizeof(aml_node))EPRET(E2BIG);
	size_t allocation=sizeof(aml_node)+size;
	if(allocation>tree->limit-tree->used)EPRET(E2BIG);
	aml_node*node=zalloc(allocation);
	if(!node)return NULL;
	node->tree=tree;
	node->kind=kind;
	node->parent=parent;
	node->depth=parent?parent->depth+1:0;
	node->allocation_size=allocation;
	node->payload_size=size;
	if(size)memcpy(node->payload,payload,size);
	node->allocated_next=tree->allocated;
	tree->allocated=node;
	tree->used+=allocation;
	tree->count++;
	if(parent){
		if(parent->last)parent->last->next=node;
		else parent->first=node;
		parent->last=node;
		parent->children++;
	}
	return node;
}

aml_tree*aml_tree_create(size_t memory_limit){
	if(memory_limit<sizeof(aml_tree)+sizeof(aml_node)||memory_limit>AML_MEMORY_LIMIT)EPRET(EINVAL);
	aml_tree*tree=zalloc(sizeof(*tree));
	if(!tree)return NULL;
	tree->limit=memory_limit;
	tree->used=sizeof(*tree);
	if(!(tree->root=new_node(tree,NULL,AML_ROOT,NULL,0))){
		free(tree);
		return NULL;
	}
	return tree;
}

void aml_tree_destroy(aml_tree*tree){
	if(!tree)return;
	aml_node*node=tree->allocated;
	while(node){
		aml_node*next=node->allocated_next;
		free(node);
		node=next;
	}
	free(tree);
}

aml_node*aml_tree_root(aml_tree*tree){
	return tree?tree->root:NULL;
}

static aml_node*named_node(aml_node*parent,aml_kind kind,const char*name){
	size_t encoded;
	char path[AML_NAME_LIMIT],payload[AML_NAME_LIMIT*2];
	int error=aml_name_size(name,&encoded);
	if(error)EPRET(error);
	if(!parent)EPRET(EINVAL);
	/* Device/Name/Method declarations introduce one segment at this scope. */
	if(kind!=AML_SCOPE&&kind!=AML_REFERENCE&&strlen(name)!=4)EPRET(EINVAL);
	if(kind==AML_REFERENCE)return new_node(parent->tree,parent,kind,name,strlen(name)+1);
	if((error=aml_namespace_path(parent,name,path,sizeof(path))))EPRET(error);
	if(kind!=AML_SCOPE&&aml_namespace_conflict(parent->tree,path))EPRET(EEXIST);
	size_t name_size=strlen(name)+1,path_size=strlen(path)+1;
	memcpy(payload,name,name_size);
	memcpy(payload+name_size,path,path_size);
	aml_node*node=new_node(parent->tree,parent,kind,payload,name_size+path_size);
	if(node)node->namespace_offset=name_size;
	return node;
}

aml_node*aml_scope(aml_node*parent,const char*name){
	return named_node(parent,AML_SCOPE,name);
}

aml_node*aml_device(aml_node*parent,const char*name){
	return named_node(parent,AML_DEVICE,name);
}

aml_node*aml_name(aml_node*parent,const char*name){
	return named_node(parent,AML_NAME,name);
}

aml_node*aml_method(aml_node*parent,const char*name,aml_method_attributes attributes){
	if(attributes.arguments>7||attributes.synchronization>15||(!attributes.serialized&&attributes.synchronization))EPRET(EINVAL);
	aml_node*node=named_node(parent,AML_METHOD,name);
	if(node)node->value=attributes.arguments|(attributes.serialized?8:0)|(attributes.synchronization<<4);
	return node;
}

aml_node*aml_return(aml_node*parent){
	return new_node(parent?parent->tree:NULL,parent,AML_RETURN,NULL,0);
}

aml_node*aml_integer(aml_node*parent,uint64_t value){
	aml_node*node=new_node(parent?parent->tree:NULL,parent,AML_INTEGER,NULL,0);
	if(node)node->value=value;
	return node;
}

aml_node*aml_string(aml_node*parent,const char*value){
	if(!value)EPRET(EINVAL);
	size_t length=strnlen(value,AML_MEMORY_LIMIT);
	if(length==AML_MEMORY_LIMIT)EPRET(E2BIG);
	for(size_t i=0;i<length;i++)if((uint8_t)value[i]>0x7f)EPRET(EINVAL);
	return new_node(parent?parent->tree:NULL,parent,AML_STRING,value,length+1);
}

aml_node*aml_buffer(aml_node*parent,const void*data,size_t size){
	return new_node(parent?parent->tree:NULL,parent,AML_BUFFER,data,size);
}

aml_node*aml_package(aml_node*parent){
	return new_node(parent?parent->tree:NULL,parent,AML_PACKAGE,NULL,0);
}

aml_node*aml_reference(aml_node*parent,const char*name){
	return named_node(parent,AML_REFERENCE,name);
}

aml_node*aml_raw(aml_node*parent,const void*data,size_t size){
	if(!data||!size)EPRET(EINVAL);
	return new_node(parent?parent->tree:NULL,parent,AML_RAW,data,size);
}
