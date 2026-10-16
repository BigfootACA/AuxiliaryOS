/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_FIRMWARE_ACPI_AML_PRIVATE_H
#define KERNEL_FIRMWARE_ACPI_AML_PRIVATE_H

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/firmware/aml.h>

#define AML_MEMORY_LIMIT (4U*1024U*1024U)
#define AML_NODE_LIMIT 4096U
#define AML_DEPTH_LIMIT 64U
#define AML_NAME_LIMIT 1024U

typedef enum aml_kind{
	AML_ROOT,
	AML_SCOPE,
	AML_DEVICE,
	AML_NAME,
	AML_METHOD,
	AML_RETURN,
	AML_INTEGER,
	AML_STRING,
	AML_BUFFER,
	AML_PACKAGE,
	AML_REFERENCE,
	AML_RAW,
}aml_kind;

typedef enum aml_opcode{
	AML_OP_ZERO=0x00,
	AML_OP_ONE=0x01,
	AML_OP_NAME=0x08,
	AML_OP_BYTE=0x0a,
	AML_OP_WORD=0x0b,
	AML_OP_DWORD=0x0c,
	AML_OP_STRING=0x0d,
	AML_OP_QWORD=0x0e,
	AML_OP_SCOPE=0x10,
	AML_OP_BUFFER=0x11,
	AML_OP_PACKAGE=0x12,
	AML_OP_METHOD=0x14,
	AML_OP_DUAL_NAME=0x2e,
	AML_OP_MULTI_NAME=0x2f,
	AML_OP_ROOT=0x5c,
	AML_OP_PARENT=0x5e,
	AML_OP_EXTENDED=0x5b,
	AML_OP_DEVICE=0x82,
	AML_OP_RETURN=0xa4,
	AML_OP_ONES=0xff,
}aml_opcode;

struct aml_node{
	aml_tree*tree;
	aml_node*first;
	aml_node*last;
	aml_node*next;
	aml_node*parent;
	aml_node*allocated_next;
	aml_kind kind;
	unsigned depth;
	unsigned children;
	size_t allocation_size;
	size_t payload_size;
	size_t namespace_offset;
	uint64_t value;
	uint8_t payload[];
};

struct aml_tree{
	aml_node*root;
	aml_node*allocated;
	size_t used;
	size_t limit;
	unsigned count;
};

extern int aml_name_size(const char*name,size_t*size);
extern size_t aml_write_name(uint8_t*output,const char*name);
extern size_t aml_integer_size(uint64_t value);
extern size_t aml_write_integer(uint8_t*output,uint64_t value);
extern int aml_package_length(size_t body,size_t*size);
extern size_t aml_write_package_length(uint8_t*output,size_t body);
extern int aml_namespace_path(const aml_node*parent,const char*name,char*output,size_t capacity);
extern bool aml_namespace_conflict(const aml_tree*tree,const char*path);

#endif
