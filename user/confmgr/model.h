/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_CONFMGR_MODEL_H
#define AUXILIARYOS_USER_CONFMGR_MODEL_H

#include<conf.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define CONFMGR_SEARCH_MAX 128U
#define CONFMGR_FILE_PATH_MAX 4096U
#define CONFMGR_FILE_NAME_MAX 256U

typedef enum confmgr_kind{
	CONFMGR_DIRECTORY,
	CONFMGR_BOOL,
	CONFMGR_INTEGER,
	CONFMGR_NUMBER,
	CONFMGR_STRING,
	CONFMGR_LIST,
	CONFMGR_MAP,
	CONFMGR_NULL,
	CONFMGR_BLOB,
	CONFMGR_SECRET,
	CONFMGR_INVALID,
}confmgr_kind;

typedef struct confmgr_node confmgr_node;
typedef struct confmgr_model confmgr_model;

struct confmgr_node{
	char*name;
	char*path;
	confmgr_node**children;
	size_t count;
	size_t capacity;
	ipcbus_value*value;
	confmgr_kind kind;
	unsigned depth;
	bool expanded;
	bool secret;
	bool unavailable;
	bool search_match;
	bool search_subtree;
};

struct confmgr_model{
	confmgr_node*root;
	confmgr_node**rows;
	size_t row_count;
	size_t row_capacity;
	char**expanded;
	size_t expanded_count;
	size_t expanded_capacity;
	char search[CONFMGR_SEARCH_MAX];
	/* Zero when the secret listing succeeded; otherwise its errno. */
	int secret_error;
};

extern void confmgr_model_init(confmgr_model*model);
extern void confmgr_model_destroy(confmgr_model*model);
/* Reloads the tree and keeps the expansion and search state. */
extern int confmgr_model_load(confmgr_model*model,int bus);
extern int confmgr_model_search(confmgr_model*model,const char*text);
extern int confmgr_model_expand(confmgr_model*model,const char*path,bool expanded);
extern confmgr_node*confmgr_model_node(confmgr_model*model,const char*path);
extern confmgr_node*confmgr_model_parent(confmgr_model*model,const char*path);

/* A leaf value as editing text; directories give their number of children. */
extern int confmgr_node_text(const confmgr_node*node,char*buffer,size_t size);
/* The whole value for reading, a list as JSON; the caller frees it. */
extern char*confmgr_node_full_text(const confmgr_node*node);
extern const char*confmgr_kind_name(confmgr_kind kind);
extern bool confmgr_kind_editable(confmgr_kind kind);
extern bool confmgr_node_editable(const confmgr_node*node);
extern bool confmgr_name_valid(const char*name);
extern int confmgr_join_path(char*path,size_t size,const char*parent,const char*name);
extern int confmgr_parent_path(char*path,size_t size,const char*child);
extern int confmgr_value_from_text(confmgr_kind kind,const char*text,ipcbus_value**value);

extern int confmgr_model_set_value(confmgr_model*model,int bus,const char*path,
	confmgr_kind kind,const char*text);
extern int confmgr_model_add(confmgr_model*model,int bus,const char*parent,
	const char*name,confmgr_kind kind,const char*text);
extern int confmgr_model_delete(confmgr_model*model,int bus,const char*path);
extern int confmgr_model_export(confmgr_model*model,int bus,const char*path,
	const char*format,char**text);
/* Serialises a list value as the plain JSON accepted by its editor. */
extern int confmgr_value_json(const ipcbus_value*value,char**text);
extern int confmgr_model_import(confmgr_model*model,int bus,const char*path,
	const char*format,const char*text);
extern int confmgr_model_load_file(confmgr_model*model,int bus,int fd,const char*path);
extern int confmgr_model_load_path(confmgr_model*model,int bus,const char*file,
	const char*path);
/* What saving path writes: never a secret, nor more than a load would take. */
extern int confmgr_model_file_text(confmgr_model*model,int bus,const char*path,
	char**text,size_t*length);
extern int confmgr_model_save_at(confmgr_model*model,int bus,const char*path,
	int dirfd,const char*name);
extern bool confmgr_file_path_valid(const char*path);
/* errno is ENOTRECOVERABLE when rename committed but directory sync failed. */
extern int confmgr_model_save_file(confmgr_model*model,int bus,const char*path,
	const char*file);

#endif
