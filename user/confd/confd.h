/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef CONFD_H
#define CONFD_H
#include<conf.h>
#include<errno.h>
#include<signal.h>

#define CONFD_MAX_STORE (256U*1024U)
#define CONFD_MAX_VALUE 4096U
#define CONFD_MAX_TEXT (4U*CONFD_MAX_STORE)
#define CONFD_MAX_DEPTH 16
#define CONFD_DEFAULTS "/kifs/etc/confd"

typedef struct confd_node{
	struct confd_node*parent;
	struct confd_node**children;
	size_t count;
	char*name;
	ipcbus_value*value;
	uid_t uid;
	gid_t gid;
	mode_t mode;
	int schema;
	bool directory,save,include,deleted,runtime,attributes;
}confd_node;

typedef struct confd_store{
	confd_node*root;
	uid_t uid;
	gid_t gid;
	struct confd_secrets*secrets;
}confd_store;

static inline int confd_result(int r){
	if(r)errno=r;
	return r?-1:0;
}

extern bool confd_path_valid(const char*path);
extern bool confd_contains(const char*prefix,const char*path);
extern void confd_clear(confd_store*store);
extern void confd_node_free(confd_node*node);
extern confd_node*confd_node_new(const char*name,bool directory);
extern int confd_insert(confd_node*parent,confd_node*node);
extern confd_node*confd_child(confd_node*parent,const char*name);
extern confd_node*confd_lookup(confd_store*store,const char*path,int access);
extern bool confd_access(const confd_store*store,const confd_node*node,int access);
extern int confd_clone(const confd_store*store,confd_store*next);
extern int confd_commit(confd_store*store,confd_store*next);
extern int confd_set(confd_store*store,const char*path,ipcbus_view value,bool tree);
extern int confd_default(confd_store*store,const char*path,ipcbus_view value,bool tree);
extern int confd_delete(confd_store*store,const char*path);
extern int confd_rename(confd_store*store,const char*path,const char*to);
extern int confd_meta(confd_store*store,const char*path,const char*field,ipcbus_view value);
extern ipcbus_value*confd_get(confd_store*store,const char*path,bool list);
extern bool confd_mime_type_valid(const char*type);
extern bool confd_app_id_valid(const char*id);
extern int confd_mime_default_path(uid_t uid,const char*type,char*path,size_t capacity);
extern ipcbus_value*confd_mime_default_get(confd_store*store,const char*type);
extern int confd_mime_default_set(confd_store*store,const char*type,const char*app_id);
extern int confd_mime_default_delete(confd_store*store,const char*type);
extern int confd_merge(confd_store*store,confd_node*root,bool defaults);
extern int confd_load(confd_store*store,const char*path,const char*format,bool defaults,bool include);
extern int confd_save(confd_store*store,const char*path,const char*format);
extern ipcbus_value*confd_parse(const char*text,size_t size,const char*format);
extern char*confd_format(const ipcbus_value*value,const char*format);
extern int confd_run(confd_store*store,volatile sig_atomic_t*stop);
#endif
