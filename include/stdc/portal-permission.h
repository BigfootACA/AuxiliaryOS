/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_PORTAL_PERMISSION_H
#define AUXILIARYOS_PORTAL_PERMISSION_H
#include<ipcbus-value.h>
#include<stdbool.h>
#include<stddef.h>

#define PORTAL_PERMISSION_PATH "/system/portal/permissions"
#define PORTAL_PERMISSION_NAMESPACE "security/permissions"
#define PORTAL_PERMISSION_CATALOG_MAX 32U
#define PORTAL_PERMISSION_CATALOG_BYTES_MAX 8192U
#define PORTAL_PERMISSION_STRING_MAX 64U
#define PORTAL_PERMISSION_SCOPE_MAX 8U

typedef struct portal_permission_catalog_entry{
	const char*name;
	const char*group;
	const char*revoke;
	const char*const*scopes;
	size_t scope_count;
}portal_permission_catalog_entry;

extern size_t portal_permission_catalog_count(void);
extern const portal_permission_catalog_entry*portal_permission_catalog_find(const char*name);
extern bool portal_permission_catalog_validate(const ipcbus_value*value);
extern int portal_permission_catalog_write(ipcbus_writer*writer);
extern int portal_permission_catalog_publish(int bus);
extern bool portal_permission_policy_valid(const ipcbus_value*info);
extern int portal_permission_namespace_ensure(int bus);

#endif
