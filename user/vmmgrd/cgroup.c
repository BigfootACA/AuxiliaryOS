// SPDX-License-Identifier: LGPL-3.0-or-later
#include "runtime.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include "bus.h"

int vmmgr_containment_check(void)
{
	/* Controller enforcement is separate from finite VM admission. */
	return 0;
}

int vmmgr_group_create(int bus, const char *parent, const char *name,
		       char *path, size_t capacity)
{
	ipcbus_value *args = vmmgr_args();
	ipcbus_result reply = { 0 };

	vmmgr_string(args, "parent", parent);
	vmmgr_string(args, "name", name);
	int error = vmmgr_rpc(bus, "/kernel/cgroup", "Create", args, &reply);

	if (error)
		return error;
	const char *group =
		ipcbus_view_string(ipcbus_view_get(reply.value, "group"), NULL);

	if (!group || strlen(group) >= capacity)
		error = EPROTO;
	else
		strcpy(path, group);
	ipcbus_result_release(bus, &reply);
	return error;
}

int vmmgr_group_action(int bus, const char *group, const char *method)
{
	ipcbus_value *args = vmmgr_args();

	vmmgr_string(args, "group", group);
	if (!strcmp(method, "Signal"))
		vmmgr_int(args, "signal", 9);
	return vmmgr_rpc(bus, "/kernel/cgroup", method, args, NULL);
}

static void group_event(int bus, int sub, const ipcbus_message *msg, void *data)
{
	(void)bus;
	(void)sub;
	(void)msg;
	(void)data;
}

int vmmgr_group_drain(const char *group, unsigned int timeout)
{
	int bus = ipcbus_create();
	int error = bus < 0 ? errno : 0;
	uint64_t deadline = vmmgr_now_ns() + (uint64_t)timeout * 1000000;

	if (error)
		return error;
	if (ipcbus_set_mode(bus, 0) < 0 ||
	    ipcbus_subscribe(bus, "/kernel/cgroup", "Events", group_event,
			     NULL) < 0)
		error = errno;
	if (!error)
		error = vmmgr_group_action(bus, group, "Signal");
	while (!error) {
		ipcbus_value *args = vmmgr_args();
		ipcbus_result reply = { 0 };
		bool populated = true;

		vmmgr_string(args, "group", group);
		error = vmmgr_rpc(bus, "/kernel/cgroup", "State", args, &reply);
		if (!error &&
		    !ipcbus_view_bool(ipcbus_view_get(reply.value, "populated"),
				      &populated))
			error = EPROTO;
		ipcbus_result_release(bus, &reply);
		if (error || !populated)
			break;
		uint64_t now = vmmgr_now_ns();

		if (now >= deadline) {
			error = ETIMEDOUT;
			break;
		}
		if (ipcbus_poll(bus, (deadline - now + 999999) / 1000000) < 0 &&
		    errno != EINTR)
			error = errno;
	}
	ipcbus_destroy(bus);
	return error;
}
