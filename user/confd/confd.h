/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef CONFD_H
#define CONFD_H
#include<conf.h>
#include"savedstate.h"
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
	gid_t read_gid;
	mode_t mode;
	int schema;
	bool directory,save,include,deleted,runtime,attributes;
	bool gui_readable;
}confd_node;

typedef struct confd_store{
	confd_node*root;
	uid_t uid;
	gid_t gid;
	uint32_t ngroups;
	gid_t groups[IPCBUS_MAX_GROUPS];
	size_t quota;
	struct confd_secrets*secrets;
	bool inherit_owner;
	/* The caller is no full administrator: a commit refuses to change what only one may switch. */
	bool limited;
}confd_store;

typedef struct confd_namespace confd_namespace;

struct confd_namespace{
	char*name;
	confd_store*store;
	uid_t owner;
	gid_t gid;
	mode_t mode;
	size_t quota;
	bool builtin,read_only,persistent,dirty;
	char*path;
	confd_namespace*parents[CONF_NAMESPACE_PARENTS_MAX];
	size_t parent_count;
	int channel;
	confd_namespace*next;
};

typedef struct confd_client{
	pid_t pid;
	uid_t uid;
	/* The namespace's owner, as which the client acts there. */
	uid_t owner;
	uint64_t bus;
	uint64_t starttime;
	char*namespace_name;
	struct confd_client*next;
}confd_client;

typedef struct confd_namespace_registry{
	confd_namespace*namespaces;
	confd_namespace*system;
	char*directory;
	bool metadata_dirty;
	size_t count;
	uint64_t generation;
	confd_client*clients;
}confd_namespace_registry;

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
extern confd_node*confd_lookup_all(confd_store*store,const char*path,int access);
extern bool confd_access(const confd_store*store,const confd_node*node,int access);
extern int confd_clone(const confd_store*store,confd_store*next);
extern int confd_commit(confd_store*store,confd_store*next);
extern int confd_store_usage(const confd_store*store,size_t*usage);
extern int confd_set(confd_store*store,const char*path,ipcbus_view value,bool tree);
extern int confd_set_save(confd_store*store,const char*path,ipcbus_view value,bool tree,bool save);
extern int confd_transaction(confd_store*store,const char*path,bool exists,ipcbus_view expected,ipcbus_view operations);
extern int confd_default(confd_store*store,const char*path,ipcbus_view value,bool tree);
extern int confd_delete(confd_store*store,const char*path);
extern int confd_hide(confd_store*store,const char*path);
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
extern int confd_settings_permissions(confd_store*store,gid_t gid);
extern int confd_config_read_permissions(confd_store*store,gid_t gid);
extern int confd_app_permissions(confd_store*store);
extern int confd_load(confd_store*store,const char*path,const char*format,bool defaults,bool include);
extern int confd_save(confd_store*store,const char*path,const char*format);
extern ipcbus_value*confd_parse(const char*text,size_t size,const char*format);
extern char*confd_format(const ipcbus_value*value,const char*format);
extern bool confd_namespace_name_valid(const char*name);
extern void confd_namespace_registry_init(confd_namespace_registry*registry,confd_store*system);
extern void confd_namespace_registry_fini(confd_namespace_registry*registry);
extern int confd_namespace_load(confd_namespace_registry*registry,const char*directory);
extern int confd_namespace_flush(confd_namespace_registry*registry);
extern confd_namespace*confd_namespace_find(confd_namespace_registry*registry,const char*name);
extern bool confd_namespace_accessible(const confd_namespace*ns,uid_t uid,gid_t gid,int access);
extern bool confd_namespace_accessible_groups(const confd_namespace*ns,uid_t uid,gid_t gid,
	const gid_t*groups,size_t group_count,int access);
extern confd_namespace*confd_namespace_select(confd_namespace_registry*registry,const char*name,uid_t uid,gid_t gid,pid_t pid);
extern confd_namespace*confd_namespace_select_groups(confd_namespace_registry*registry,const char*name,
	uid_t uid,gid_t gid,const gid_t*groups,size_t group_count,pid_t pid);
extern confd_namespace*confd_namespace_authorize(confd_namespace_registry*registry,const char*name,uid_t uid,gid_t gid,pid_t pid,int access);
extern confd_namespace*confd_namespace_authorize_groups(confd_namespace_registry*registry,const char*name,
	uid_t uid,gid_t gid,const gid_t*groups,size_t group_count,pid_t pid,int access);
extern confd_namespace*confd_namespace_create(confd_namespace_registry*registry,const char*name,uid_t owner,gid_t gid,mode_t mode,size_t quota,const char*const*parents,size_t parent_count,bool read_only,bool builtin);
extern int confd_namespace_delete(confd_namespace_registry*registry,const char*name,uid_t uid);
extern int confd_namespace_rename(confd_namespace_registry*registry,const char*name,const char*to);
extern int confd_namespace_set_owner(confd_namespace_registry*registry,const char*name,uid_t owner,gid_t gid);
extern int confd_namespace_set_readonly(confd_namespace_registry*registry,const char*name,uid_t uid,bool read_only);
extern void confd_namespace_mark_dirty(confd_namespace*ns);
extern confd_client*confd_namespace_client(confd_namespace_registry*registry,pid_t pid,uid_t uid);
extern int confd_namespace_bind_bus(confd_namespace_registry*registry,pid_t pid,uid_t uid,uint64_t bus);
/* The application namespace that process may use, or NULL. */
extern confd_namespace*confd_namespace_of_client(confd_namespace_registry*registry,pid_t pid,uid_t uid);
extern int confd_namespace_register_client(confd_namespace_registry*registry,pid_t pid,uid_t uid,uid_t owner,const char*name);
extern void confd_namespace_unregister_client(confd_namespace_registry*registry,pid_t pid,uid_t uid);
extern ipcbus_value*confd_namespace_get(confd_namespace*ns,const char*path,bool list);
extern ipcbus_value*confd_namespace_info(const confd_namespace*ns,uid_t uid,gid_t gid);
extern ipcbus_value*confd_namespace_list(confd_namespace_registry*registry,uid_t uid,gid_t gid,pid_t pid);
extern ipcbus_value*confd_namespace_list_groups(confd_namespace_registry*registry,uid_t uid,gid_t gid,
	const gid_t*groups,size_t group_count,pid_t pid);
extern int confd_namespace_channel_path(const char*name,char*path,size_t size);
extern int confd_namespace_open_channel(confd_namespace_registry*registry,confd_namespace*ns,int bus);
extern int confd_namespace_admit_channel(confd_namespace*ns,uid_t uid);
extern void confd_namespace_close_channel(confd_namespace*ns);
extern int confd_run(confd_store*store,volatile sig_atomic_t*stop);
#endif
