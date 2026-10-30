/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _CONF_H
#define _CONF_H
#include<ipcbus.h>

#define CONF_BUS_PATH "/system/config"
#define CONF_PATH_MAX 256
#define CONF_NAMESPACE_SYSTEM "system"
#define CONF_NAMESPACE_PATH_PREFIX "/system/config/ns/"
#define CONF_NAMESPACE_NAME_MAX 64U
#define CONF_NAMESPACE_PARENTS_MAX 4U
#define CONF_NAMESPACE_DEFAULT_QUOTA (64U*1024U)
#define CONF_NAMESPACE_MIN_QUOTA 4096U
#define CONF_NAMESPACE_MAX_QUOTA (256U*1024U)
#define CONF_SECRET_BUS_PATH "/system/secrets"
#define CONF_SECRET_MAX 4096U
#define CONF_SECRET_READERS 16U
#define CONF_SECRET_OPAQUE 1
#define CONF_SECRET_HASH 2
#define CONF_SECRET_PASSWORD 3
#define CONF_FLAT_TEXT_MAX 16384U
#define CONF_FLAT_KEY_MAX 64U
#define CONF_FLAT_VALUE_MAX 512U

typedef struct conf_flat_field{
	char key[CONF_FLAT_KEY_MAX];
	char value[CONF_FLAT_VALUE_MAX];
}conf_flat_field;

/* Bounded key = value lines, for local read-only metadata files. */
extern int conf_parse_flat(
	const char*text,size_t length,conf_flat_field*fields,size_t capacity,
	size_t*count
);

typedef struct conf_secret_buffer{
	void*data;
	size_t size;
}conf_secret_buffer;

/* Secret helpers disable process dumps. Wipe caller-owned input after use. */
extern int conf_secret_open(int bus,const char*file,const char*key,bool create);
extern int conf_secret_lock(int bus);
extern int conf_secret_status(int bus,int*error);
extern int conf_secret_migration_pending(int bus,bool*pending);
extern int conf_secret_set(int bus,const char*path,int kind,const void*data,size_t size);
extern int conf_secret_get(int bus,const char*path,conf_secret_buffer*out);
extern int conf_secret_list(int bus,const char*path,ipcbus_value**value);
/* Releases and explicitly wipes a returned secret. */
extern void conf_secret_free(conf_secret_buffer*buffer);
extern int conf_secret_delete(int bus,const char*path);
extern int conf_secret_access(int bus,const char*path,uid_t uid,gid_t gid,mode_t mode,
	const uid_t*readers,size_t count);
extern int conf_secret_verify(int bus,const char*path,const char*password,bool*match);
extern int conf_secret_import_pin(int bus,const char*hash);

/* Access and SetGroup use the caller's uid and primary gid from ipcbus.
 * Supplementary groups are not carried by the bus credentials. */
extern int conf_get(int bus,const char*path,ipcbus_value**value);
extern int conf_set(int bus,const char*path,const ipcbus_value*value);
/* Maps become directories only in an explicit tree update. */
extern int conf_set_tree(int bus,const char*path,const ipcbus_value*value);
extern int conf_request(int bus,const char*method,const ipcbus_value*args,ipcbus_value**out);
/* Legacy calls select the system namespace. A NULL or empty ns asks for the
 * namespace derived from the caller's credentials; a non-empty one selects
 * that namespace explicitly and overrides any ns entry in args. */
extern int conf_request_ns(int bus,const char*method,const ipcbus_value*args,const char*ns,ipcbus_value**out);
extern int conf_delete(int bus,const char*path);
extern int conf_list(int bus,const char*path,ipcbus_value**value);
extern int conf_save(int bus,const char*path,const char*format);
extern int conf_load(int bus,const char*path,const char*format,bool defaults);
extern int conf_export(int bus,const char*path,const char*format,ipcbus_value**text);
extern int conf_import(int bus,const char*path,const char*format,const char*text);
extern int conf_watch(int bus,ipcbus_event_cb callback,void*userdata);
extern int conf_get_ns(int bus,const char*ns,const char*path,ipcbus_value**value);
extern int conf_set_ns(int bus,const char*ns,const char*path,const ipcbus_value*value);
extern int conf_set_tree_ns(int bus,const char*ns,const char*path,const ipcbus_value*value);
extern int conf_delete_ns(int bus,const char*ns,const char*path);
extern int conf_list_ns(int bus,const char*ns,const char*path,ipcbus_value**value);
extern int conf_save_ns(int bus,const char*ns,const char*path,const char*format);
extern int conf_load_ns(int bus,const char*ns,const char*path,const char*format,bool defaults);
extern int conf_export_ns(int bus,const char*ns,const char*path,const char*format,ipcbus_value**text);
extern int conf_import_ns(int bus,const char*ns,const char*path,const char*format,const char*text);
extern int conf_watch_ns(int bus,const char*ns,ipcbus_event_cb callback,void*userdata);
extern int conf_namespace_list(int bus,ipcbus_value**namespaces);
extern int conf_namespace_info(int bus,const char*name,ipcbus_value**info);
extern int conf_namespace_current(int bus,ipcbus_value**info);
extern int conf_namespace_flush(int bus);
extern int conf_namespace_register_client(int bus,pid_t pid,uid_t uid,const char*name);
extern int conf_namespace_unregister_client(int bus,pid_t pid,uid_t uid);
extern int conf_namespace_create(int bus,const char*name,uid_t owner,gid_t gid,mode_t mode,size_t quota,const char*const*parents,size_t parent_count,bool readonly);
extern int conf_namespace_delete(int bus,const char*name);
extern int conf_namespace_set_readonly(int bus,const char*name,bool readonly);
/* UP, LOST and HANGUP require a fresh read too. */
extern bool conf_changed(const ipcbus_message*message,const char*prefix);
extern bool conf_changed_ns(const ipcbus_message*message,const char*ns,const char*prefix);
#endif
