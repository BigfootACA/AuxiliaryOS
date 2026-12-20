/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<ipcbus.h>
#include<string.h>

void pkgd_apphost_read_grants(
	const char *id, bool *network, bool *notifications, bool *clipboard
)
{
	int bus;
	int64_t cursor = 0;
	bool found = false;

	if (network)
		*network = false;
	if (notifications)
		*notifications = false;
	if (clipboard)
		*clipboard = false;
	if (!id || !id[0])
		return;
	bus = ipcbus_create();
	if (bus < 0)
		return;
	for (;;) {
		ipcbus_writer writer;
		ipcbus_result reply = {.timeout_ms = PKGD_CALL_TIMEOUT};
		int64_t next = 0;

		ipcbus_writer_init(&writer, NULL, 0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer, "cursor");
		ipcbus_write_int(&writer, cursor);
		ipcbus_write_map_end(&writer);
		if (ipcbus_call_method_writer(bus, PKGD_PATH, "Grants",
					      &writer, &reply) >= 0 &&
		    reply.status >= 0) {
			ipcbus_view entries = ipcbus_view_get(reply.value,
							      "entries");
			(void)ipcbus_view_int(ipcbus_view_get(reply.value,
							      "next"), &next);
			for (size_t i = 0;
			     entries.at && i < ipcbus_view_count(entries);
			     i++) {
				ipcbus_view entry = ipcbus_view_at(entries, i);
				const char *entry_id = ipcbus_view_string(
					ipcbus_view_get(entry, "id"), NULL);
				ipcbus_view grants;

				if (!entry_id || strcmp(entry_id, id))
					continue;
				found = true;
				grants = ipcbus_view_get(entry, "grants");
				for (size_t j = 0;
				     grants.at && j < ipcbus_view_count(grants);
				     j++) {
					const char *name = ipcbus_view_string(
						ipcbus_view_get(
							ipcbus_view_at(grants, j),
							"name"),
						NULL);

					if (!name)
						continue;
					if (network &&
					    !strcmp(name, PKGD_PERMISSION_NETWORK))
						*network = true;
					if (notifications &&
					    !strcmp(name, PKGD_PERMISSION_NOTIFICATIONS))
						*notifications = true;
					if (clipboard &&
					    !strcmp(name, PKGD_PERMISSION_CLIPBOARD))
						*clipboard = true;
				}
				break;
			}
		}
		ipcbus_result_release(bus, &reply);
		ipcbus_writer_fini(&writer);
		if (found || next <= cursor)
			break;
		cursor = next;
	}
	ipcbus_destroy(bus);
}

bool pkgd_apphost_has_permission(const char *id, const char *permission)
{
	int bus;
	bool granted = false, found = false;
	int64_t cursor = 0;

	if (!id || !id[0] || !permission || !permission[0])
		return false;
	bus = ipcbus_create();
	if (bus < 0)
		return false;
	for (;;) {
		ipcbus_writer writer;
		ipcbus_result reply = {.timeout_ms = PKGD_CALL_TIMEOUT};
		int64_t next = 0;

		ipcbus_writer_init(&writer, NULL, 0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer, "cursor");
		ipcbus_write_int(&writer, cursor);
		ipcbus_write_map_end(&writer);
		if (ipcbus_call_method_writer(bus, PKGD_PATH, "Grants",
					      &writer, &reply) >= 0 &&
		    reply.status >= 0) {
			ipcbus_view entries = ipcbus_view_get(reply.value,
							      "entries");
			(void)ipcbus_view_int(ipcbus_view_get(reply.value,
							      "next"), &next);
			for (size_t i = 0;
			     entries.at && i < ipcbus_view_count(entries);
			     i++) {
				ipcbus_view entry = ipcbus_view_at(entries, i);
				const char *entry_id = ipcbus_view_string(
					ipcbus_view_get(entry, "id"), NULL);
				ipcbus_view grants;

				if (!entry_id || strcmp(entry_id, id))
					continue;
				found = true;
				grants = ipcbus_view_get(entry, "grants");
				for (size_t j = 0;
				     grants.at && j < ipcbus_view_count(grants);
				     j++) {
					const char *name = ipcbus_view_string(
						ipcbus_view_get(
							ipcbus_view_at(grants, j),
							"name"),
						NULL);

					if (name && !strcmp(name, permission))
						granted = true;
				}
				break;
			}
		}
		ipcbus_result_release(bus, &reply);
		ipcbus_writer_fini(&writer);
		if (found || granted || next <= cursor)
			break;
		cursor = next;
	}
	ipcbus_destroy(bus);
	return granted;
}

bool pkgd_apphost_network_grant(const char *id)
{
	return pkgd_apphost_has_permission(id, PKGD_PERMISSION_NETWORK);
}
