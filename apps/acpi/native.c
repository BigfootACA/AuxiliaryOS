/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.acpi. */

#include "acpi-table.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <gui/file-chooser.h>
#include <ipcbus.h>
#include <limits.h>
#include <poll.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Firmware text need not be UTF-8, which the script's strings must be. */
static ipcbus_value *acpi_text_value(const char *text)
{
	ipcbus_value *value = ipcbus_value_string(text);
	char copy[ACPI_TABLE_PATH_MAX];
	size_t at;

	if (value)
		return value;
	for (at = 0; text[at] && at < sizeof(copy) - 1U; at++)
		copy[at] = (unsigned char)text[at] < 0x80 ? text[at] : '?';
	copy[at] = '\0';
	return ipcbus_value_string(copy);
}

static int acpi_entry_value(ipcbus_value *array, const acpi_table_entry *entry)
{
	ipcbus_value *item = ipcbus_value_map();

	if (!item)
		return -1;
	if (ipcbus_value_set(item, "path", ipcbus_value_string(entry->path)) < 0 ||
		ipcbus_value_set(item, "signature", acpi_text_value(entry->signature)) < 0 ||
		ipcbus_value_set(item, "oem_id", acpi_text_value(entry->oem_id)) < 0 ||
		ipcbus_value_set(item, "oem_table_id", acpi_text_value(entry->oem_table_id)) < 0 ||
		ipcbus_value_set(item, "length", ipcbus_value_int(entry->length)) < 0 ||
		ipcbus_value_set(item, "revision", ipcbus_value_int(entry->revision)) < 0)
		goto fail;
	if (ipcbus_value_append(array, item) < 0)
		goto fail;
	return 0;
fail:
	ipcbus_value_free(item);
	errno = ENOMEM;
	return -1;
}

static int acpi_scan_all(acpi_table_entry **entries, size_t *count,
	size_t *rejected)
{
	acpi_table_entry *items = NULL;
	size_t capacity = 64U, found = 0, bad = 0;

	for (;;) {
		if (capacity > SIZE_MAX / sizeof(*items)) {
			free(items);
			errno = EOVERFLOW;
			return -1;
		}
		acpi_table_entry *grown = realloc(items, capacity * sizeof(*items));

		if (!grown) {
			free(items);
			return -1;
		}
		items = grown;
		if (acpi_tables_scan(ACPI_TABLE_DIR, items, capacity, &found, &bad) < 0) {
			int saved = errno;

			free(items);
			errno = saved;
			return -1;
		}
		if (found < capacity || capacity > SIZE_MAX / 2U)
			break;
		capacity *= 2U;
	}
	*entries = items;
	*count = found;
	if (rejected)
		*rejected = bad;
	return 0;
}

static int acpi_snapshot(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	acpi_table_entry *entries = NULL;
	ipcbus_value *tables;
	size_t table_count = 0, rejected = 0;

	(void)s;
	(void)args;
	(void)count;
	if (acpi_scan_all(&entries, &table_count, &rejected) < 0)
		return -1;
	tables = ipcbus_value_array();
	if (!tables) {
		free(entries);
		errno = ENOMEM;
		return -1;
	}
	for (size_t index = 0; index < table_count; index++) {
		if (acpi_entry_value(tables, &entries[index]) < 0) {
			ipcbus_value_free(tables);
			free(entries);
			return -1;
		}
	}
	free(entries);
	result->value = ipcbus_value_map();
	if (!result->value || ipcbus_value_set(result->value, "tables", tables) < 0) {
		ipcbus_value_free(result->value);
		ipcbus_value_free(tables);
		errno = ENOMEM;
		return -1;
	}
	if (ipcbus_value_set(result->value, "rejected", ipcbus_value_int(rejected)) < 0) {
		ipcbus_value_free(result->value);
		errno = ENOMEM;
		return -1;
	}
	return 0;
}

/* The one save in progress: the file chooser is asked for a file to write. */
struct acpi_state {
	struct aux_app_native_host host;
	int bus;
	uint64_t watch;
	gui_file_chooser_call *call;
	void *data;
	size_t size;
	/* What acpi.poll reports once the chooser has answered. */
	bool done;
	char name[GUI_FILE_CHOOSER_PATH_MAX];
	char error[160];
};

static int acpi_write_fd(int fd, const char *data, size_t size)
{
	size_t offset = 0;

	while (offset < size) {
		ssize_t count = write(fd, data + offset, size - offset);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			if (!count)
				errno = EIO;
			return -1;
		}
		offset += (size_t)count;
	}
	return 0;
}

/*
 * The file may exist: it is cut before the table is written, so a failure
 * leaves it incomplete and is reported.
 */
