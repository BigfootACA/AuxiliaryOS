/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include <gui/live-wallpaper-client.h>
#include <gui/live-wallpaper-protocol.h>
#include <errno.h>
#include <ipcbus.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int result_error(int bus, ipcbus_result *result) {
	int error = result->status < 0 ? -result->status : EPROTO;
	ipcbus_result_release(bus, result);
	errno = error;
	return -1;
}

static int client_failure(live_wallpaper_client *client, int error) {
	if (error == ETIMEDOUT || error == ECONNRESET || error == EPIPE) {
		client->timeouts++;
		if (client->timeouts >= 3) live_wallpaper_client_close(client);
	}
	errno = error;
	return -1;
}

int live_wallpaper_client_open(live_wallpaper_client *client) {
	if (!client) { errno = EINVAL; return -1; }
	memset(client, 0, sizeof(*client));
	client->bus = -1;
	client->channel = -1;
	client->bus = ipcbus_create();
	if (client->bus < 0) return -1;
	if (ipcbus_set_mode(client->bus, 0644) < 0 ||
		!ipcbus_bus_id(client->bus) ||
		snprintf(client->channel_name, sizeof(client->channel_name), "%s%llx",
			LIVE_WALLPAPER_CLIENT_CHANNEL_PREFIX,
			(unsigned long long)ipcbus_bus_id(client->bus)) >=
			(int)sizeof(client->channel_name)) {
		int saved = errno ? errno : EINVAL;
		(void)ipcbus_destroy(client->bus);
		client->bus = -1;
		errno = saved;
		return -1;
	}
	client->channel = ipcbus_create_channel(
		client->bus, LIVE_WALLPAPER_CLIENT_PATH, client->channel_name
	);
	if (client->channel < 0) {
		int saved = errno;
		(void)ipcbus_destroy(client->bus);
		errno = saved;
		return -1;
	}
	client->available = true;
	return 0;
}

void live_wallpaper_client_close(live_wallpaper_client *client) {
	if (!client) return;
	if (client->channel >= 0) {
		(void)ipcbus_send_channel(client->channel, NULL);
		(void)ipcbus_close(client->channel);
	}
	if (client->bus >= 0) (void)ipcbus_destroy(client->bus);
	client->available = false;
	client->bus = -1;
	client->channel = -1;
	client->channel_name[0] = '\0';
}

int live_wallpaper_client_render(live_wallpaper_client *client, uint32_t width,
	uint32_t height, uint64_t frame, void *pixels, size_t capacity, size_t *bytes) {
	ipcbus_writer writer;
	ipcbus_result result = { .timeout_ms = LIVE_WALLPAPER_RENDER_TIMEOUT_MS };
	ipcbus_shm_ref shm = { .fd = -1 };
	ipcbus_view value;
	void *mapping = NULL;
	int64_t number;
	int bus, saved;
	uint64_t sequence;
	if (!client || !client->available || !pixels || !bytes || !width || !height ||
		width > LIVE_WALLPAPER_MAX_WIDTH || height > LIVE_WALLPAPER_MAX_HEIGHT) { errno = EINVAL; return -1; }
	if ((size_t)width > SIZE_MAX / (size_t)height / 4U || capacity < (size_t)width * height * 4U) { errno = ENOSPC; return -1; }
	bus = client->bus;
	sequence = ++client->sequence;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "width"); ipcbus_write_int(&writer, width);
	ipcbus_write_key(&writer, "height"); ipcbus_write_int(&writer, height);
	ipcbus_write_key(&writer, "frame"); ipcbus_write_int(&writer, (int64_t)frame);
	ipcbus_write_key(&writer, "sequence"); ipcbus_write_int(&writer, (int64_t)sequence);
	ipcbus_write_map_end(&writer);
	if (writer.error || ipcbus_call_method_writer(bus, LIVE_WALLPAPER_BUS_PATH, "Render", &writer, &result) < 0) {
		saved = writer.error ? writer.error : errno;
		ipcbus_writer_fini(&writer);
		return client_failure(client, saved);
	}
	ipcbus_writer_fini(&writer);
	if (result.status < 0) {
		saved = -result.status;
		(void)result_error(bus, &result);
		return client_failure(client, saved);
	}
	value = result.value;
	if (!ipcbus_view_int(ipcbus_view_get(value, "sequence"), &number) || number < 0 ||
		(uint64_t)number != sequence || !ipcbus_view_shm(ipcbus_view_get(value, "pixels"), &shm) ||
		!ipcbus_view_int(ipcbus_view_get(value, "bytes"), &number) || number < 0 ||
		(uint64_t)number != (uint64_t)width * height * 4U || (uint64_t)number > capacity) {
		ipcbus_result_release(bus, &result); errno = EPROTO; return -1;
	}
	if (ipcbus_view_take_shm(ipcbus_view_get(value, "pixels"), &shm) < 0 ||
		ipcbus_shm_map(&shm, false, &mapping) < 0) {
		saved = errno;
		if (shm.fd >= 0) (void)close(shm.fd);
		ipcbus_result_release(bus, &result);
		errno = saved;
		return -1;
	}
	memcpy(pixels, mapping, (size_t)number);
	(void)ipcbus_shm_unmap(&shm, mapping); (void)close(shm.fd);
	*bytes = (size_t)number;
	ipcbus_result_release(bus, &result);
	{
		ipcbus_value *args = ipcbus_value_map();
		ipcbus_result ack = { .timeout_ms = LIVE_WALLPAPER_RENDER_TIMEOUT_MS };
		if (!args || ipcbus_value_set(args, "sequence", ipcbus_value_int((int64_t)sequence)) < 0 ||
			ipcbus_call_method(bus, LIVE_WALLPAPER_BUS_PATH, "Release", args, &ack) < 0) {
			saved = errno;
			ipcbus_value_free(args);
			return client_failure(client, saved);
		}
		ipcbus_value_free(args);
		if (ack.status < 0) { saved = -ack.status; ipcbus_result_release(bus, &ack); return client_failure(client, saved); }
		ipcbus_result_release(bus, &ack);
	}
	return 0;
}
