/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_STORAGE_BLOCK_INVENTORY_PRIVATE_H
#define KERNEL_DRIVERS_STORAGE_BLOCK_INVENTORY_PRIVATE_H

typedef void(*block_alias_fn)(void*priv,const char*alias);

extern void block_objects_flush(void);
extern void block_objects_schedule(void);
extern void block_links_foreach_alias(uint64_t id,block_alias_fn fn,void*priv);

#endif
