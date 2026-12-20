/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.log-viewer. */

#include <aux-log.h>
#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct logv_collect {
	char **lines;
	size_t count;
	size_t cap;
	size_t total;
	size_t limit;
	const char *filter;
};

static void logv_append(const aux_log_record *rec, void *opaque)
{
	struct logv_collect *c = opaque;
	char buf[768];
	int len;

	if (!rec || !c)
		return;
	c->total++;
	len = aux_log_format(rec, buf, sizeof(buf));
	if (len <= 0)
		return;
	if (c->filter && c->filter[0] && !strstr(buf, c->filter))
		return;
	if (c->count >= c->limit) {
		free(c->lines[0]);
		memmove(c->lines, c->lines + 1,
			(c->count - 1) * sizeof(*c->lines));
		c->count--;
	}
	if (c->count >= c->cap) {
		size_t ncap = c->cap ? c->cap * 2 : 64;
		char **grown = realloc(c->lines, ncap * sizeof(*grown));

		if (!grown)
			return;
		c->lines = grown;
		c->cap = ncap;
	}
	c->lines[c->count] = strdup(buf);
	if (c->lines[c->count])
		c->count++;
}

static int logv_read(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	int64_t level = AUX_LOG_VERBOSE, limit = 120;
	const char *filter = "";
	aux_log_query q = {.level = AUX_LOG_VERBOSE, .pid = -1};
	struct logv_collect col = {0};
	ipcbus_value *map = NULL, *arr = NULL;
	int bus;

	(void)s;
	(void)count;
	(void)ipcbus_value_as_int(args[0].value, &level);
	filter = ipcbus_value_as_string(args[1].value, NULL) ?: "";
	(void)ipcbus_value_as_int(args[2].value, &limit);
	if (level < 0)
		level = 0;
	if (level > AUX_LOG_VERBOSE)
		level = AUX_LOG_VERBOSE;
	if (limit < 1)
		limit = 1;
	if (limit > 500)
		limit = 500;
	q.level = (int)level;
	col.limit = (size_t)limit;
	col.filter = filter;

	bus = ipcbus_create();
	if (bus >= 0) {
		for (unsigned int page = 0; page < 64; page++) {
			int n = aux_log_read(bus, &q, logv_append, &col, NULL);

			if (n < 16)
				break;
		}
		ipcbus_destroy(bus);
	}
	map = ipcbus_value_map();
	arr = ipcbus_value_array();
	if (!map || !arr)
		goto fail;
	for (size_t i = 0; i < col.count; i++) {
		ipcbus_value *item = ipcbus_value_string(col.lines[i]);

		if (!item || ipcbus_value_append(arr, item) < 0) {
			ipcbus_value_free(item);
			goto fail;
		}
	}
	if (ipcbus_value_set(map, "lines", arr) < 0)
		goto fail;
	arr = NULL;
	if (ipcbus_value_set(map, "total",
			     ipcbus_value_int((int64_t)col.total)) < 0)
		goto fail;
	for (size_t i = 0; i < col.count; i++)
		free(col.lines[i]);
	free(col.lines);
	result->value = map;
	return 0;
fail:
	for (size_t i = 0; i < col.count; i++)
		free(col.lines[i]);
	free(col.lines);
	ipcbus_value_free(arr);
	ipcbus_value_free(map);
	errno = ENOMEM;
	return -1;
}

static const script_api logv_apis[] = {
	{"logv.read", "isi", 'v', logv_read},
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
	return host->register_apis(host->ctx, logv_apis,
				   sizeof(logv_apis) / sizeof(*logv_apis),
				   NULL);
}
