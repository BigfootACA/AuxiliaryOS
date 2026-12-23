/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_REGEDIT_REGEDIT_H
#define AUXILIARYOS_USER_REGEDIT_REGEDIT_H

#include<hivex.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include"../file-stamp.h"

typedef struct regedit_hive{
	hive_h*hive;
	char*path;
	char*prefix;
	bool dry_run;
	bool recovery;
	bool logs;
	bool dirty;
	bool failed;
	/* The file as it was read: a commit does not replace any other. */
	char stamp[USER_FILE_STAMP_MAX];
}regedit_hive;

typedef struct regedit_data{
	void*data;
	size_t length;
	hive_type type;
}regedit_data;

extern const char*regedit_type_name(hive_type type);
extern int regedit_type_parse(const char*name,hive_type*type);

extern int regedit_open(regedit_hive*hive,const char*path,bool dry_run);
extern void regedit_close(regedit_hive*hive);
extern int regedit_commit(regedit_hive*hive);
extern int regedit_set_prefix(regedit_hive*hive,const char*prefix);
extern char*regedit_multi_text(const void*data,size_t length);

extern hive_node_h regedit_node(regedit_hive*hive,const char*path,bool create);
extern char*regedit_key_path(regedit_hive*hive,hive_node_h node);
extern int regedit_mkdir(regedit_hive*hive,const char*path);
extern int regedit_delete_key(regedit_hive*hive,const char*path);
extern int regedit_delete_value(regedit_hive*hive,const char*path,const char*name);
extern int regedit_set_value(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,const void*data,size_t length
);
extern int regedit_set_text(
	regedit_hive*hive,const char*path,const char*name,
	hive_type type,const char*text
);
extern int regedit_get_value(
	regedit_hive*hive,const char*path,const char*name,regedit_data*value
);
extern void regedit_data_free(regedit_data*value);

extern int regedit_list(regedit_hive*hive,const char*path,FILE*output);
extern int regedit_dump(regedit_hive*hive,const char*path,FILE*output);
extern int regedit_print_value(
	regedit_hive*hive,hive_node_h key,const char*name,FILE*output
);

extern int regedit_export(regedit_hive*hive,const char*path,const char*file);
extern int regedit_import(regedit_hive*hive,const char*file,const char*path);

#endif
