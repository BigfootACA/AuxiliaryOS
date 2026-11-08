// SPDX-License-Identifier: LGPL-3.0-or-later
/*
 * Only the initial identity exists until mapped credentials are supported.
 */
#include<defines.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/user.h>

static struct user_namespace user_initial = {
	.ns = {.state = NS_LIVE, .refs = 1},
};

static namespace_type namespace_type_user = {
	.name = "user",
	.clone_flag = CLONE_NEWUSER,
	.index = NS_USER,
	.enabled = false,
	.initial = &user_initial.ns,
};
REGISTER_NAMESPACE(user);
