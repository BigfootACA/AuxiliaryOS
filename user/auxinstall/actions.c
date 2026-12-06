/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/host-api.h>

#include <errno.h>
#include <stddef.h>

#define AUXINSTALL_ACTION_MAX 16U

struct auxinstall_action_entry {
	unsigned action;
	aux_install_host_action_handler handler;
};

static struct auxinstall_action_entry action_entries[AUXINSTALL_ACTION_MAX];
static size_t action_count;

int aux_install_host_action_register(
	const struct aux_install_host_action_registration *registration)
{
	if (!registration || !registration->handler ||
		registration->action < AUX_INSTALL_HOST_ACTION_EXTENSION_MIN)
		return EINVAL;
	for (size_t index = 0; index < action_count; index++)
		if (action_entries[index].action == registration->action)
			return EEXIST;
	if (action_count == AUXINSTALL_ACTION_MAX)
		return ENOSPC;
	action_entries[action_count].action = registration->action;
	action_entries[action_count].handler = registration->handler;
	action_count++;
	return 0;
}

int aux_install_host_action_registered(unsigned action)
{
	for (size_t index = 0; index < action_count; index++)
		if (action_entries[index].action == action)
			return 1;
	return 0;
}

int aux_install_host_action_dispatch(
	const struct aux_install_host_action_context *context, unsigned action)
{
	if (!context)
		return AUX_INSTALL_HOST_E_ARGUMENT;
	for (size_t index = 0; index < action_count; index++)
		if (action_entries[index].action == action)
			return action_entries[index].handler(context);
	return AUX_INSTALL_HOST_E_UNSUPPORTED;
}
