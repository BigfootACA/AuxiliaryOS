/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_LIBS_LIBCDEDIT_INTERNAL_H
#define AUXILIARYOS_LIBS_LIBCDEDIT_INTERNAL_H

#include"bcdedit.h"
#include"../file-stamp.h"
#include<hivex.h>

#define BCD_OBJECT_INHERIT 0x20000000U

typedef struct bcd_object_type_entry{
	uint32_t type;
	const char*name;
}bcd_object_type_entry;

typedef struct bcd_element_type_entry{
	uint32_t type;
	const char*name;
}bcd_element_type_entry;

typedef struct bcd_guid_entry{
	const char*name;
	bcd_guid guid;
}bcd_guid_entry;

struct bcd_store{
	char*path;
	hive_h*hive;
	hive_node_h root;
	hive_node_h objects;
	bcd_object*object_list;
	unsigned test_fail_after;
	unsigned test_write_count;
	bool write;
	bool dirty;
	bool failed;
	/* The file as it was read: a commit does not replace any other. */
	char stamp[USER_FILE_STAMP_MAX];
};

struct bcd_object{
	bcd_store*store;
	bcd_guid guid;
	char key[40];
	hive_node_h node;
	hive_node_h description;
	hive_node_h elements;
	uint32_t type;
	bool elements_loaded;
	bcd_element*element_list;
	bcd_object*next;
};

struct bcd_element{
	bcd_object*object;
	uint32_t type;
	uint32_t subtype;
	bcd_class class;
	bcd_format format;
	char key[16];
	hive_node_h node;
	hive_value_h value;
	hive_type value_type;
	size_t value_length;
	bcd_element*next;
};

extern const bcd_guid_entry bcd_guids[];
extern const bcd_object_type_entry bcd_object_types[];

typedef struct bcd_element_class_desc{
	const bcd_element_type_entry*entries;
	uint32_t objects[4];
}bcd_element_class_desc;
extern int bcd_element_class_register(const bcd_element_class_desc*element_class);

extern const bcd_guid_entry*bcd_guid_find_name(const char*name);
extern const bcd_guid_entry*bcd_guid_find_value(const bcd_guid*guid);
extern const bcd_object_type_entry*bcd_object_type_find(uint32_t type);
extern const bcd_object_type_entry*bcd_object_type_find_name(const char*name);
extern const bcd_element_type_entry*bcd_element_type_find(uint32_t type);
extern const bcd_element_type_entry*bcd_element_type_find_name(const char*name);
extern const bcd_element_type_entry*bcd_element_type_for_object(uint32_t object,const char*name);
extern const bcd_element_type_entry*bcd_element_type_for_value(uint32_t object,uint32_t type);

extern int bcd_utf8_to_utf16(const char*text,uint16_t**data,size_t*length);
extern int bcd_utf16_to_utf8(const void*data,size_t length,char**text);
extern int bcd_set_value(
	bcd_store*store,hive_node_h node,const char*name,hive_type type,
	const void*data,size_t length
);
extern int bcd_replace_file(bcd_store*store);
extern bcd_object*bcd_object_from_node(bcd_store*store,hive_node_h node);
extern int bcd_object_load_elements(bcd_object*object);
extern bcd_element*bcd_element_from_node(bcd_object*object,hive_node_h node);
extern bcd_object**bcd_object_array_from_strings(
	bcd_store*store,char*const*strings,size_t count
);
extern int bcd_set_object_strings(
	bcd_object*bootmgr,const char*name,bcd_object*const*objects,size_t count
);
extern void bcd_store_test_fail_writes_after(bcd_store*store,unsigned count);

#endif
