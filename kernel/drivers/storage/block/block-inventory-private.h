/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_BLOCK_INVENTORY_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_BLOCK_INVENTORY_PRIVATE_H

typedef void(*block_alias_fn)(void*priv,const char*alias);

extern void block_objects_flush(void);
extern void block_objects_schedule(void);
#ifdef CONFIG_FULL_SELFTEST
extern void block_objects_test_pause(bool pause);
extern void block_objects_test_snapshot_hook(void(*hook)(void));
#endif
extern void block_links_foreach_alias(uint64_t id,block_alias_fn fn,void*priv);
/* The shared block leaf serializers, for a subsystem object that inherits
 * them. ENODEV when no such disk is published. */
struct ipcbus_writer;
extern int block_object_info(struct ipcbus_writer*w,const char*name);
extern int block_object_state(struct ipcbus_writer*w,const char*name);

#endif
