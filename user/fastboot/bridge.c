/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <ipcbus.h>
#include "bridge.h"

static bool event_int(ipcbus_view value, const char *key, int64_t *out)
{
	return ipcbus_view_int(ipcbus_view_get(value, key), out);
}

static int bridge_release_generation(fastboot_bridge_client *client)
{
	ipcbus_writer writer;
	ipcbus_result result = {0};
	int error;
	if (!client || !client->claimed)
		return EINVAL;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, (int64_t)client->generation);
	ipcbus_write_map_end(&writer);
	error = ipcbus_call_method_writer(client->bus, FASTBOOT_BRIDGE_PATH,
					  "Release", &writer, &result);
	ipcbus_writer_fini(&writer);
	if (error < 0)
		error = errno;
	else {
		error = result.status < 0 ? -result.status : 0;
		ipcbus_result_release(client->bus, &result);
	}
	if (!error)
		client->claimed = false;
	return error;
}

static int bridge_recover_generation(fastboot_bridge_client *client,
				     int64_t *generation)
{
	ipcbus_result result = {0};
	int error;
	if (ipcbus_call_method(client->bus, FASTBOOT_BRIDGE_PATH, "Recover",
			       NULL, &result) < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	if (!error) {
		if (ipcbus_view_type(result.value) != IPCBUS_TYPE_MAP ||
		    !ipcbus_view_int(ipcbus_view_get(result.value, "generation"),
				     generation) || *generation < 0 ||
		    !ipcbus_view_string(ipcbus_view_get(result.value, "path"),
					NULL))
			error = EPROTO;
	}
	ipcbus_result_release(client->bus, &result);
	if (!error) {
		client->generation = (uint64_t)*generation;
		client->claimed = true;
	}
	return error;
}

static void on_event(int bus, int subscription, const ipcbus_message *message,
			void *private)
{
	fastboot_bridge_client *client = private;
	fastboot_bridge_event event = {0};
	ipcbus_view value = message->value;
	ipcbus_view data;
	int64_t id, size, generation, token = 0;
	bool have_generation;
	size_t length;
	(void)bus;
	(void)subscription;
	if (message->type != IPCBUS_MSG_EVENT || !event_int(value, "id", &id) ||
		id < 0 ||
		!(event.kind = ipcbus_view_string(
			ipcbus_view_get(value, "kind"), &length)))
		return;
	event.id = (uint64_t)id;
	have_generation = event_int(value, "generation", &generation) &&
		generation >= 0;
	if (!have_generation || (uint64_t)generation != client->generation)
		return;
	event.generation = (uint64_t)generation;
	if (event_int(value, "token", &token) && token > 0)
		event.token = (uint64_t)token;
	event.text = ipcbus_view_string(ipcbus_view_get(value, "text"), &length);
	data = ipcbus_view_get(value, "data");
	event.data = ipcbus_view_blob(data, &event.data_size);
	if (event_int(value, "size", &size) && size >= 0)
		event.size = (uint64_t)size;
	if (event.data_size > FASTBOOT_BRIDGE_MAX_DATA ||
	    (event.data && !event.data_size) || (!event.data && event.data_size)) {
		if (event.id && fastboot_bridge_reply(client, event.id, E2BIG, "FAIL",
					  "data too large"))
			client->error = errno;
		return;
	}
	if (client->event) {
		int error = client->event(client->private, &event);
		if (event.id && error &&
		    fastboot_bridge_reply(client, event.id, error, "FAIL",
						   strerror(error)))
			client->error = errno;
	}
}

int fastboot_bridge_open(fastboot_bridge_client *client, int bus,
			fastboot_bridge_event_fn event, void *private)
{
	ipcbus_result result = {0};
	int64_t generation = 0;
	int error = 0;
	if (!client || bus < 0)
		return EINVAL;
	memset(client, 0, sizeof(*client));
	client->bus = bus;
	client->events = -1;
	client->event = event;
	client->private = private;
	if (ipcbus_call_method(bus, FASTBOOT_BRIDGE_PATH, "Claim", NULL,
				&result) < 0)
		error = errno;
	else if (result.status < 0)
		error = -result.status;
	else if (ipcbus_view_type(result.value) != IPCBUS_TYPE_MAP ||
		 !ipcbus_view_int(ipcbus_view_get(result.value, "generation"),
				  &generation) || generation < 0)
		error = EPROTO;
	else {
		client->generation = (uint64_t)generation;
		client->claimed = true;
		if (!ipcbus_view_string(ipcbus_view_get(result.value, "path"),
					NULL)) {
			(void)bridge_release_generation(client);
			error = EPROTO;
		}
	}
	if (!error)
		ipcbus_result_release(bus, &result);
	else {
		ipcbus_result_release(bus, &result);
		if (bridge_recover_generation(client, &generation))
			return error;
	}
	client->events = ipcbus_subscribe(bus, FASTBOOT_BRIDGE_PATH, "Events",
				on_event, client);
	if (client->events < 0) {
		error = errno;
		(void)bridge_release_generation(client);
		return error;
	}
	return 0;
}

int fastboot_bridge_reply(fastboot_bridge_client *client, uint64_t id,
			int status, const char *code, const char *value)
{
	ipcbus_writer writer;
	ipcbus_result result = {0};
	int error;
	if (!client || client->events < 0 || !code || strlen(code) > 7)
		return EINVAL;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "id"); ipcbus_write_int(&writer, id);
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, (int64_t)client->generation);
	ipcbus_write_key(&writer, "status"); ipcbus_write_int(&writer, status);
	ipcbus_write_key(&writer, "code"); ipcbus_write_string(&writer, code);
	ipcbus_write_key(&writer, "value");
	if (value)
		ipcbus_write_string(&writer, value);
	else
		ipcbus_write_null(&writer);
	ipcbus_write_map_end(&writer);
	error = ipcbus_call_method_writer(client->bus, FASTBOOT_BRIDGE_PATH,
						 "Reply", &writer, &result);
	ipcbus_writer_fini(&writer);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(client->bus, &result);
	return error;
}

