/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SECURITY_ATTRS_H
#define _KERNEL_SECURITY_ATTRS_H
#include <kernel/security/security.h>
#include <linux/lsm.h>

extern unsigned security_attr_id(const char *name);
extern const char *security_attr_name(unsigned attr);
extern const struct security_module *security_module_named(const char *name);
/* size is the input capacity and output required length, including on E2BIG.
 * On success value owns an allocated context; on error it remains NULL.
 */
extern int security_attr_get(struct task *task,uint64_t id,unsigned attr,
	void **value,size_t *size,uint64_t *flags);
extern int security_attr_set(struct task *task,uint64_t id,unsigned attr,
	const void *value,size_t size,uint64_t flags);
extern int security_peer_get(struct socket *socket,void **value,size_t *size);

#endif
