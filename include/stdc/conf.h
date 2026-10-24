/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _CONF_H
#define _CONF_H
#include<ipcbus.h>

#define CONF_BUS_PATH "/system/config"
#define CONF_PATH_MAX 256

/* Access and SetGroup use the caller's uid and primary gid from ipcbus.
 * Supplementary groups are not carried by the bus credentials. */
extern int conf_get(int bus,const char*path,ipcbus_value**value);
extern int conf_set(int bus,const char*path,const ipcbus_value*value);
/* Maps become directories only in an explicit tree update. */
extern int conf_set_tree(int bus,const char*path,const ipcbus_value*value);
extern int conf_request(int bus,const char*method,const ipcbus_value*args,ipcbus_value**out);
extern int conf_delete(int bus,const char*path);
extern int conf_list(int bus,const char*path,ipcbus_value**value);
extern int conf_save(int bus,const char*path,const char*format);
extern int conf_load(int bus,const char*path,const char*format,bool defaults);
extern int conf_export(int bus,const char*path,const char*format,ipcbus_value**text);
extern int conf_import(int bus,const char*path,const char*format,const char*text);
extern int conf_watch(int bus,ipcbus_event_cb callback,void*userdata);
/* UP, LOST and HANGUP require a fresh read too. */
extern bool conf_changed(const ipcbus_message*message,const char*prefix);
#endif
