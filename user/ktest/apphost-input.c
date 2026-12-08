// SPDX-License-Identifier: LGPL-3.0-or-later

#include<errno.h>
#include<ipcbus.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>

static bool keyboard(ipcbus_view value)
{
	for (size_t index = 0; index < ipcbus_view_count(value); index++) {
		ipcbus_view event = ipcbus_view_at(value, index);
		ipcbus_view codes = ipcbus_view_get(event, "codes");
		int64_t type;

		if (!ipcbus_view_int(ipcbus_view_get(event, "type"), &type) ||
			type != EV_KEY)
			continue;
		for (size_t code = 0; code < ipcbus_view_count(codes); code++) {
			int64_t value;

			if (ipcbus_view_int(ipcbus_view_at(codes, code), &value) &&
				value == KEY_ENTER)
				return true;
		}
	}
	return false;
}

static bool keyboard_device(int bus, const char *path)
{
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result snapshot = {0};
	bool result = false;

	if (!args || ipcbus_value_set(args, "name",
		ipcbus_value_string("SupportedEvents")) < 0)
		goto out;
	if (ipcbus_call_method(bus, path, "Snapshot", args, &snapshot) < 0 ||
		snapshot.status < 0)
		goto out;
	result = keyboard(snapshot.value);
out:
	ipcbus_result_release(bus, &snapshot);
	ipcbus_value_free(args);
	return result;
}

static int report(int bus, const char *path, bool pressed)
{
	ipcbus_value *events = ipcbus_value_array();
	ipcbus_value *event = ipcbus_value_map();
	ipcbus_value *args = ipcbus_value_map();
	ipcbus_result result = {0};
	int status = -ENOMEM;

	if (!events || !event || !args)
		goto out;
	if (ipcbus_value_set(event, "type", ipcbus_value_int(EV_KEY)) < 0 ||
	    ipcbus_value_set(event, "code", ipcbus_value_int(KEY_ENTER)) < 0 ||
	    ipcbus_value_set(event, "value", ipcbus_value_int(pressed)) < 0 ||
	    ipcbus_value_append(events, event) < 0)
		goto out;
	event = NULL;
	event = ipcbus_value_map();
	if (!event)
		goto out;
	if (ipcbus_value_set(event, "type", ipcbus_value_int(EV_SYN)) < 0 ||
	    ipcbus_value_set(event, "code", ipcbus_value_int(SYN_REPORT)) < 0 ||
	    ipcbus_value_set(event, "value", ipcbus_value_int(0)) < 0 ||
	    ipcbus_value_append(events, event) < 0)
		goto out;
	event = NULL;
	if (ipcbus_value_set(args, "events", events) < 0)
		goto out;
	events = NULL;
	status = ipcbus_call_method(bus, path, "Inject", args, &result);
	if (status >= 0)
		status = result.status;
out:
	ipcbus_result_release(bus, &result);
	ipcbus_value_free(event);
	ipcbus_value_free(events);
	ipcbus_value_free(args);
	return status;
}

int apphost_input_main(int argc, char **argv)
{
	ipcbus_result listing = {0}, opened = {0};
	char device[128] = {0}, session[128] = {0};
	int bus = -1, status = 1;
	const char *path;

	(void)argv;
	if (argc != 1)
		return 2;
	bus = ipcbus_create();
	if (bus < 0)
		return 2;
	if (ipcbus_list(bus, "/kernel/input", &listing) < 0)
		goto out;
	for (size_t index = 0; index < ipcbus_view_count(listing.value); index++) {
		ipcbus_view row = ipcbus_view_at(listing.value, index);
		const char *name;

		path = ipcbus_view_string(ipcbus_view_get(row, "path"), NULL);
		name = ipcbus_view_string(ipcbus_view_get(row, "name"), NULL);
		if (!path || !name || strcmp(name, "Open"))
			continue;
		if (keyboard_device(bus, path))
			snprintf(device, sizeof(device), "%s", path);
		if (device[0])
			break;
	}
	if (!device[0])
		goto out;
	if (ipcbus_call_method(bus, device, "Open", NULL, &opened) < 0 ||
	    opened.status < 0)
		goto out;
	path = ipcbus_view_string(ipcbus_view_get(opened.value, "path"), NULL);
	if (!path)
		goto out;
	snprintf(session, sizeof(session), "%s", path);
	status = 1;
	for (unsigned attempt = 0; attempt < 10; attempt++) {
		int pressed = report(bus, session, true);
		int released = pressed ? pressed : report(bus, session, false);

		if (!pressed && !released) {
			status = 0;
			break;
		}
		usleep(100000);
	}
out:
	ipcbus_result_release(bus, &opened);
	ipcbus_result_release(bus, &listing);
	ipcbus_destroy(bus);
	return status ? 1 : 0;
}
