/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_NS_USER_H
#define KERNEL_NS_USER_H
#include<kernel/ns/namespace.h>
struct user_namespace {
	ns_common ns;
	/* N1 keeps the creator identity for capability ancestry checks. */
	uint32_t level;
	uint32_t owner_uid;
	uint32_t owner_gid;
};

/* Referenced current user namespace; drop with ns_put(). */
extern struct user_namespace*current_user_ns(void);
#endif
