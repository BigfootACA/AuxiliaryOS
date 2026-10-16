/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"aml-private.h"

static int measure(const aml_node*node,size_t*size){
	size_t body=0,names=0,prefix=0,length;
	int error;
	if(node->kind==AML_NAME||node->kind==AML_RETURN){
		if(node->children!=1)return EINVAL;
	}
	if(node->kind==AML_SCOPE||node->kind==AML_DEVICE||node->kind==AML_NAME||node->kind==AML_METHOD||node->kind==AML_REFERENCE){
		if((error=aml_name_size((const char*)node->payload,&names)))return error;
	}
	for(const aml_node*child=node->first;child;child=child->next){
		if((error=measure(child,&length)))return error;
		if(length>AML_MEMORY_LIMIT-body)return E2BIG;
		body+=length;
	}
	switch(node->kind){
		case AML_ROOT:*size=body;return 0;
		case AML_INTEGER:*size=aml_integer_size(node->value);return 0;
		case AML_REFERENCE:*size=names;return 0;
		case AML_RAW:*size=node->payload_size;return 0;
		case AML_STRING:*size=1+node->payload_size;return 0;
		case AML_NAME:*size=1+names+body;return 0;
		case AML_RETURN:*size=1+body;return 0;
		case AML_SCOPE:body+=names;prefix=1;break;
		case AML_DEVICE:body+=names;prefix=2;break;
		case AML_METHOD:body+=names+1;prefix=1;break;
		case AML_PACKAGE:body++;prefix=1;break;
		case AML_BUFFER:body=node->payload_size+aml_integer_size(node->payload_size);prefix=1;break;
		default:return EINVAL;
	}
	if((error=aml_package_length(body,&length)))return error;
	*size=prefix+length+body;
	return *size<=AML_MEMORY_LIMIT?0:E2BIG;
}

static size_t emit_node(const aml_node*node,uint8_t*output){
	uint8_t*start=output;
	size_t total=0,names=0,prefix;
	(void)measure(node,&total);
	if(node->kind==AML_SCOPE||node->kind==AML_DEVICE||node->kind==AML_NAME||node->kind==AML_METHOD||node->kind==AML_REFERENCE)
		(void)aml_name_size((const char*)node->payload,&names);
	switch(node->kind){
		case AML_INTEGER:return aml_write_integer(output,node->value);
		case AML_REFERENCE:return aml_write_name(output,(const char*)node->payload);
		case AML_RAW:
			memcpy(output,node->payload,node->payload_size);
			return node->payload_size;
		case AML_STRING:
			*output++=AML_OP_STRING;
			memcpy(output,node->payload,node->payload_size);
			return 1+node->payload_size;
		case AML_NAME:
			*output++=AML_OP_NAME;
			output+=aml_write_name(output,(const char*)node->payload);
			break;
		case AML_RETURN:*output++=AML_OP_RETURN;break;
		case AML_SCOPE:
		case AML_DEVICE:
		case AML_METHOD:
		case AML_BUFFER:
		case AML_PACKAGE:{
			prefix=node->kind==AML_DEVICE?2:1;
			if(node->kind==AML_DEVICE)*output++=AML_OP_EXTENDED;
			aml_opcode opcode=AML_OP_SCOPE;
			if(node->kind==AML_DEVICE)opcode=AML_OP_DEVICE;
			else if(node->kind==AML_METHOD)opcode=AML_OP_METHOD;
			else if(node->kind==AML_BUFFER)opcode=AML_OP_BUFFER;
			else if(node->kind==AML_PACKAGE)opcode=AML_OP_PACKAGE;
			*output++=opcode;
			size_t body=total-prefix;
			/* Remove the already-measured length field from package length. */
			for(size_t bytes=1;bytes<=4;bytes++){
				size_t measured=0;
				if(body>=bytes&&!aml_package_length(body-bytes,&measured)&&measured==bytes){
					body-=bytes;
					break;
				}
			}
			output+=aml_write_package_length(output,body);
			if(names)output+=aml_write_name(output,(const char*)node->payload);
			if(node->kind==AML_METHOD)*output++=node->value;
			if(node->kind==AML_PACKAGE)*output++=node->children;
			if(node->kind==AML_BUFFER){
				output+=aml_write_integer(output,node->payload_size);
				memcpy(output,node->payload,node->payload_size);
				return output-start+node->payload_size;
			}
			break;
		}
		case AML_ROOT:break;
		default:return 0;
	}
	for(const aml_node*child=node->first;child;child=child->next)output+=emit_node(child,output);
	return output-start;
}

static bool overlap(uintptr_t left,size_t size,uintptr_t right,size_t other){
	return size&&other&&left<right+other&&right<left+size;
}

int aml_tree_emit(const aml_tree*tree,void*output,size_t*size){
	if(!tree||!size)return EINVAL;
	size_t required;
	int error=measure(tree->root,&required);
	if(error)return error;
	size_t capacity=*size;
	uintptr_t address=(uintptr_t)output;
	if(output&&address>UINTPTR_MAX-required)return EOVERFLOW;
	if(output&&overlap(address,required,(uintptr_t)size,sizeof(*size)))return EINVAL;
	*size=required;
	if(!output||capacity<required)return ENOSPC;
	if(overlap(address,required,(uintptr_t)tree,sizeof(*tree)))return EINVAL;
	for(const aml_node*node=tree->allocated;node;node=node->allocated_next)
		if(overlap(address,required,(uintptr_t)node,node->allocation_size))return EINVAL;
	if(required)emit_node(tree->root,output);
	return 0;
}
