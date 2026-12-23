/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "log-viewer-private.h"
#include <conf.h>
#include <errno.h>
#include <ipcbus.h>

void log_viewer_settings_load(size_t *per_page)
{
	ipcbus_value *value = NULL;
	int64_t number;
	int bus;

	if (!per_page)
		return;
	*per_page = LOG_VIEWER_PER_PAGE_DEFAULT;
	bus = ipcbus_create();
	if (bus < 0)
		return;
	if (conf_get(bus, CONF_NAMESPACE_SYSTEM, LOG_VIEWER_PER_PAGE_SETTING,
		&value) == 0 && value && ipcbus_value_as_int(value, &number) &&
	    number >= LOG_VIEWER_PER_PAGE_MIN && number <= LOG_VIEWER_PER_PAGE_MAX)
		*per_page = (size_t)number;
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
}

int log_viewer_settings_save(size_t per_page)
{
	ipcbus_value *value;
	int bus;
	int result;

	if (per_page < LOG_VIEWER_PER_PAGE_MIN || per_page > LOG_VIEWER_PER_PAGE_MAX) {
		errno = EINVAL;
		return -1;
	}
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	value = ipcbus_value_int((int64_t)per_page);
	if (!value) {
		ipcbus_destroy(bus);
		return -1;
	}
	result = conf_set(bus, CONF_NAMESPACE_SYSTEM,
		LOG_VIEWER_PER_PAGE_SETTING, value);
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
	return result;
}
