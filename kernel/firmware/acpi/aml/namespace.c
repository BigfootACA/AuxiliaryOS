/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"aml-private.h"

static const char*parent_path(const aml_node*parent){
	while(parent){
		if(parent->kind==AML_SCOPE||parent->kind==AML_DEVICE||parent->kind==AML_METHOD)
			return (const char*)parent->payload+parent->namespace_offset;
		parent=parent->parent;
	}
	return "\\";
}

int aml_namespace_path(const aml_node*parent,const char*name,char*output,size_t capacity){
	if(!parent||!name||!output||capacity<2)return EINVAL;
	const char*base=parent_path(parent);
	size_t length=strlen(base);
	if(*name=='\\'){
		name++;
		base="\\";
		length=1;
	}else while(*name=='^'){
		if(length==1)return EINVAL;
		length=length>5?length-5:1;
		name++;
	}
	size_t tail=strlen(name),separator=length>1&&tail?1:0;
	if(length+separator+tail>=capacity)return E2BIG;
	memcpy(output,base,length);
	if(separator)output[length++]='.';
	memcpy(output+length,name,tail+1);
	return 0;
}

bool aml_namespace_conflict(const aml_tree*tree,const char*path){
	for(const aml_node*node=tree->allocated;node;node=node->allocated_next){
		if(node->kind!=AML_DEVICE&&node->kind!=AML_NAME&&node->kind!=AML_METHOD)continue;
		if(!strcmp((const char*)node->payload+node->namespace_offset,path))return true;
	}
	return false;
}
