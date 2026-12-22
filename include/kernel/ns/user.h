/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_NS_USER_H
#define KERNEL_NS_USER_H
#include<kernel/ns/namespace.h>
struct task;
struct user_namespace {
	ns_common ns;
	/* These ids are kernel-stamped global ids captured exactly once. */
	uint32_t level;
	uint32_t owner_uid;
	uint32_t owner_gid;
	bool creator_stamped;
};

/* Referenced current user namespace; drop with ns_put(). */
extern struct user_namespace*current_user_ns(void);
/* Capture the current task's global creator identity exactly once. */
extern int userns_stamp_creator(struct user_namespace*child,struct task*creator);
#ifdef CONFIG_FULL_SELFTEST
/* Temporarily expose the disabled namespace type to kernel selftests. */
extern bool userns_test_set_enabled(bool enabled);
#endif
#endif
