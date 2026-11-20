/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_LIBINSTALL_PARTITION_H
#define AUXILIARYOS_USER_LIBINSTALL_PARTITION_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<install/protected-partition.h>

typedef struct install_partition_identity{
	const char *label;
	size_t label_length;
	/* A whole disk, symlink alias, or unparented device is never eligible. */
	bool has_parent;
	/* Actual GPT entry type. A missing type is rejected rather than trusted. */
	const uint8_t *type_guid;
	/* Actual GPT entry unique GUID, when the parser provides one. */
	const uint8_t *unique_guid;
}install_partition_identity;

typedef struct install_partition_guid_set{
	const uint8_t *guids;
	size_t count;
}install_partition_guid_set;

/* Length-safe canonical name check: plain, _a, and _b are equivalent. */
extern bool install_partition_name_protected_n(const char *label,
	size_t label_length);

extern bool install_partition_name_protected(const char *label);

/* Built-in Android/QTI boot-chain and security partition types. */
extern bool install_partition_type_protected(
	const uint8_t type_guid[INSTALL_PARTITION_GUID_SIZE]);

extern install_partition_class install_partition_classify(
	const char *label,size_t label_length,
	const uint8_t type_guid[INSTALL_PARTITION_GUID_SIZE]);

/*
 * unique_deny is device-specific state supplied by the GPT owner. It is
 * checked even when the label and type are owned by an installation path.
 * Returns 0 when writable, -EPERM when policy refuses, -EINVAL on bad input.
 */
extern int install_partition_check(const install_partition_identity *identity,
	const install_partition_guid_set *unique_deny);

extern int install_partition_check_authorized(
	const install_partition_identity *identity,
	const install_partition_guid_set *unique_deny,
	const install_partition_authorization *authorization);

extern int install_partition_guid_parse(const char *text,
	uint8_t guid[INSTALL_PARTITION_GUID_SIZE]);
extern int install_partition_guid_format(
	const uint8_t guid[INSTALL_PARTITION_GUID_SIZE],
	char text[INSTALL_PARTITION_GUID_TEXT_SIZE]);

#endif
