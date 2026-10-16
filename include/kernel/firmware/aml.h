/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_AML_H
#define KERNEL_FIRMWARE_AML_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

typedef struct aml_tree aml_tree;
typedef struct aml_node aml_node;

typedef struct aml_method_attributes{
	uint8_t arguments;
	bool serialized;
	uint8_t synchronization;
}aml_method_attributes;

/* Private construction trees have one writer. The owner excludes concurrent
 * mutation, serialization and destruction; published bytes have no tree aliases. */
extern aml_tree*aml_tree_create(size_t memory_limit);
extern void aml_tree_destroy(aml_tree*tree);
extern aml_node*aml_tree_root(aml_tree*tree);
extern aml_node*aml_scope(aml_node*parent,const char*name);
extern aml_node*aml_device(aml_node*parent,const char*name);
extern aml_node*aml_name(aml_node*parent,const char*name);
extern aml_node*aml_method(aml_node*parent,const char*name,aml_method_attributes attributes);
extern aml_node*aml_return(aml_node*parent);
extern aml_node*aml_integer(aml_node*parent,uint64_t value);
extern aml_node*aml_string(aml_node*parent,const char*value);
extern aml_node*aml_buffer(aml_node*parent,const void*data,size_t size);
extern aml_node*aml_package(aml_node*parent);
extern aml_node*aml_reference(aml_node*parent,const char*name);
/* Already encoded terms (a TermList) inside a scope or device. The bytes are
 * copied; names they declare are not checked against the tree. */
extern aml_node*aml_raw(aml_node*parent,const void*data,size_t size);
/* NULL/short output reports the exact size with ENOSPC. Invalid trees and
 * failed size/alias checks never write any destination byte. */
extern int aml_tree_emit(const aml_tree*tree,void*output,size_t*size);

#endif
