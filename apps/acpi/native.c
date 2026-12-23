/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.acpi. */

#include "acpi-table.h"
#include "atomic-write.h"
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <limits.h>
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

struct acpi_image {
	const void *data;
	size_t size;
};

/* The table goes to an open file, whoever opened it. */
static int acpi_write_fd(int fd, void *opaque)
{
	const struct acpi_image *image = opaque;
	const char *data = image->data;
	size_t offset = 0;

	while (offset < image->size) {
		ssize_t count = write(fd, data + offset, image->size - offset);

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

/* acpi_table_save with the writing apart, and its messages. */
static void acpi_store(
	const char *path, const char *destination, char *error, size_t length
)
{
	struct acpi_image image;
	acpi_table_entry entry;
	void *data = NULL;
	size_t size = 0;

	if (acpi_table_read(path, &data, &size, error, length) < 0) {
		if (!error[0])
			snprintf(error, length, "%s", strerror(errno));
		return;
	}
	if (!destination[0]) {
		snprintf(error, length, "Enter a file to save the table to");
	} else if (!acpi_table_parse(data, size, path, &entry)) {
		snprintf(error, length, "Invalid ACPI table");
	} else {
		image.data = data;
		image.size = entry.length;
		if (user_atomic_write_stream(destination, acpi_write_fd, &image) < 0)
			snprintf(error, length, "Cannot write the ACPI table");
	}
	free(data);
}

/* Returns why the table was not saved, or an empty string. */
static int acpi_save(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *path, *destination;
	char error[160] = "";

	(void)s;
	(void)count;
	path = ipcbus_value_as_string(args[0].value, NULL);
	destination = ipcbus_value_as_string(args[1].value, NULL);
	if (!path || !destination) {
		errno = EINVAL;
		return -1;
	}
	acpi_store(path, destination, error, sizeof(error));
	result->value = acpi_text_value(error);
	return result->value ? 0 : -1;
}

static const script_api acpi_apis[] = {
	{"acpi.snapshot", "", 'v', acpi_snapshot},
	{"acpi.save", "ss", 'v', acpi_save},
};

int aux_app_native_init(
	const struct aux_app_native_host *host,
	aux_app_native_fini_fn *fini_out,
	void **opaque_out
)
{
	(void)fini_out;
	(void)opaque_out;
	if (!host || host->abi_version != AUX_APP_NATIVE_ABI_VERSION ||
		!host->register_apis) {
		errno = EINVAL;
		return -1;
	}
	return host->register_apis(host->ctx, acpi_apis,
		sizeof(acpi_apis) / sizeof(*acpi_apis), NULL);
}
