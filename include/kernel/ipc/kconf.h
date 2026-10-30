/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_IPC_KCONF_H
#define _KERNEL_IPC_KCONF_H
#include<stddef.h>

#define KCONF_PATH "/system/config"
/* confd names each namespace's Changed channel after the hex encoding of
 * the namespace; kernel clients only use the system namespace. */
#define KCONF_CHANNEL_PATH "/system/config/ns/73797374656d"
typedef struct kconf_watch kconf_watch_t;

/* Task context only; positive errno, timeout_ms >= 0, buffers 8 byte aligned.
 * Get takes {path: STRING} and returns the value itself. Any error lets the
 * caller use its default. ERANGE reports the required size in *len; ENOENT
 * clears the buffer and *len. The timeout includes waiting for the service.
 * An exhausted budget submits no Get.
 */
extern int kconf_get(const char*path,void*buf,size_t cap,size_t*len,int timeout_ms);
/* Subscribe before Get. Changed carries {path: STRING, deleted: BOOL}; an
 * exact or ancestor path invalidates the watch. Wait rereads Get within the
 * remaining timeout, with the same buffer semantics, or returns ENOENT for
 * deletion. EOVERFLOW/ECONNRESET/ERANGE require a Get to resync.
 * Each watch has one reader; stop the reader before unwatching. */
extern int kconf_watch(const char*path,int timeout_ms,kconf_watch_t**out);
extern int kconf_wait(kconf_watch_t*watch,void*buf,size_t cap,size_t*len,int timeout_ms);
extern void kconf_unwatch(kconf_watch_t*watch);
#endif