static void acpi_chosen(
	void *opaque, int error, const gui_file_chooser_result *result
)
{
	struct acpi_state *st = opaque;

	st->call = NULL;
	st->done = true;
	if (!error) {
		int fd = result->files[0].fd;

		snprintf(st->name, sizeof(st->name), "%s", result->files[0].path);
		if (ftruncate(fd, 0) < 0 ||
			acpi_write_fd(fd, st->data, st->size) < 0 || fsync(fd) < 0)
			error = errno;
		if (close(fd) < 0 && !error)
			error = errno;
		if (error)
			snprintf(st->error, sizeof(st->error),
				"Cannot write the ACPI table: %s", strerror(error));
	} else if (error != ECANCELED) {
		snprintf(st->error, sizeof(st->error), "%s", strerror(error));
	}
	free(st->data);
	st->data = NULL;
}

static int acpi_connect(struct acpi_state *st)
{
	if (st->bus >= 0)
		return 0;
	if ((st->bus = ipcbus_create()) < 0)
		return -1;
	if (st->host.watch_fd(st->host.ctx, st->bus, POLLIN, "on_portal",
		NULL, &st->watch) < 0) {
		int saved = errno;

		ipcbus_destroy(st->bus);
		st->bus = -1;
		errno = saved;
		return -1;
	}
	return 0;
}

/* The table is read first, so that a bad one asks for no file. */
static void acpi_request(
	struct acpi_state *st, const char *path, const char *title
)
{
	struct gui_file_chooser_options options = {
		.mode = GUI_FILE_CHOOSER_SAVE,
		.title = title,
		.current_folder = "/tmp",
		.writable = true,
	};
	acpi_table_entry entry;
	char name[ACPI_TABLE_PATH_MAX];
	void *data = NULL;
	size_t size = 0;

	if (acpi_table_read(path, &data, &size, st->error, sizeof(st->error)) < 0) {
		if (!st->error[0])
			snprintf(st->error, sizeof(st->error), "%s", strerror(errno));
		return;
	}
	if (!acpi_table_parse(data, size, path, &entry)) {
		snprintf(st->error, sizeof(st->error), "Invalid ACPI table");
		goto fail;
	}
	snprintf(name, sizeof(name), "%s.aml", entry.signature);
	options.current_name = name;
	st->data = data;
	st->size = entry.length;
	if (acpi_connect(st) < 0 ||
		!(st->call = gui_file_chooser_request(st->bus, &options, acpi_chosen, st))) {
		snprintf(st->error, sizeof(st->error), "%s", strerror(errno));
		st->data = NULL;
		goto fail;
	}
	return;
fail:
	free(data);
}

/* Returns why no file could be asked for, or an empty string. */
static int acpi_save(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct acpi_state *st = script_call_data(s);
	const char *path, *title;

	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	title = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !title) {
		errno = EINVAL;
		return -1;
	}
	if (st->call) {
		errno = EBUSY;
		return -1;
	}
	st->done = false;
	st->name[0] = st->error[0] = '\0';
	acpi_request(st, path, title);
	result->value = acpi_text_value(st->error);
	return result->value ? 0 : -1;
}

/*
 * Takes what the portal sent. done once the chooser has answered, with the name
 * of the saved file, the reason it was not saved, or neither when cancelled.
 */
static int acpi_poll(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	struct acpi_state *st = script_call_data(s);

	(void)args;
	(void)count;
	if (st->bus >= 0 && ipcbus_poll(st->bus, 0) < 0)
		return -1;
	result->value = ipcbus_value_map();
	if (!result->value ||
		ipcbus_value_set(result->value, "done", ipcbus_value_bool(st->done)) < 0 ||
		ipcbus_value_set(result->value, "name", acpi_text_value(st->name)) < 0 ||
		ipcbus_value_set(result->value, "error", acpi_text_value(st->error)) < 0) {
		ipcbus_value_free(result->value);
		result->value = NULL;
		errno = ENOMEM;
		return -1;
	}
	st->done = false;
	return 0;
}

static const script_api acpi_apis[] = {
	{"acpi.snapshot", "", 'v', acpi_snapshot},
	{"acpi.save", "ss", 'v', acpi_save},
	{"acpi.poll", "", 'v', acpi_poll},
};

static void acpi_fini(void *opaque)
{
	struct acpi_state *st = opaque;

	if (st->call)
		gui_file_chooser_cancel(st->call);
	if (st->bus >= 0) {
		(void)st->host.unwatch_fd(st->host.ctx, st->watch);
		ipcbus_destroy(st->bus);
	}
	free(st->data);
	free(st);
}

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	struct acpi_state *st;

	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
		!host->register_apis || !host->watch_fd || !host->unwatch_fd ||
		!fini_out || !opaque_out) {
		errno = EINVAL;
		return -1;
	}
	if (!(st = calloc(1, sizeof(*st))))
		return -1;
	st->host = *host;
	st->bus = -1;
	if (host->register_apis(host->ctx, acpi_apis,
			sizeof(acpi_apis) / sizeof(*acpi_apis), st) < 0) {
		free(st);
		return -1;
	}
	*fini_out = acpi_fini;
	*opaque_out = st;
	return 0;
}
