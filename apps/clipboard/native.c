/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native extension library for org.auxiliaryos.clipboard.
 * Persists system clipboard history via confd using clipboard_history.
 */

#include <clipboard-model.h>
#include <conf.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdlib.h>

#define CLIPBOARD_SETTING "/gui/clipboard/history"

static int clip_load(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	clipboard_history history;
	ipcbus_value *stored = NULL;
	int bus;

	(void)s;
	(void)args;
	(void)count;
	clipboard_history_init(&history);
	bus = ipcbus_create();
	if (bus >= 0) {
		if (conf_get(bus, CONF_NAMESPACE_SYSTEM,
			     CLIPBOARD_SETTING, &stored) == 0 && stored) {
			(void)clipboard_history_from_value(&history, stored);
			ipcbus_value_free(stored);
		}
		ipcbus_destroy(bus);
	}
	result->value = clipboard_history_to_value(&history);
	clipboard_history_destroy(&history);
	return result->value ? 0 : -1;
}

static int clip_save(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	clipboard_history history;
	ipcbus_value *encoded = NULL;
	int bus, rc = -1;

	(void)s;
	(void)count;
	(void)result;
	clipboard_history_init(&history);
	if (clipboard_history_from_value(&history, args[0].value) < 0) {
		clipboard_history_destroy(&history);
		return -1;
	}
	encoded = clipboard_history_to_value(&history);
	clipboard_history_destroy(&history);
	if (!encoded)
		return -1;
	bus = ipcbus_create();
	if (bus >= 0) {
		rc = conf_set(bus, CONF_NAMESPACE_SYSTEM,
			      CLIPBOARD_SETTING, encoded);
		ipcbus_destroy(bus);
	}
	ipcbus_value_free(encoded);
	return rc;
}

static const script_api clip_apis[] = {
	{"clip.load", "", 'v', clip_load},
	{"clip.save", "a", '-', clip_save},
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
	return host->register_apis(host->ctx, clip_apis,
				   sizeof(clip_apis) / sizeof(*clip_apis),
				   NULL);
}
