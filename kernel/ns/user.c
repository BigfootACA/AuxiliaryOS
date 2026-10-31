// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * User namespace identity.  The current kernel has no user-id mapping;
 * entering a non-initial user namespace is nevertheless enough to clear
 * system roles, so the namespace object follows the common namespace ABI.
 */
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/user.h>

static struct user_namespace user_initial = {
	.ns = {.state = NS_LIVE, .refs = 1},
};

static int user_create(ns_common *parent, ns_common **out)
{
	(void)parent;
	struct user_namespace *ns = calloc(1, sizeof(*ns));

	if (!ns)
		return -ENOMEM;
	*out = &ns->ns;
	return 0;
}

static void user_release(ns_common *common)
{
	free(container_of(common, struct user_namespace, ns));
}

static const ns_ops user_ops = {
	.create = user_create,
	.release = user_release,
};

static namespace_type namespace_type_user = {
	.name = "user",
	.clone_flag = CLONE_NEWUSER,
	.index = NS_USER,
	.enabled = true,
	.initial = &user_initial.ns,
	.ops = &user_ops,
};
REGISTER_NAMESPACE(user);