int fastboot_bridge_poll(fastboot_bridge_client *client, int timeout_ms)
{
	if (!client || client->events < 0)
		return EINVAL;
	return ipcbus_poll(client->bus, timeout_ms) < 0 ? errno : 0;
}

int fastboot_bridge_progress(fastboot_bridge_client *client)
{
	ipcbus_writer writer;
	ipcbus_result result = {0};
	int error;
	if (!client || !client->claimed)
		return EINVAL;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, (int64_t)client->generation);
	ipcbus_write_map_end(&writer);
	error = ipcbus_call_method_writer(client->bus, FASTBOOT_BRIDGE_PATH,
					 "Progress", &writer, &result);
	ipcbus_writer_fini(&writer);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(client->bus, &result);
	return error;
}

int fastboot_bridge_abort(fastboot_bridge_client *client)
{
	ipcbus_writer writer;
	ipcbus_result result = {0};
	int error;
	if (!client || !client->claimed)
		return EINVAL;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, (int64_t)client->generation);
	ipcbus_write_map_end(&writer);
	error = ipcbus_call_method_writer(client->bus, FASTBOOT_BRIDGE_PATH,
					 "Abort", &writer, &result);
	ipcbus_writer_fini(&writer);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(client->bus, &result);
	return error;
}

int fastboot_bridge_authorize(fastboot_bridge_client *client,
		const char *const *names, const char *const *guids, size_t count)
{
	ipcbus_writer writer;
	ipcbus_result result = {0};
	int error;
	if (!client || !client->claimed || count > 32 ||
	    (count && (!names || !guids)))
		return EINVAL;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "version"); ipcbus_write_int(&writer, 1);
	ipcbus_write_key(&writer, "generation");
	ipcbus_write_int(&writer, (int64_t)client->generation);
	ipcbus_write_key(&writer, "partitions"); ipcbus_write_array_begin(&writer);
	for (size_t i = 0; i < count; i++) {
		if (!names[i] || !guids[i] || !guids[i][0]) {
			ipcbus_write_array_end(&writer);
			ipcbus_write_map_end(&writer);
			ipcbus_writer_fini(&writer);
			return EINVAL;
		}
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer, "name");
		ipcbus_write_string(&writer, names[i]);
		ipcbus_write_key(&writer, "guid");
		ipcbus_write_string(&writer, guids && guids[i] ? guids[i] : "");
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	error = ipcbus_call_method_writer(client->bus, FASTBOOT_BRIDGE_PATH,
					 "Authorize", &writer, &result);
	ipcbus_writer_fini(&writer);
	if (error < 0)
		return errno;
	error = result.status < 0 ? -result.status : 0;
	ipcbus_result_release(client->bus, &result);
	return error;
}

int fastboot_bridge_close(fastboot_bridge_client *client)
{
	int error = 0;
	if (!client)
		return EINVAL;
	if (client->claimed)
		error = bridge_release_generation(client);
	if (client->events >= 0)
		ipcbus_close(client->events);
	client->events = -1;
	return error;
}
