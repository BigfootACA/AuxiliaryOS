/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Native extension library for org.auxiliaryos.busmgr. */

#include <errno.h>
#include <gui/apphost-native.h>
#include <ipcbus.h>
#include <script/script.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int append_page_entries(ipcbus_value *out, ipcbus_view rows)
{
	size_t n;

	if (ipcbus_view_type(rows) != IPCBUS_TYPE_ARRAY)
		return 0;
	n = ipcbus_view_count(rows);
	for (size_t i = 0; i < n; i++) {
		ipcbus_value *entry = script_tree_import(ipcbus_view_at(rows, i));

		if (!entry)
			continue;
		if (ipcbus_value_append(out, entry) < 0)
			ipcbus_value_free(entry);
	}
	return 0;
}

static int copy_cursor_field(
	ipcbus_view next, const char *key, char *dst, size_t cap
)
{
	size_t len = 0;
	const char *s = ipcbus_view_string(ipcbus_view_get(next, key), &len);

	if (!s || len >= cap)
		return -1;
	memcpy(dst, s, len);
	dst[len] = '\0';
	return 0;
}

static int busm_list_paged(int bus, const char *prefix, ipcbus_value *out)
{
	char cpath[256] = {0}, cname[128] = {0};
	int64_t ckind = 0;

	for (int page = 0; page < 64; page++) {
		ipcbus_writer w;
		ipcbus_result reply = {.timeout_ms = 3000};
		ipcbus_view next;
		int rc;

		ipcbus_writer_init(&w, NULL, 0);
		rc = ipcbus_write_map_begin(&w);
		if (!rc)
			rc = ipcbus_write_key(&w, "prefix");
		if (!rc)
			rc = ipcbus_write_string(&w, prefix);
		if (!rc && cpath[0]) {
			rc = ipcbus_write_key(&w, "cursor");
			if (!rc)
				rc = ipcbus_write_map_begin(&w);
			if (!rc)
				rc = ipcbus_write_key(&w, "path");
			if (!rc)
				rc = ipcbus_write_string(&w, cpath);
			if (!rc)
				rc = ipcbus_write_key(&w, "name");
			if (!rc)
				rc = ipcbus_write_string(&w, cname);
			if (!rc)
				rc = ipcbus_write_key(&w, "kind");
			if (!rc)
				rc = ipcbus_write_int(&w, ckind);
			if (!rc)
				rc = ipcbus_write_map_end(&w);
		}
		if (!rc)
			rc = ipcbus_write_map_end(&w);
		if (!rc)
			rc = ipcbus_call_method_writer(bus, "/bus", "ListPage",
						       &w, &reply);
		ipcbus_writer_fini(&w);
		if (rc < 0 || reply.status < 0) {
			int err = rc < 0 ? errno : -reply.status;

			ipcbus_result_release(bus, &reply);
			errno = err ? err : EIO;
			return -1;
		}
		append_page_entries(out,
				    ipcbus_view_get(reply.value, "entries"));
		next = ipcbus_view_get(reply.value, "next");
		if (ipcbus_view_is_null(next) ||
		    ipcbus_view_type(next) != IPCBUS_TYPE_MAP) {
			ipcbus_result_release(bus, &reply);
			return 0;
		}
		if (copy_cursor_field(next, "path", cpath, sizeof(cpath)) < 0 ||
		    copy_cursor_field(next, "name", cname, sizeof(cname)) < 0 ||
		    !ipcbus_view_int(ipcbus_view_get(next, "kind"), &ckind)) {
			ipcbus_result_release(bus, &reply);
			return 0;
		}
		ipcbus_result_release(bus, &reply);
	}
	return 0;
}

static int busm_list(
	struct script *s, script_value *args, size_t count,
	script_value *result
)
{
	const char *prefix;
	int bus, rc;
	ipcbus_value *arr;

	(void)s;
	(void)count;
	prefix = ipcbus_value_as_string(args[0].value, NULL);
	if (!prefix || !prefix[0])
		prefix = "/";
	bus = ipcbus_create();
	if (bus < 0)
		return -1;
	arr = ipcbus_value_array();
	if (!arr) {
		ipcbus_destroy(bus);
		errno = ENOMEM;
		return -1;
	}
	if (busm_list_paged(bus, prefix, arr) == 0) {
		ipcbus_destroy(bus);
		result->value = arr;
		return 0;
	}
	ipcbus_value_free(arr);
	{
		ipcbus_result reply = {.timeout_ms = 3000};
		ipcbus_value *val;

		rc = ipcbus_list(bus, prefix, &reply);
		if (rc < 0 || reply.status < 0) {
			int err = rc < 0 ? errno : -reply.status;

			ipcbus_result_release(bus, &reply);
			ipcbus_destroy(bus);
			errno = err ? err : EIO;
			return -1;
		}
		val = script_tree_import(reply.value);
		ipcbus_result_release(bus, &reply);
		ipcbus_destroy(bus);
		if (!val) {
			errno = ENOMEM;
			return -1;
		}
		result->value = val;
	}
	return 0;
}

static const script_api busm_apis[] = {
	{"busm.list", "s", 'v', busm_list},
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
	return host->register_apis(host->ctx, busm_apis,
				   sizeof(busm_apis) / sizeof(*busm_apis),
				   NULL);
}
